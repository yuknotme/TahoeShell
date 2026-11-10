#include "platform/Autostart.h"
#include "core/Log.h"
#include "core/Paths.h"

#define SECURITY_WIN32
#include <security.h>

#include <fstream>
#include <taskschd.h>

namespace tahoe {

namespace {
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kValue[] = L"TahoeShell";
constexpr wchar_t kTask[] = L"TahoeShell";

// Запуск schtasks.exe без окна; возвращает код выхода (−1 — не запустился)
int runSchtasks(const std::wstring& args) {
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring exe = std::wstring(sys) + L"\\schtasks.exe";
    std::wstring line = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        TLOG("autostart: schtasks did not start (%lu)", GetLastError());
        return -1;
    }
    WaitForSingleObject(pi.hProcess, 15000);
    DWORD code = (DWORD)-1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}

std::wstring xmlEscape(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : s) {
        if (c == L'&') out += L"&amp;";
        else if (c == L'<') out += L"&lt;";
        else if (c == L'>') out += L"&gt;";
        else if (c == L'"') out += L"&quot;";
        else out += c;
    }
    return out;
}

// «DOMAIN\user» для триггера входа и субъекта задачи
std::wstring currentUser() {
    wchar_t name[512];
    ULONG n = (ULONG)std::size(name);
    if (GetUserNameExW(NameSamCompatible, name, &n)) return name;
    DWORD m = (DWORD)std::size(name);
    if (GetUserNameW(name, &m)) return name;
    return L"";
}

// Командная строка «"exe" args» → exe и args
void splitCommand(const std::wstring& cmd, std::wstring& exe, std::wstring& args) {
    if (!cmd.empty() && cmd[0] == L'"') {
        size_t q = cmd.find(L'"', 1);
        exe = cmd.substr(1, q == std::wstring::npos ? std::wstring::npos : q - 1);
        args = q == std::wstring::npos ? L"" : cmd.substr(q + 1);
    } else {
        size_t sp = cmd.find(L' ');
        exe = cmd.substr(0, sp);
        args = sp == std::wstring::npos ? L"" : cmd.substr(sp + 1);
    }
    while (!args.empty() && args[0] == L' ') args.erase(0, 1);
}

// Задача планировщика «при входе этого пользователя», без задержки и без условий питания/простоя:
// запись в Run Explorer обрабатывает с задержкой и может молча пропустить [M] (ПК пользователя, 21.10.2026:
// соседние записи Run запустились, наша — нет, ни разу за 7 дней; причина в Explorer не видна)
bool setTask(bool enabled, const std::wstring& commandLine) {
    if (!enabled) {
        int code = runSchtasks(L"/Delete /F /TN \"" + std::wstring(kTask) + L"\"");
        TLOG("autostart: task delete -> %d", code);
        return code == 0 || code == 1; // 1 — задачи и не было
    }
    std::wstring exe, args;
    splitCommand(commandLine, exe, args);
    const std::wstring user = xmlEscape(currentUser());
    std::wstring xml =
        L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\n"
        L"<Task version=\"1.4\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\n"
        L"  <RegistrationInfo><Description>TahoeShell: Dock и строка меню при входе в систему</Description></RegistrationInfo>\n"
        L"  <Triggers><LogonTrigger><Enabled>true</Enabled>" + (user.empty() ? L"" : L"<UserId>" + user + L"</UserId>") +
        L"</LogonTrigger></Triggers>\n"
        L"  <Principals><Principal id=\"Author\">" + (user.empty() ? L"" : L"<UserId>" + user + L"</UserId>") +
        L"<LogonType>InteractiveToken</LogonType><RunLevel>LeastPrivilege</RunLevel></Principal></Principals>\n"
        L"  <Settings>\n"
        L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\n"
        L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\n"
        L"    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\n"
        L"    <AllowHardTerminate>false</AllowHardTerminate>\n"
        L"    <StartWhenAvailable>true</StartWhenAvailable>\n"
        L"    <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>\n"
        L"    <IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd><RestartOnIdle>false</RestartOnIdle></IdleSettings>\n"
        L"    <AllowStartOnDemand>true</AllowStartOnDemand>\n"
        L"    <Enabled>true</Enabled>\n"
        L"    <Hidden>false</Hidden>\n"
        L"    <RunOnlyIfIdle>false</RunOnlyIfIdle>\n"
        L"    <WakeToRun>false</WakeToRun>\n"
        L"    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\n"
        L"    <Priority>5</Priority>\n"
        L"  </Settings>\n"
        L"  <Actions Context=\"Author\"><Exec><Command>" + xmlEscape(exe) + L"</Command><Arguments>" + xmlEscape(args) +
        L"</Arguments></Exec></Actions>\n"
        L"</Task>\n";
    const std::wstring path = appDataDir() + L"\\autostart-task.xml";
    {
        std::ofstream f(path, std::ios::binary);
        if (!f) {
            TLOG("autostart: cannot write %ls", path.c_str());
            return false;
        }
        const wchar_t bom = 0xFEFF;
        f.write(reinterpret_cast<const char*>(&bom), sizeof(bom));
        f.write(reinterpret_cast<const char*>(xml.data()), xml.size() * sizeof(wchar_t));
    }
    int code = runSchtasks(L"/Create /F /TN \"" + std::wstring(kTask) + L"\" /XML \"" + path + L"\"");
    TLOG("autostart: task create -> %d", code);
    return code == 0;
}

} // namespace

