#include "platform/Launcher.h"
#include "core/Log.h"

#include <thread>

namespace tahoe {

namespace {

void shellExecuteAsync(std::wstring file, std::wstring args) {
    std::thread([file = std::move(file), args = std::move(args)] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        sei.lpVerb = L"open";
        sei.lpFile = file.c_str();
        sei.lpParameters = args.empty() ? nullptr : args.c_str();
        sei.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&sei)) TLOG("launch: failed %s (%lu)", narrow(file).c_str(), GetLastError());
        CoUninitialize();
    }).detach();
}

} // namespace

void launchApp(const std::wstring& source, const std::wstring& args) {
    if (source.rfind(L"aumid:", 0) == 0)
        shellExecuteAsync(L"shell:AppsFolder\\" + source.substr(6), args);
    else
        shellExecuteAsync(source, args);
}

void openShellPath(const std::wstring& path) { shellExecuteAsync(path, {}); }

void revealInExplorer(const std::wstring& path) {
    shellExecuteAsync(L"explorer.exe", L"/select,\"" + path + L"\"");
}

void activateWindow(HWND hwnd) {
    if (!IsWindow(hwnd)) return;
    if (IsIconic(hwnd)) ShowWindowAsync(hwnd, SW_RESTORE);
    if (SetForegroundWindow(hwnd)) return;
    // Запасной путь: временно разделяем очередь ввода с текущим активным потоком.
    HWND fg = GetForegroundWindow();
    DWORD fgThread = GetWindowThreadProcessId(fg, nullptr);
    DWORD self = GetCurrentThreadId();
    if (fgThread && fgThread != self && AttachThreadInput(self, fgThread, TRUE)) {
        BringWindowToTop(hwnd);
        SetForegroundWindow(hwnd);
        AttachThreadInput(self, fgThread, FALSE);
    }
}

void minimizeWindow(HWND hwnd) {
    if (IsWindow(hwnd)) ShowWindowAsync(hwnd, SW_MINIMIZE);
}

void closeWindow(HWND hwnd) {
    if (IsWindow(hwnd)) PostMessageW(hwnd, WM_CLOSE, 0, 0);
}

} // namespace tahoe
