// TahoeShell — Dock и Menu Bar в стиле macOS Tahoe 26 для Windows 11.
//
// Процессы:
//   TahoeShell.exe                 — watchdog: запускает рабочий процесс и следит за ним.
//                                    Если тот упал — возвращает панель задач Windows и перезапускает его.
//   TahoeShell.exe --child         — рабочий процесс (Dock, Menu Bar).
//   TahoeShell.exe --restore-taskbar — аварийно вернуть панель задач.
// Общие ключи: --config <папка>, --shaders <папка>.

#include "app/App.h"
#include "core/Log.h"

#include <dbghelp.h>
#include "core/Paths.h"
#include "platform/Taskbar.h"
#include "platform/Autostart.h"
#include "platform/DesktopShell.h"

using namespace tahoe;

namespace tahoe {
int runSpecimen(const std::wstring& configDir, const std::wstring& jobPath);
int runVideoFrames(const std::vector<std::wstring>& args);
int runScreenGrab(const std::wstring& out);
bool writeHangReport(HANDLE process, DWORD pid, const std::wstring& textPath, const std::wstring& dumpPath);
}

namespace {

struct Args {
    bool child = false;
    bool restoreTaskbar = false;
    std::wstring configDir, shaderDir;
    std::wstring snapshot;
    float hover = -1;
    int openMenu = -1;
    bool exitAfter = false;
    std::wstring selfTest;
    std::wstring appearance; // --appearance light|dark: оформление поверх настроек (только в памяти — для проверок)
    std::wstring backdrop;   // --backdrop <png>: стекло видит эту картинку вместо рабочего стола (сравнение с кадрами Mac)
    std::wstring specimen;
    std::wstring autostart;  // --autostart on|off: включить/выключить запуск при входе (задача планировщика + Run)
    std::vector<std::wstring> videoFrames; // --video-frames и всё после него
    std::wstring desktopProbe;             // --desktop-probe <файл>: что видно о рабочем столе (без изменений)
    std::wstring desktopMenu;              // --desktop-menu x,y[,folder|sort]: меню рабочего стола перед снимком
    std::wstring openCc;                   // --open-cc [wifi|sound|display|bluetooth]: Пункт управления перед снимком
    std::wstring grabScreen;               // --grab-screen <png>: снимок монитора через Windows.Graphics.Capture
};

Args parseArgs() {
    Args a;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        std::wstring s = argv[i];
        if (s == L"--child") a.child = true;
        else if (s == L"--restore-taskbar") a.restoreTaskbar = true;
        else if (s == L"--config" && i + 1 < argc) a.configDir = argv[++i];
        else if (s == L"--shaders" && i + 1 < argc) a.shaderDir = argv[++i];
        else if (s == L"--snapshot" && i + 1 < argc) a.snapshot = argv[++i];
        else if (s == L"--hover" && i + 1 < argc) a.hover = (float)_wtof(argv[++i]);
        else if (s == L"--open-menu" && i + 1 < argc) a.openMenu = _wtoi(argv[++i]);
        else if (s == L"--exit-after") a.exitAfter = true;
        else if (s == L"--self-test" && i + 1 < argc) a.selfTest = argv[++i];
        else if (s == L"--appearance" && i + 1 < argc) a.appearance = argv[++i];
        else if (s == L"--backdrop" && i + 1 < argc) a.backdrop = argv[++i];
        else if (s == L"--specimen" && i + 1 < argc) a.specimen = argv[++i];
        else if (s == L"--autostart" && i + 1 < argc) a.autostart = argv[++i];
        else if (s == L"--desktop-probe" && i + 1 < argc) a.desktopProbe = argv[++i];
        else if (s == L"--desktop-menu" && i + 1 < argc) a.desktopMenu = argv[++i];
        else if (s == L"--open-cc") a.openCc = (i + 1 < argc && argv[i + 1][0] != L'-') ? argv[++i] : L"grid";
        else if (s == L"--grab-screen" && i + 1 < argc) a.grabScreen = argv[++i];
        else if (s == L"--video-frames") {
            for (++i; i < argc; ++i) a.videoFrames.push_back(argv[i]);
        }
    }
    LocalFree(argv);
    if (a.configDir.empty()) a.configDir = exeDir() + L"\\config";
    return a;
}

std::wstring quote(const std::wstring& s) { return L"\"" + s + L"\""; }

