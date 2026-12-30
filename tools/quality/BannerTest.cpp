// Настоящая логика SystemOverrides.cpp, реестр и файл восстановления целиком имитируются в памяти.
#include "platform/SystemOverrides.h"
#include "core/Config.h"
#include "core/Log.h"
#include "core/Paths.h"
#include <cstdio>
#include <map>

namespace qa {
struct Record { int prior=-1; bool enabled=true, denied=false, failed=false; };
std::map<std::wstring,Record> apps;
std::string backup;
int checks=0,writes=0;
bool failBackup=false, race=false;
void check(bool ok, const char* message) {
    if(!ok) { printf("FAIL %s\n",message); std::exit(1); }
    ++checks;
}
std::wstring leaf(LPCWSTR path) {
    std::wstring s(path);
    return s.substr(s.find_last_of(L'\\')+1);
}
LONG open(HKEY,LPCWSTR path,DWORD,REGSAM,PHKEY out) {
    auto it=apps.find(leaf(path));
    if(it==apps.end()) return ERROR_FILE_NOT_FOUND;
    if(it->second.denied) return ERROR_ACCESS_DENIED;
    *out=reinterpret_cast<HKEY>(&it->second);
    return ERROR_SUCCESS;
}
LONG create(HKEY root,LPCWSTR path,DWORD,LPWSTR,DWORD,REGSAM rights,LPSECURITY_ATTRIBUTES,PHKEY out,LPDWORD) {
    apps.try_emplace(leaf(path));
    return open(root,path,0,rights,out);
}
LONG query(HKEY key,LPCWSTR prop,LPDWORD,LPDWORD type,LPBYTE data,LPDWORD size) {
    auto& rec=*reinterpret_cast<Record*>(key);
    if (type) *type = REG_DWORD;
    *size=4;
    int n=wcscmp(prop,L"Enabled")==0 ? (int)rec.enabled : rec.prior;
    if (n<0) return ERROR_FILE_NOT_FOUND;
    DWORD v=(DWORD)n;
    memcpy(data,&v,4);
    return ERROR_SUCCESS;
}
LONG write(HKEY key,LPCWSTR,DWORD,DWORD,const BYTE* data,DWORD) {
    auto& rec=*reinterpret_cast<Record*>(key);
    check(!backup.empty(),"backup exists before registry modification");
    if(rec.failed) return ERROR_ACCESS_DENIED;
    DWORD v{};
    memcpy(&v,data,4);rec.prior=(int)v;
    ++writes;return ERROR_SUCCESS;
}
LONG erase(HKEY key,LPCWSTR) {
    auto& rec=*reinterpret_cast<Record*>(key);
    check(!backup.empty(),"backup exists before registry deletion");
    if(rec.failed) return ERROR_ACCESS_DENIED;
    rec.prior=-1;
    ++writes;return ERROR_SUCCESS;
}
}
namespace tahoe {
std::wstring appDataDir() {return L"QA";}
std::wstring widen(std::string_view s){return {s.begin(),s.end()};}
std::string narrow(std::wstring_view s){ std::string out; for (auto c:s) out.push_back((char)c); return out; }
std::string readFileUtf8(const std::wstring&,bool* ok){if(ok) *ok=!qa::backup.empty(); return qa::backup;}
bool writeFileUtf8(const std::wstring&,const std::string& text) {
    if(qa::failBackup)return false;
    qa::backup=text;
    if (qa::race) qa::apps[L"Chat"].prior=0;
    return true;
}
}
#undef TLOG
#define TLOG(...) ((void)0)
#define RegOpenKeyExW qa::open
#define RegCreateKeyExW qa::create
#define RegQueryValueExW qa::query
#define RegSetValueExW qa::write
#define RegDeleteValueW qa::erase
#define RegCloseKey(...) ((void)0)
#define RegQueryInfoKeyW(...) ((void)0)
#define RegEnumKeyExW(...) (ERROR_NO_MORE_ITEMS)
#define DeleteFileW(...) (qa::backup.clear(),TRUE)
#define GetFileAttributesW(...) (qa::backup.empty()?INVALID_FILE_ATTRIBUTES:FILE_ATTRIBUTE_NORMAL)
#include "platform/SystemOverrides.cpp"

int main() {
    using namespace qa;
    using namespace tahoe::sysover;
    for(int mask=0;mask<16;++mask) {
        bool target=shouldReplace(mask&1,mask&2,mask&4,mask&8);
        check(target==(mask==7),"requested, readable, allowed, not quitting");
    }
    printf("PASS all 16 availability combinations\n");
    apps[L"Chat"]={1}; apps[L"Hidden"]={0}; apps[L"Mail"]={-1}; apps[L"Disabled"]={1,false};
    auto batch=[]{suppress({L"Chat",L"Hidden",L"Mail",L"Disabled",L"Windows.SystemToast.Update",L""});};
    failBackup=true;
    batch();
    check(writes==0&&backup.empty()&&apps[L"Chat"].prior==1,"backup failure -> no write");
    failBackup=false;
    backup="{";
    batch();restoreBanners();
    check(backup=="{"&&writes==0,"broken backup is preserved");
    backup.clear();
    batch();
    check(apps.size()==4&&overriddenCount()==2&&writes==2&&apps[L"Chat"].prior==0&&apps[L"Mail"].prior==0,"selective batch");
    check(apps[L"Disabled"].prior==1&&apps[L"Hidden"].prior==0,"skip disabled and hidden");
    batch();
    check(overriddenCount()==2&&writes==2,"idempotent");
    suppressBannerFor(L"New");
    check(overriddenCount()==3&&apps[L"New"].prior==0,"append to journal");
    apps[L"Mail"].failed=true;
    apps[L"New"].denied=true;
    restoreBanners();
    check(apps[L"Chat"].prior==1&&overriddenCount()==2,"partial restore retains failed items");
    apps[L"Mail"].failed=false; apps[L"New"].denied=false;
    restoreBanners();
    check(backup.empty()&&apps[L"Mail"].prior==-1&&apps[L"New"].prior==-1,"retry restores inherited settings");
    suppressBannerFor(L"Mail");
    apps[L"Mail"].prior=1;
    restoreBanners();
    check(backup.empty()&&apps[L"Mail"].prior==1,"manual user edit retained");
    race=true;
    suppressBannerFor(L"Chat");
    race=false;
    restoreBanners();
    check(backup.empty()&&apps[L"Chat"].prior==0,"concurrent opt-out retained");
    apps[L"Chat"]={1,true,false,true};
    suppressBannerFor(L"Chat");
    check(backup.empty()&&apps[L"Chat"].prior==1,"failed change not kept in backup");
    printf("PASS %d checks (in-memory files and registry)\n",checks);
    return 0;
}