bool elevatedTaskExists(const std::wstring& name) { return runSchtasks(L"/Query /TN \"" + name + L"\"") == 0; }

std::wstring taskProgram(const std::wstring& name) {
    // Планировщик через COM (читать задачу можно и без прав администратора); поток — свой, COM — здесь же
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::wstring out;
    {
        ComPtr<ITaskService> svc;
        ComPtr<ITaskFolder> root;
        ComPtr<IRegisteredTask> task;
        ComPtr<ITaskDefinition> def;
        ComPtr<IActionCollection> actions;
        ComPtr<IAction> action;
        ComPtr<IExecAction> exec;
        VARIANT empty{};
        BSTR folder = SysAllocString(L"\\"), taskName = SysAllocString(name.c_str()), path = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&svc))) &&
            SUCCEEDED(svc->Connect(empty, empty, empty, empty)) && SUCCEEDED(svc->GetFolder(folder, &root)) &&
            SUCCEEDED(root->GetTask(taskName, &task)) && SUCCEEDED(task->get_Definition(&def)) && SUCCEEDED(def->get_Actions(&actions)) &&
            SUCCEEDED(actions->get_Item(1, &action)) && SUCCEEDED(action.As(&exec)) && SUCCEEDED(exec->get_Path(&path)) && path)
            out = path;
        SysFreeString(path);
        SysFreeString(taskName);
        SysFreeString(folder);
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return out;
}

bool runTask(const std::wstring& name) { return runSchtasks(L"/Run /TN \"" + name + L"\"") == 0; }

