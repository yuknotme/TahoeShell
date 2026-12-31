// Отдельный процесс Finder. Проверки в tools/quality/FinderFixture.h.
#include "finder/FinderAppImpl.h"

#include <dbt.h>

namespace tahoe::finder {

std::wstring homeFolder() {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &p))) out = p;
    CoTaskMemFree(p);
    return out;
}

namespace {

bool processElevated() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION e{};
    DWORD n = 0;
    const bool on = GetTokenInformation(tok, TokenElevation, &e, sizeof(e), &n) && e.TokenIsElevated;
    CloseHandle(tok);
    return on;
}

// Открыть папку в Проводнике напрямую (explorer.exe, не глаголом папки — у него может быть чужой обработчик)
void openInExplorer(const std::wstring& path) {
    wchar_t win[MAX_PATH]{};
    GetWindowsDirectoryW(win, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(win) + L"\\explorer.exe\"";
    if (!path.empty()) cmd += L" "+quotePath(path);
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

// Окно первого экземпляра. Его может ещё не быть (первый только что запущен) — ждём его готовности (событие), всего не
// дольше 3 с. nullptr — окна так и нет: первый выходит (или не запустился). [M] Раньше — до 3 с на каждый из 60 кругов:
// событие, которое создал сторож оболочки (FinderGuard ждёт того же), а первый так и не взвёл, держало до 3 минут
HWND waitForFirst(const Names& n) {
    const ULONGLONG until = GetTickCount64() + 3000;
    HWND other = nullptr;
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        if (now >= until) break;
        if (HANDLE ev = OpenEventW(SYNCHRONIZE, FALSE, n.ready.c_str())) {
            WaitForSingleObject(ev, (DWORD)(until - now));
            CloseHandle(ev);
        }
        if ((other = findWindowOfClass(n.appClass))) break;
        Sleep(50);
    }
    return other ? other : findWindowOfClass(n.appClass);
}

// Первый выходит — дождаться, пока он отпустит «один экземпляр» (мьютекс), не дольше 5 с. true — теперь мы первый
bool takeOver(HANDLE mutex) {
    const DWORD w = WaitForSingleObject(mutex, 5000);
    return w == WAIT_OBJECT_0 || w == WAIT_ABANDONED;
}

// Второй запуск: отдать путь первому (waitForFirst). Ответ — сразу (открывает он потом, сообщением): SendMessageTimeout с
// ABORTIFHUNG не повиснет на зависшем Finder. Ответа нет — папка открывается в Проводнике, чтобы щелчок не пропал. false —
// окна нет или первый не взял путь (уже выходит)
bool handOff(const Names& n, const std::wstring& path) {
    HWND other = waitForFirst(n);
    if (!other) return false; // окна нет — первый выходит (или не запустился): дождаться его и открыться самим
    DWORD pid = 0;
    GetWindowThreadProcessId(other, &pid);
    AllowSetForegroundWindow(pid);
    const std::wstring msg = L"open\n" + path;
    COPYDATASTRUCT cd{kCopyCommand, (DWORD)(msg.size() * sizeof(wchar_t)), (PVOID)msg.data()};
    DWORD_PTR res = 0;
    if (!SendMessageTimeoutW(other, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT, 1250, &res)) {
        TLOG("finder: second launch - Finder does not answer (error %lu), opening in Explorer", GetLastError());
        openInExplorer(path);
        return true;
    }
    return res != FALSE;
}

// Перезапуск после сброса видеодрайвера без сторожа разрешён: таких за windowSec было меньше maxRestarts. Время прошлых —
// в переменной окружения (её наследует новый процесс, файлов на диске не нужно; GetTickCount64 — общий для всех процессов)
bool allowGpuRestart(int maxRestarts, double windowSec) {
    constexpr wchar_t kVar[] = L"TAHOE_FINDER_GPU_RESTARTS";
    wchar_t buf[512]{};
    const DWORD n = GetEnvironmentVariableW(kVar, buf, (DWORD)std::size(buf));
    const ULONGLONG now = GetTickCount64(), window = (ULONGLONG)std::max(1.0, windowSec * 1000);
    std::vector<ULONGLONG> times;
    if (n && n < std::size(buf))
        for (wchar_t* p = buf; *p;) {
            wchar_t* end = nullptr;
            const ULONGLONG t = wcstoull(p, &end, 10);
            if (end == p) break;
            if (t <= now && now - t <= window) times.push_back(t);
            p = *end ? end + 1 : end;
        }
    if ((int)times.size() >= maxRestarts) return false;
    times.push_back(now);
    std::wstring s;
    for (ULONGLONG t : times) s += (s.empty() ? L"" : L",") + std::to_wstring(t);
    SetEnvironmentVariableW(kVar, s.c_str());
    return true;
}

} // namespace
int run(const Options& o) {
    if((!o.path.empty() && !validAddress(o.path)) || (!o.instance.empty() && !validInstance(o.instance))) return 2;
    if(processElevated()) return int(kExitElevated);
    const auto names=namesFor(o.instance);
    HANDLE mutex=CreateMutexW(nullptr,TRUE,names.mutex.c_str());
    if(!mutex) return 2;
    const bool second=GetLastError()==ERROR_ALREADY_EXISTS;
    logInit(second?names.launchLog:names.log);
    if(second) {
        if(handOff(names,o.path)) {CloseHandle(mutex);return 0;}
        if(!takeOver(mutex)) {
            openInExplorer(o.path);
            CloseHandle(mutex);return 0;
        }
        logInit(names.log);
    }
    auto ready=CreateEventW(nullptr,TRUE,FALSE,names.ready.c_str());
    if(ready) ResetEvent(ready);
    SetCurrentProcessExplicitAppUserModelID(names.appId.c_str());
    int code=3,gpuRestarts=0;
    double gpuWindow=60,gpuDelay=2;
    if(SUCCEEDED(OleInitialize(nullptr))) {
        {
            FinderApp app(o,names,ready);
            code=app.run();
            gpuRestarts=std::clamp(int(std::lround(app.theme().guardRestarts)),0,3);
            gpuWindow=std::clamp<double>(app.theme().guardWindow,10,300);
            gpuDelay=std::clamp<double>(app.theme().deviceLostDelay,0,8);
        }
        OleUninitialize();
    }
    if(ready) CloseHandle(ready);
    ReleaseMutex(mutex);CloseHandle(mutex);
    if(DWORD(code)==kExitDeviceLost && allowGpuRestart(gpuRestarts,gpuWindow)) {
        TLOG("finder: device lost, restarting in %.1f s",gpuDelay);
        Sleep(DWORD(gpuDelay*1000));
        const auto exe=exeDir()+L"\\TahoeShell.exe";
        auto command=quotePath(exe)+L" --app finder";
        if(!o.configDir.empty()) command+=L" --config "+quotePath(o.configDir);
        if(!o.shaderDir.empty()) command+=L" --shaders "+quotePath(o.shaderDir);
        if(!o.instance.empty()) command+=L" --instance "+o.instance;
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if(CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&si,&pi)) {
            CloseHandle(pi.hThread);CloseHandle(pi.hProcess);
        }
    } else if(code==2 || code==3) openInExplorer(o.path);
    return code;
}
} // namespace tahoe::finder