LONG WINAPI crashFilter(EXCEPTION_POINTERS* ep) {
    // Последний шанс вернуть панель задач; watchdog сделает то же самое ещё раз.
    Taskbar::restoreFromDisk();
    // Что случилось — в отдельный файл (log.txt перезапишет перезапущенный экземпляр) и дамп для отладчика
    if (ep && ep->ExceptionRecord) {
        const auto* r = ep->ExceptionRecord;
        HMODULE mod = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)r->ExceptionAddress, &mod);
        wchar_t modName[MAX_PATH] = {};
        if (mod) GetModuleFileNameW(mod, modName, MAX_PATH);
        const uintptr_t rva = mod ? (uintptr_t)r->ExceptionAddress - (uintptr_t)mod : (uintptr_t)r->ExceptionAddress;
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t line[1024];
        const wchar_t* base = mod ? wcsrchr(modName, L'\\') : nullptr;
        swprintf_s(line, L"[%04u-%02u-%02u %02u:%02u:%02u] exception 0x%08lx at %ls+0x%llx (thread %lu)\r\n", st.wYear, st.wMonth,
                   st.wDay, st.wHour, st.wMinute, st.wSecond, r->ExceptionCode, base ? base + 1 : L"?", (unsigned long long)rva,
                   GetCurrentThreadId());
        if (HANDLE f = CreateFileW((appDataDir() + L"\\crash-log.txt").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                   OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            f != INVALID_HANDLE_VALUE) {
            std::string u8 = narrow(line);
            DWORD written = 0;
            WriteFile(f, u8.data(), (DWORD)u8.size(), &written, nullptr);
            CloseHandle(f);
        }
        if (HANDLE d = CreateFileW((appDataDir() + L"\\crash.dmp").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            d != INVALID_HANDLE_VALUE) {
            MINIDUMP_EXCEPTION_INFORMATION mei{GetCurrentThreadId(), ep, FALSE};
            MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), d, MiniDumpWithIndirectlyReferencedMemory, &mei, nullptr, nullptr);
            CloseHandle(d);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// Код выхода рабочего процесса, который watchdog завершил из-за зависания
constexpr DWORD kExitHung = 0xCFFFFFFEu;

// Окно рабочего процесса (TahoeShell.App) — по нему проверяем, отвечает ли он
HWND findChildWindow(DWORD pid) {
    HWND w = nullptr;
    while ((w = FindWindowExW(nullptr, w, L"TahoeShell.App", nullptr)) != nullptr) {
        DWORD owner = 0;
        GetWindowThreadProcessId(w, &owner);
        if (owner == pid) return w;
    }
    return nullptr;
}

// Ждём выхода рабочего процесса. Если он перестал отвечать (поток окон не берёт сообщения) дольше
// kHangMs — пишем отчёт (стеки потоков, дамп) и завершаем его: watchdog перезапустит, а панели не
// останутся замёрзшими
DWORD waitChild(const PROCESS_INFORMATION& pi) {
    constexpr ULONGLONG kHangMs = 8000;
    bool responded = false; // пока процесс запускается, окна ещё нет — это не зависание
    ULONGLONG hungSince = 0;
    int misses = 0;
    for (;;) {
        if (WaitForSingleObject(pi.hProcess, 1000) == WAIT_OBJECT_0) break;
        HWND w = findChildWindow(pi.dwProcessId);
        if (!w) continue;
        DWORD_PTR res = 0;
        if (SendMessageTimeoutW(w, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 2500, &res)) {
            responded = true;
            misses = 0;
            continue;
        }
        if (!responded) continue;
        const ULONGLONG now = GetTickCount64();
        if (misses++ == 0) hungSince = now;
        // Несколько промахов подряд и время: сон компьютера между проверками зависанием не считается
        if (misses >= 3 && now - hungSince >= kHangMs) {
            TLOG("watchdog: child not responding for %llu ms - writing hang report and restarting", now - hungSince);
            writeHangReport(pi.hProcess, pi.dwProcessId, appDataDir() + L"\\hang-log.txt", appDataDir() + L"\\hang.dmp");
            TerminateProcess(pi.hProcess, kExitHung);
            WaitForSingleObject(pi.hProcess, 5000);
            break;
        }
    }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    return code;
}

int runWatchdog(const Args& args) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\TahoeShell.Watchdog");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0; // уже запущен
    }
    logInit(appDataDir() + L"\\watchdog-log.txt");
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
    std::wstring cmd = quote(exe) + L" --child --config " + quote(args.configDir);
    if (!args.shaderDir.empty()) cmd += L" --shaders " + quote(args.shaderDir);
    if (!args.snapshot.empty()) cmd += L" --snapshot " + quote(args.snapshot);
    if (args.hover >= 0) cmd += L" --hover " + std::to_wstring(args.hover);
    if (args.openMenu >= 0) cmd += L" --open-menu " + std::to_wstring(args.openMenu);
    if (args.exitAfter) cmd += L" --exit-after";

    std::vector<ULONGLONG> crashes;
    for (;;) {
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        std::wstring line = cmd;
        if (!CreateProcessW(exe, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            TLOG("watchdog: cannot start child (%lu)", GetLastError());
            break;
        }
        CloseHandle(pi.hThread);
        const DWORD code = waitChild(pi);
        CloseHandle(pi.hProcess);
        if (code == 0) break; // обычный выход
        TLOG("watchdog: child exited with 0x%08lx%s", code, code == kExitHung ? " (hung, see hang-log.txt)" : "");
        Taskbar::restoreFromDisk();
        // Журнал упавшего экземпляра — рядом: перезапущенный начнёт log.txt заново
        CopyFileW((appDataDir() + L"\\log.txt").c_str(), (appDataDir() + L"\\log-crash.txt").c_str(), FALSE);
        // Перезапускаем только после настоящего падения (код исключения), не после «Снять задачу»
        if (code < 0xC0000000u) break;
        ULONGLONG now = GetTickCount64();
        crashes.push_back(now);
        crashes.erase(std::remove_if(crashes.begin(), crashes.end(), [&](ULONGLONG t) { return now - t > 60000; }), crashes.end());
        if (crashes.size() >= 3) {
            MessageBoxW(nullptr,
                        L"TahoeShell несколько раз завершился с ошибкой и остановлен.\n"
                        L"Панель задач Windows возвращена. Подробности — в %LOCALAPPDATA%\\TahoeShell\\log-crash.txt",
                        L"TahoeShell", MB_ICONWARNING);
            break;
        }
    }
    CloseHandle(mutex);
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    Args args = parseArgs();
    if (args.restoreTaskbar) {
        Taskbar::restoreFromDisk();
        return 0;
    }
    if (!args.videoFrames.empty()) {
        // Кадры видео для покадрового разбора анимаций (src/app/VideoFrames.cpp)
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        int code = runVideoFrames(args.videoFrames);
        CoUninitialize();
        return code;
    }
    if (!args.desktopProbe.empty()) return desk::runProbe(args.desktopProbe);
    // Снимок монитора как у «Ножниц» — с окнами DirectComposition (src/app/ScreenGrab.cpp)
    if (!args.grabScreen.empty()) return runScreenGrab(args.grabScreen);
    if (!args.autostart.empty()) {
        // Включить/выключить запуск при входе той же командой, что и настройки
        wchar_t exe[MAX_PATH * 2];
        GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
        std::wstring cmd = quote(exe) + L" --config " + quote(args.configDir);
        if (!args.shaderDir.empty()) cmd += L" --shaders " + quote(args.shaderDir);
        logInit(appDataDir() + L"utostart-log.txt");
        return setAutostart(args.autostart == L"on", cmd) ? 0 : 1;
    }
    if (!args.specimen.empty()) {
        // Образец дизайн-системы для сравнения с эталоном (src/app/Specimen.cpp)
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        int code = runSpecimen(args.configDir, args.specimen);
        CoUninitialize();
        return code;
    }
    if (!args.child) return runWatchdog(args);

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\TahoeShell.Child");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    SetUnhandledExceptionFilter(crashFilter);
    logInit(appDataDir() + L"\\log.txt");
    // OLE (а не только COM) — для перетаскивания файлов из Проводника на Dock
    if (FAILED(OleInitialize(nullptr))) return 3;
    AppOptions opts{args.configDir, args.shaderDir, args.snapshot, args.hover, args.openMenu, args.exitAfter, args.selfTest, args.appearance,
                    args.backdrop, args.desktopMenu, args.openCc};
    int code = 0;
    {
        App app;
        code = app.run(opts);
    }
    OleUninitialize();
    CloseHandle(mutex);
    return code;
}