bool setElevatedTask(const std::wstring& name, bool enabled, const std::wstring& exe, const std::wstring& args, const std::wstring& description) {
    std::wstring params;
    std::wstring path;
    if (enabled) {
        const std::wstring user = xmlEscape(currentUser());
        const std::wstring xml =
            L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\n"
            L"<Task version=\"1.4\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\n"
            L"  <RegistrationInfo><Description>" + xmlEscape(description) + L"</Description></RegistrationInfo>\n"
            L"  <Triggers />\n"
            L"  <Principals><Principal id=\"Author\">" + (user.empty() ? L"" : L"<UserId>" + user + L"</UserId>") +
            L"<LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>\n"
            L"  <Settings>\n"
            L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\n"
            L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\n"
            L"    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\n"
            L"    <AllowHardTerminate>true</AllowHardTerminate>\n"
            L"    <IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd><RestartOnIdle>false</RestartOnIdle></IdleSettings>\n"
            L"    <AllowStartOnDemand>true</AllowStartOnDemand>\n"
            L"    <Enabled>true</Enabled>\n"
            L"    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\n"
            L"    <Priority>5</Priority>\n"
            L"  </Settings>\n"
            L"  <Actions Context=\"Author\"><Exec><Command>" + xmlEscape(exe) + L"</Command><Arguments>" + xmlEscape(args) +
            L"</Arguments></Exec></Actions>\n"
            L"</Task>\n";
        path = appDataDir() + L"\\elevated-task.xml";
        std::ofstream f(path, std::ios::binary);
        if (!f) return false;
        const wchar_t bom = 0xFEFF;
        f.write(reinterpret_cast<const char*>(&bom), sizeof(bom));
        f.write(reinterpret_cast<const char*>(xml.data()), xml.size() * sizeof(wchar_t));
        f.close();
        params = L"/Create /F /TN \"" + name + L"\" /XML \"" + path + L"\"";
    } else {
        params = L"/Delete /F /TN \"" + name + L"\"";
    }
    // С правами администратора: Windows спросит пользователя
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring schtasks = std::wstring(sys) + L"\\schtasks.exe";
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NO_CONSOLE;
    sei.lpVerb = L"runas";
    sei.lpFile = schtasks.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) {
        TLOG("elevated task: %s refused (%lu)", enabled ? "create" : "delete", GetLastError()); // отказались в окне Windows
        return false;
    }
    WaitForSingleObject(sei.hProcess, 30000);
    DWORD code = (DWORD)-1;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    if (!path.empty()) DeleteFileW(path.c_str());
    TLOG("elevated task: %s -> %lu", enabled ? "create" : "delete", code);
    return code == 0 || (!enabled && code == 1);
}

bool autostartEnabled() {
    DWORD size = 0;
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValue, RRF_RT_REG_SZ, nullptr, nullptr, &size) == ERROR_SUCCESS;
}

bool repairAutostart(const std::wstring& commandLine) {
    // Автозапуск выключен — нечего чинить (включает его только пользователь)
    wchar_t buf[4096];
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValue, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return true;
    // Чиним, только если записанной программы больше нет на диске — папку перенесли или переименовали. Другая, но
    // существующая программа в автозапуске — выбор пользователя (запустили копию из другой папки, сборку для проверки):
    // её не трогаем, иначе любой запуск копии переписывал бы автозапуск на себя
    {
        std::wstring oldExe, oldArgs;
        splitCommand(buf, oldExe, oldArgs);
        if (!oldExe.empty() && GetFileAttributesW(oldExe.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    }
    // Папку программы перенесли или переименовали: в Run и в задаче — старый путь, при входе ничего не стартовало, а
    // переключатель показывал «включено». Совпадает всё — ни schtasks, ни записи: только реестр и чтение задачи
    bool same = _wcsicmp(buf, commandLine.c_str()) == 0;
    if (same) {
        std::wstring exe, args;
        splitCommand(commandLine, exe, args);
        const std::wstring program = taskProgram(kTask);
        same = program.empty() || _wcsicmp(program.c_str(), exe.c_str()) == 0; // задачи нет — работает запасной Run
    }
    if (same) return true;
    TLOG("autostart: command moved (%ls) - rewriting", buf);
    return setAutostart(true, commandLine);
}

bool setAutostart(bool enabled, const std::wstring& commandLine) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
    LSTATUS r;
    if (enabled)
        r = RegSetValueExW(key, kValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(commandLine.c_str()),
                           (DWORD)((commandLine.size() + 1) * sizeof(wchar_t)));
    else
        r = RegDeleteValueW(key, kValue);
    RegCloseKey(key);
    TLOG("autostart: %s -> %ld", enabled ? "on" : "off", r);
    const bool runOk = r == ERROR_SUCCESS || (!enabled && r == ERROR_FILE_NOT_FOUND);
    // Задача планировщика — основной путь; Run остаётся запасным (второй экземпляр отсечёт мьютекс сторожа)
    const bool taskOk = setTask(enabled, commandLine);
    return runOk && taskOk;
}

} // namespace tahoe
