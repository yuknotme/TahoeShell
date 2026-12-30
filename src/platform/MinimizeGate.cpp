#include "platform/MinimizeGate.h"
#include "platform/Autostart.h"
#include "core/Config.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "HookProtocol.h"
#include <fstream>
#include <thread>

namespace tahoe {

namespace {
MinimizeGate* g_gate = nullptr;

// Папка программы с косой чертой на конце (рядом — помощники и крючок)
std::wstring hostDir() {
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
    if (g_gate && hwnd == g_gate->hwnd_ && msg == g_gate->transition_ && g_gate->transition_)
        return g_gate->onTransition ? g_gate->onTransition(reinterpret_cast<HWND>(wp), lp) : tahoehook::kTransitionLeave;
    if (g_gate && hwnd == g_gate->hwnd_ && msg == g_gate->captureKey_ && g_gate->captureKey_) {
        if (g_gate->onCaptureKey) g_gate->onCaptureKey(wp, lp);
        return 0;
    }
    if (g_gate && hwnd == g_gate->hwnd_ && msg == g_gate->battery_ && g_gate->battery_) {
        if (g_gate->onBattery) g_gate->onBattery(wp == tahoehook::kBatteryNone ? -1 : (int)wp, (int)lp);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void MinimizeGate::setResizeAnimation(bool on) {
    if (!hwnd_) return;
    if (on) SetPropW(hwnd_,tahoehook::kResizeEnabled,reinterpret_cast<HANDLE>(1));
    else RemovePropW(hwnd_,tahoehook::kResizeEnabled);
}

void MinimizeGate::setCaptureFlags(UINT_PTR flags) {
    if (flags == captureFlags_) return;
    captureFlags_ = flags;
    if (!hwnd_) return;
    if (flags) SetPropW(hwnd_, tahoehook::kCaptureProp, reinterpret_cast<HANDLE>(flags));
    else RemovePropW(hwnd_, tahoehook::kCaptureProp);
}

bool MinimizeGate::create(std::function<LRESULT(HWND, bool)> onMinimizing) {
    if (hwnd_) return true;
    onMinimizing_ = std::move(onMinimizing);
    message_ = RegisterWindowMessageW(tahoehook::kMinimizingMessage);
    transition_ = RegisterWindowMessageW(tahoehook::kTransitionMessage);
    captureKey_ = RegisterWindowMessageW(tahoehook::kCaptureKeyMessage);
    battery_ = RegisterWindowMessageW(tahoehook::kBatteryMessage);
    // Просьба помощнику администратора «спроси заряд трекпада»: событие — до помощников (они откроют его при старте)
    if (!batteryRequest_) batteryRequest_ = CreateEventW(nullptr, FALSE, FALSE, tahoehook::kBatteryRequestEvent);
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
    ChangeWindowMessageFilterEx(hwnd_, transition_, MSGFLT_ALLOW, nullptr);
    return true;
}

void MinimizeGate::requestBattery() {
    if (batteryRequest_) SetEvent(batteryRequest_);
}

void MinimizeGate::destroy() {
    for (auto& [tid, h] : own_) {
        UnhookWindowsHookEx(h.cbt);
        if (h.wnd) UnhookWindowsHookEx(h.wnd);
    }
    own_.clear();
    if (hwnd_) {
        RemovePropW(hwnd_, tahoehook::kCaptureProp);
        DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
    g_gate = nullptr;
    if (batteryRequest_) CloseHandle(batteryRequest_);
    batteryRequest_ = nullptr;
}

void MinimizeGate::startHosts() {
    // В фоне: schtasks — отдельный процесс (~0.1 с), поток окон его не ждёт. Помощники сами найдут шлюз и будут жить,
    // пока жива оболочка; второй экземпляр помощника не запустится (мьютекс)
    std::thread([dir = hostDir()] {
        launch(dir + L"TahoeHookHost.exe", L"--role normal");
        launch(dir + L"TahoeHookHost32.exe", L"--role normal");
        // [M] Помощник администратора: задания нет (новый ПК, обновились с прежней версии) или оно от другой папки
        // программы (переносную версию переложили) — Windows спросит права сама, один раз (пользователь: «чтобы команда
        // сама вводилась»). Отказались в окне Windows — больше не спрашиваем для этой папки (elevated-helper-declined.txt)
        const std::wstring program = taskProgram(tahoehook::kElevatedTask), host = dir + L"TahoeHookHost.exe";
        if (!program.empty() && _wcsicmp(program.c_str(), host.c_str()) == 0) {
            if (runTask(tahoehook::kElevatedTask)) TLOG("minimize gate: administrator helper started");
            return;
        }
        const std::wstring marker = appDataDir() + L"\\elevated-helper-declined.txt";
        bool ok = false;
        if (readFileUtf8(marker, &ok) == narrow(dir) && ok) {
            TLOG("minimize gate: administrator helper was declined for this folder - not asking again");
            return;
        }
        TLOG("minimize gate: administrator helper %s - asking Windows for administrator rights",
             program.empty() ? "not installed" : "points to another folder");
        if (installElevated(true)) {
            DeleteFileW(marker.c_str());
            TLOG("minimize gate: administrator helper installed and started");
        } else {
            std::ofstream(marker, std::ios::binary) << narrow(dir);
        }
    }).detach();
}

bool MinimizeGate::elevatedInstalled() { return elevatedTaskExists(tahoehook::kElevatedTask); }

bool MinimizeGate::installElevated(bool on) {
    const bool ok = setElevatedTask(tahoehook::kElevatedTask, on, hostDir() + L"TahoeHookHost.exe", L"--role elevated",
                                    L"TahoeShell: окна программ администратора сворачиваются в Dock без мигания");
    if (ok && on) runTask(tahoehook::kElevatedTask);
    return ok;
}

bool MinimizeGate::hookThread(DWORD tid) {
    if (!tid || own_.count(tid)) return true;
    if (!dll_) dll_ = LoadLibraryW((hostDir() + L"TahoeHook.dll").c_str());
    auto proc = dll_ ? reinterpret_cast<HOOKPROC>(GetProcAddress(dll_, tahoehook::kHookProc)) : nullptr;
    HHOOK h = proc ? SetWindowsHookExW(WH_CBT, proc, dll_, tid) : nullptr;
    if (!h) {
        TLOG("minimize gate: hook on own thread %lu failed (%lu)", tid, GetLastError());
        return false;
    }
    auto wndHook = reinterpret_cast<HOOKPROC>(GetProcAddress(dll_, tahoehook::kWndHookProc));
    own_[tid] = OwnHooks{h, wndHook ? SetWindowsHookExW(WH_CALLWNDPROC, wndHook, dll_, tid) : nullptr};
    return true;
}

void MinimizeGate::unhookThread(DWORD tid) {
    auto it = own_.find(tid);
    if (it == own_.end()) return;
    UnhookWindowsHookEx(it->second.cbt);
    if (it->second.wnd) UnhookWindowsHookEx(it->second.wnd);
    own_.erase(it);
}

} // namespace tahoe
