// Real FileIndex.cpp, one virtual directory, a deterministic clock and no access to user folders.
#include "platform/FileIndex.h"
#include "core/Log.h"
#include <oledb.h>
#include <oledberr.h>
#include <shlobj.h>
#include <deque>
#include <filesystem>
#include <unordered_set>
#include <cstdio>

namespace fixture {
int seen, total, live, closed, step, count;
bool hidden, native;
ULONGLONG now=10000;
void check(bool v,const char* what) {
    if (!v) { printf("FAIL %s\n",what); std::exit(1); }
    ++count; printf("PASS %s\n",what);
}
static ULONGLONG tick() {return now;}
static std::wstring name(int id) {return L"generated-"+std::to_wstring(id)+L".txt";}
static BOOL item(WIN32_FIND_DATAW* fd) {
    if (seen>=total) return FALSE;
    fd->dwFileAttributes=hidden ? FILE_ATTRIBUTE_HIDDEN : FILE_ATTRIBUTE_NORMAL;
    wcscpy_s(fd->cFileName,name(seen++).c_str());
    now+=step;
    return TRUE;
}
static HANDLE first(const wchar_t* path,FINDEX_INFO_LEVELS level,LPVOID out,FINDEX_SEARCH_OPS op,LPVOID filter,DWORD flags){
    if(native){
        now+=4;
        return FindFirstFileExW(path,level,out,op,filter,flags);
    }
    if (live || !item(static_cast<WIN32_FIND_DATAW*>(out))) return INVALID_HANDLE_VALUE;
    ++live;
    return reinterpret_cast<HANDLE>(uintptr_t(123));
}
static BOOL next(HANDLE h,LPWIN32_FIND_DATAW out){
    if(native){now+=4;return FindNextFileW(h,out);}
    return item(out);
}
static BOOL finish(HANDLE h){if(native)return FindClose(h);++closed;--live;return TRUE;}
static HRESULT folders(REFKNOWNFOLDERID, DWORD, HANDLE, PWSTR*){return E_FAIL;}
}
#define GetTickCount64 fixture::tick
#define FindFirstFileExW fixture::first
#define FindNextFileW fixture::next
#define FindClose fixture::finish
#define SHGetKnownFolderPath fixture::folders
#include "platform/FileIndex.cpp"
#undef GetTickCount64
#undef FindFirstFileExW
#undef FindNextFileW
#undef FindClose
#undef SHGetKnownFolderPath

// These belong to the external Windows index and ranking code, outside the crawl under test.
void tahoe::logLine(const char*,...) { std::abort(); }
double tahoe::SearchService::match(const std::wstring&,const std::wstring&,bool) { std::abort(); }

