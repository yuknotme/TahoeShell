// Связь с процессом Finder (finder/FinderLink.h): имена экземпляра, поиск окна, команды, --finder-quit
#include "finder/FinderLink.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "platform/Launcher.h"
#include "finder/FolderModel.h"

namespace tahoe::finder {

Names namesFor(const std::wstring& instance) {
    Names n;
    n.instance = instance;
    const std::wstring dot = instance.empty() ? L"" : L"." + instance;
    const std::wstring dash = instance.empty() ? L"" : L"-" + instance;
    n.mutex = L"Local\\TahoeShell.Finder" + dot;
    n.ready = n.mutex + L".Ready";
    n.appClass = L"TahoeShell.FinderApp" + dot;
    n.windowClass = L"TahoeShell.Finder" + dot;
    n.shadowClass = L"TahoeShell.FinderShadow" + dot;
    n.appId = L"TahoeShell.Finder" + dot;
    const std::wstring dir = appDataDir() + L"\\";
    n.stateFile = dir + L"finder-state" + dash + L".json";
    n.windowFile = dir + L"finder-window" + dash + L".json";
    n.log = dir + L"finder-log" + dash + L".txt";
    n.launchLog = dir + L"finder-launch-log" + dash + L".txt";
    return n;
}

bool validInstance(const std::wstring& s) {
    if (s.empty() || s.size() > 32 || _wcsicmp(s.c_str(), L"Test") == 0) return false;
    for (wchar_t c : s)
        if (!(iswascii(c) && (iswalnum(c) || c == L'-' || c == L'_'))) return false;
    return true;
}


bool validAddress(const std::wstring& path) {
    if(path.size()<3 || path.size()>32760 || path.find_first_of(L"<>\"|*?/")!=path.npos ||
        std::any_of(path.begin(),path.end(),[](wchar_t c){return c<L' ';})) return false;
    if(path.starts_with(L"\\\\")) {
        auto slash=path.find(L'\\',2);
        return path.size()>3 && path[2]!=L'.' && path[2]!=L'\\' && path.find(L':')==path.npos &&
               (slash==path.npos || slash>2);
    }
    return iswascii(path[0]) && iswalpha(path[0]) && path[1]==L':' && path[2]==L'\\' && path.find(L':',2)==path.npos;
}
std::wstring quotePath(std::wstring_view path) {
    if(path.find_first_of(L"\"\r\n")!=path.npos || path.find(L'\0')!=path.npos) return {};
    // CommandLineToArgvW consumes pairs of backslashes just before quotes.
    std::wstring out(1,L'"');
    out+=path;
    for(size_t i=path.size();i && path[i-1]==L'\\';--i) out.push_back(L'\\');
    return out+L'"';
}
std::wstring arguments(const std::wstring& folder) {
    if(folder.empty()) return L"--app finder";
    if(!validAddress(folder)) return {};
    auto result=L"--app finder --path "+quotePath(folder);
    return result.size()+exeDir().size()+32<32767?result:L"";
}
void launchBrowser(const std::wstring& folder) {
    auto args=arguments(folder);
    if(!args.empty()) launchApp(exeDir()+L"\\TahoeShell.exe",args);
}
static bool sameImage(HWND window) {
    DWORD pid=0;GetWindowThreadProcessId(window,&pid);
    if(!pid) return false;
    if(pid==GetCurrentProcessId()) return true;
    HANDLE p=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!p) return false;
    std::vector<wchar_t> mine(32768),other(32768);DWORD size=DWORD(other.size());
    const bool valid=GetModuleFileNameW(nullptr,mine.data(),DWORD(mine.size())) &&
        QueryFullProcessImageNameW(p,0,other.data(),&size) && !_wcsicmp(mine.data(),other.data());
    CloseHandle(p);
    return valid;
}
bool isBrowserWindow(HWND h) {
    wchar_t name[96]{};
    return h && GetClassNameW(h,name,int(std::size(name))) && !wcscmp(name,L"TahoeShell.Finder") && sameImage(h);
}

bool Requests::put(Request request,HWND destination) {
    if(!destination || queue.size()>=limit) return false;
    if(!queue.empty() && !request.separate && !queue.back().separate && request.path==queue.back().path) return true;
    queue.push_back(std::move(request));
    if(queue.size()==1 && !PostMessageW(destination,WM_FINDER_OPEN,0,0)) {queue.clear();return false;}
    return true;
}
bool Requests::accept(const COPYDATASTRUCT& data,HWND destination) {
    if(data.dwData!=kCopyCommand || !data.lpData || data.cbData<10 ||
       data.cbData>65532 || data.cbData%sizeof(wchar_t)) return false;
    std::wstring msg(data.cbData/sizeof(wchar_t),L'\0');
    std::memcpy(msg.data(),data.lpData,data.cbData);
    if(!msg.starts_with(L"open\n")) return false;
    auto path=msg.substr(5);
    if(!path.empty() && !validAddress(path)) return false;
    return put({std::move(path)},destination);
}
std::optional<Requests::Request> Requests::pop() {
    if(queue.empty()) return {};
    auto request=std::move(queue.front());
    queue.pop_front();return request;
}

HWND findWindowOfClass(const std::wstring& cls) {
    if (HWND h = FindWindowW(cls.c_str(), nullptr); h && sameImage(h)) return h;
    struct Ctx {
        const std::wstring* cls;
        HWND found;
    } ctx{&cls, nullptr};
    EnumWindows(
        [](HWND h, LPARAM p) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(p);
            wchar_t name[128]{};
            GetClassNameW(h, name, (int)std::size(name));
            if (*c->cls != name || !sameImage(h)) return TRUE;
            c->found = h;
            return FALSE;
        },
        (LPARAM)&ctx);
    return ctx.found;
}

int quitFinder(const std::wstring& instance, DWORD timeoutMs) {
    const Names n = namesFor(instance);
    const ULONGLONG t0 = GetTickCount64();
    HWND app = findWindowOfClass(n.appClass);
    if (!app) {
        // Окна ещё нет, а мьютекс есть — Finder только запускается: дождаться готовности (в пределах времени команды)
        if (HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, n.mutex.c_str())) {
            CloseHandle(m);
            // Открыть или создать: Finder, который своё событие ещё не создал, откроет это же
            if (HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, n.ready.c_str())) {
                WaitForSingleObject(ev, timeoutMs);
                CloseHandle(ev);
            }
            app = findWindowOfClass(n.appClass);
        }
    }
    if (!app) {
        TLOG("finder-quit: no Finder%s%s", instance.empty() ? "" : " instance ", narrow(instance).c_str());
        return 1;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(app, &pid);
    HANDLE proc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    PostMessageW(app, WM_CLOSE, 0, 0);
    const DWORD left = (DWORD)std::max<LONGLONG>(0, (LONGLONG)timeoutMs - (LONGLONG)(GetTickCount64() - t0));
    bool gone = false;
    DWORD code = STILL_ACTIVE;
    if (proc) {
        gone = WaitForSingleObject(proc, left) == WAIT_OBJECT_0;
        if (gone) GetExitCodeProcess(proc, &code);
        CloseHandle(proc);
    } else {
        // Процесс не открыть (другие права) — ждём, пока пропадёт его окно
        const ULONGLONG until = GetTickCount64() + left;
        while (!(gone = !IsWindow(app)) && GetTickCount64() < until) Sleep(50);
    }
    TLOG("finder-quit: pid %lu %s in %llu ms (exit code %ld)", pid, gone ? "exited" : "did NOT exit", GetTickCount64() - t0, (long)code);
    return gone ? 0 : 2;
}

} // namespace tahoe::finder
