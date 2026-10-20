#include "platform/Launcher.h"
#include "core/Log.h"

#include <shlobj.h>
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

void activateWindows(const std::vector<HWND>& windows) {
    std::vector<HWND> shown;
    for (HWND w : windows)
        if (IsWindow(w) && !IsIconic(w)) shown.push_back(w);
    if (shown.empty()) {
        // Все окна свёрнуты — как на Mac, возвращаем одно (последнее активное)
        if (!windows.empty()) activateWindow(windows.front());
        return;
    }
    // Нижние окна поднимаем без активации, верхнее — активируем: порядок внутри приложения сохраняется
    for (size_t i = shown.size(); i-- > 1;)
        SetWindowPos(shown[i], HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    activateWindow(shown.front());
}

void killWindowProcess(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid || pid == GetCurrentProcessId()) return;
    if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid)) {
        TerminateProcess(h, 1);
        CloseHandle(h);
    }
}

namespace {
std::wstring loginItemPath(const std::wstring& name) {
    PWSTR folder = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Startup, 0, nullptr, &folder))) return {};
    std::wstring safe = name;
    for (wchar_t& c : safe)
        if (wcschr(L"\\/:*?\"<>|", c)) c = L'_';
    std::wstring path = std::wstring(folder) + L"\\" + safe + L".lnk";
    CoTaskMemFree(folder);
    return path;
}
} // namespace

bool loginItemEnabled(const std::wstring& name) {
    std::wstring path = loginItemPath(name);
    return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

void setLoginItem(const std::wstring& name, const std::wstring& source, const std::wstring& args, bool on) {
    std::wstring path = loginItemPath(name);
    if (path.empty()) return;
    if (!on) {
        DeleteFileW(path.c_str());
        return;
    }
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return;
    if (source.rfind(L"aumid:", 0) == 0) {
        // Приложение из Store запускается через папку приложений оболочки
        link->SetPath(L"explorer.exe");
        link->SetArguments((L"shell:AppsFolder\\" + source.substr(6)).c_str());
    } else {
        link->SetPath(source.c_str());
        if (!args.empty()) link->SetArguments(args.c_str());
    }
    ComPtr<IPersistFile> file;
    if (SUCCEEDED(link.As(&file))) file->Save(path.c_str(), TRUE);
}

void minimizeWindow(HWND hwnd) {
    if (IsWindow(hwnd)) ShowWindowAsync(hwnd, SW_MINIMIZE);
}

void closeWindow(HWND hwnd) {
    if (IsWindow(hwnd)) PostMessageW(hwnd, WM_CLOSE, 0, 0);
}

} // namespace tahoe
