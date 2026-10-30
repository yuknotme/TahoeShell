#include "platform/MinimizeGate.h"
#include "platform/Autostart.h"
#include "core/Log.h"
#include "HookProtocol.h"
#include <thread>

namespace tahoe {

namespace {
MinimizeGate* g_gate = nullptr;

std::wstring exeDir() {
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf));
    std::wstring p(buf, n);
    return p.substr(0, p.find_last_of(L'\\') + 1);
}

void launch(const std::wstring& exe, const std::wstring& args) {
    std::wstring line = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        TLOG("minimize gate: %ls did not start (%lu)", exe.c_str(), GetLastError());
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}
} // namespace

LRESULT CALLBACK MinimizeGate::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_gate && hwnd == g_gate->hwnd_ && msg == g_gate->message_ && g_gate->message_) {
        HWND window = reinterpret_cast<HWND>(wp);
        return g_gate->onMinimizing_ ? g_gate->onMinimizing_(window, (lp & tahoehook::kForeignFlag) != 0) : tahoehook::kLeave;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool MinimizeGate::create(std::function<LRESULT(HWND, bool)> onMinimizing) {
    if (hwnd_) return true;
    onMinimizing_ = std::move(onMinimizing);
    message_ = RegisterWindowMessageW(tahoehook::kMinimizingMessage);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = tahoehook::kGateClass;
    RegisterClassExW(&wc);
    g_gate = this;
    hwnd_ = CreateWindowExW(0, tahoehook::kGateClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    if (!hwnd_) {
        TLOG("minimize gate: window not created (%lu)", GetLastError());
        return false;
    }
    // Спрашивать могут и программы с меньшими правами (низкий уровень целостности, AppContainer): им сообщение — можно
    ChangeWindowMessageFilterEx(hwnd_, message_, MSGFLT_ALLOW, nullptr);
    return true;
}

void MinimizeGate::destroy() {
    for (auto& [tid, h] : own_) UnhookWindowsHookEx(h);
    own_.clear();
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    g_gate = nullptr;
}

void MinimizeGate::startHosts() {
    // В фоне: schtasks — отдельный процесс (~0.1 с), поток окон его не ждёт. Помощники сами найдут шлюз и будут жить,
    // пока жива оболочка; второй экземпляр помощника не запустится (мьютекс)
    std::thread([dir = exeDir()] {
        launch(dir + L"TahoeHookHost.exe", L"--role normal");
        launch(dir + L"TahoeHookHost32.exe", L"--role normal");
        // Помощник администратора — если его задание создано (иначе schtasks просто откажет)
        if (runTask(tahoehook::kElevatedTask)) TLOG("minimize gate: administrator helper started");
    }).detach();
}

bool MinimizeGate::elevatedInstalled() { return elevatedTaskExists(tahoehook::kElevatedTask); }

bool MinimizeGate::installElevated(bool on) {
    const bool ok = setElevatedTask(tahoehook::kElevatedTask, on, exeDir() + L"TahoeHookHost.exe", L"--role elevated",
                                    L"TahoeShell: окна программ администратора сворачиваются в Dock без мигания");
    if (ok && on) runTask(tahoehook::kElevatedTask);
    return ok;
}

bool MinimizeGate::hookThread(DWORD tid) {
    if (!tid || own_.count(tid)) return true;
    if (!dll_) dll_ = LoadLibraryW((exeDir() + L"TahoeHook.dll").c_str());
    auto proc = dll_ ? reinterpret_cast<HOOKPROC>(GetProcAddress(dll_, tahoehook::kHookProc)) : nullptr;
    HHOOK h = proc ? SetWindowsHookExW(WH_CBT, proc, dll_, tid) : nullptr;
    if (!h) {
        TLOG("minimize gate: hook on own thread %lu failed (%lu)", tid, GetLastError());
        return false;
    }
    own_[tid] = h;
    return true;
}

void MinimizeGate::unhookThread(DWORD tid) {
    auto it = own_.find(tid);
    if (it == own_.end()) return;
    UnhookWindowsHookEx(it->second);
    own_.erase(it);
}

} // namespace tahoe