int main() {
    using namespace fixture;
    using namespace tahoe::fileindex;
    auto fresh=[](int n,int cost=0){
        g_crawl=Crawl{};
        check(live==0,"previous directory closed");
        seen=closed=0; total=n; step=cost; hidden=false;
        g_crawl.started=now;
        g_crawl.queue.emplace_back(L"Q:\\Generated");
    };
    auto go=[] {return false;};
    fresh(9);
    advanceCrawl(go);
    check(seen==9 && g_crawl.entries.size()==9 && live==0 && closed==1,"small directory");
    fresh(3000,1);
    advanceCrawl([]{return seen>=80;});
    printf("cancel at 80: %zu stored\n",g_crawl.entries.size());
#ifdef TAHOE_QA_INDEX_BASE
    fresh(3000,1);
    advanceCrawl(go);
    printf("slice of 120 virtual ms: %zu stored (1 virtual ms/item)\n",g_crawl.entries.size());
    fresh(180000);
    advanceCrawl(go);
    printf("limit of %zu: %zu stored\n",kCrawlMax,g_crawl.entries.size());
#else
    check(seen==80 && live==1 && !g_crawl.done && idleWaitMs()==60000,"cancel within one directory");
    advanceCrawl([]{return true;});
    check(seen==80,"cancel before resume");
    advanceCrawl(go);
    check(seen==200 && g_crawl.entries.size()==200 && live==1 && !g_crawl.done,"resume for 120 virtual ms");
    for(int pass=0;!g_crawl.done && pass<30;++pass) advanceCrawl(go);
    check(g_crawl.done && live==0 && closed==1 && g_crawl.entries.size()==3000,"only one cursor for all slices");
    for(int i=0;i<3000;++i) if(g_crawl.entries[i].first!=name(i)) return 3;
    check(idleWaitMs()==kCrawlTtlMs-3000,"all 3000 in order with no gaps or duplication");
    fresh(3000,1);
    advanceCrawl(go);
    printf("slice of 120 virtual ms: %zu stored (1 virtual ms/item)\n",g_crawl.entries.size());
    check(seen==120 && live==1,"time budget");
    now+=kCrawlTtlMs;
    check(idleWaitMs()==0,"idle expiration");
    discardCrawl();
    check(closed==1 && !live && !g_crawl.entries.capacity() && idleWaitMs()==INFINITE,"idle release and no periodic polling");
    fresh(180000);
    advanceCrawl(go);
    printf("limit of %zu: %zu stored\n",kCrawlMax,g_crawl.entries.size());
    check(seen==150000 && g_crawl.entries.size()==kCrawlMax && !live && g_crawl.done,"hard count even in a single directory");
    advanceCrawl(go);
    check(closed==1 && seen==150000,"no re-enumeration at limit");
    fresh(10000);
    g_crawl.queue.front()=std::wstring(4096,L'x');
    advanceCrawl(go);
    check(g_crawl.done && !live && g_crawl.chars<=kCrawlChars && g_crawl.entries.size()<10000,"UTF-16 budget on long paths");
    fresh(5000,1);
    hidden=true;
    advanceCrawl(go);
    check(seen==120 && g_crawl.entries.empty() && live==1,"time budget for skipped files");
    discardCrawl();
    check(!live && closed==1,"release during incomplete enumeration");
    fresh(1000,1);
    advanceCrawl(go);
    now+=kCrawlTtlMs;
    advanceCrawl(go);
    check(!live && closed==1 && g_crawl.entries.empty(),"expired partial crawl starts fresh");
    discardCrawl();
    printf("PASS %d checks with simulated directory calls and time\n",count);
    // Real Windows enumeration, clock accelerated deterministically. Only our newly created files.
    const auto dir=std::filesystem::current_path()/(L"index-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    if (!CreateDirectoryW(dir.c_str(),nullptr)) return 4;
    constexpr int files=257;
    std::vector<std::filesystem::path> created;
    for(int i=0;i<files;++i) {
        const auto p=dir/name(i);
        HANDLE h=CreateFileW(p.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(h==INVALID_HANDLE_VALUE) break;
        created.push_back(p);
        CloseHandle(h);
    }
    native=true;
    g_crawl.started=now;
    g_crawl.queue.push_back(dir.wstring());
    int slices=0;
    while (!g_crawl.done && slices<20) {advanceCrawl(go);++slices;}
    std::unordered_set<std::wstring> unique;
    for(auto& entry:g_crawl.entries) unique.insert(entry.first);
    bool exact=g_crawl.done && slices>1 && created.size()==files && unique.size()==files && g_crawl.entries.size()==files;
    for(int i=0;i<files;++i) exact &= unique.count(name(i))==1;
    discardCrawl();
    bool cleaned=true;
    for(auto& file:created) cleaned &= DeleteFileW(file.c_str())!=0;
    cleaned &= RemoveDirectoryW(dir.c_str())!=0;
    printf("native: %zu/%d names, %d slices\n",unique.size(),files,slices);
    check(exact,"native FindNextFileW across slices");
    check(cleaned,"directory released");
#endif
    return 0;
}
