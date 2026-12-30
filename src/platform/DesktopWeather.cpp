#include "platform/DesktopWeather.h"
#include "core/Lang.h"
#include <winhttp.h>
#include <charconv>

namespace tahoe::board {
namespace {
constexpr auto geoHost=L"geocoding-api.open-meteo.com";
constexpr auto weatherHost=L"api.open-meteo.com";
constexpr size_t limit=64*1024;
struct Close {void operator()(void* p) const {if(p) WinHttpCloseHandle(p);}};
using Net=std::unique_ptr<void,Close>;
std::wstring decimal(double v) {
    char b[48]{};
    auto end=std::to_chars(b,b+sizeof(b),v,std::chars_format::fixed,4);
    return end.ec==std::errc{}?widen(std::string(b,end.ptr)):std::wstring{};
}
std::wstring escape(std::wstring_view name) {
    constexpr wchar_t hex[]=L"0123456789ABCDEF";
    std::wstring out;
    for(unsigned char c:narrow(std::wstring(name))) {
        if((c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9') || c=='-' || c=='.') out+=wchar_t(c);
        else {out+=L'%';out+=hex[c>>4];out+=hex[c&15];}
    }
    return out;
}
std::string request(const wchar_t* host,const std::wstring& path,const std::atomic<bool>& canceled) {
    if(canceled || (host!=geoHost && host!=weatherHost) || path.empty() || path.size()>1400) return {};
    Net session(WinHttpOpen(L"TahoeShell Weather",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,WINHTTP_NO_PROXY_NAME,
                            WINHTTP_NO_PROXY_BYPASS,0));
    if(!session || !WinHttpSetTimeouts(session.get(),3000,3500,4000,5000)) return {};
    Net connect(WinHttpConnect(session.get(),host,INTERNET_DEFAULT_HTTPS_PORT,0));
    if(!connect) return {};
    Net req(WinHttpOpenRequest(connect.get(),L"GET",path.c_str(),nullptr,WINHTTP_NO_REFERER,WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE));
    DWORD off=WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_AUTHENTICATION;
    if(!req || !WinHttpSetOption(req.get(),WINHTTP_OPTION_DISABLE_FEATURE,&off,sizeof(off)) || canceled ||
       !WinHttpSendRequest(req.get(),WINHTTP_NO_ADDITIONAL_HEADERS,0,WINHTTP_NO_REQUEST_DATA,0,0,0) ||
       canceled || !WinHttpReceiveResponse(req.get(),nullptr)) return {};
    DWORD code=0,bytes=sizeof(code);
    if(!WinHttpQueryHeaders(req.get(),WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,nullptr,&code,&bytes,nullptr) || code!=200) return {};
    std::string data;
    auto end=GetTickCount64()+7000;
    while(!canceled && GetTickCount64()<end) {
        char buf[4096];DWORD n=0;
        if(!WinHttpReadData(req.get(),buf,sizeof(buf),&n) || n+data.size()>limit) return {};
        if(!n) return data;
        data.append(buf,n);
    }
    return {};
}
bool number(const Json& j,double lo,double hi) {
    return j.isNumber() && j.num()>=lo && j.num()<=hi;
}
}
std::wstring condition(int c) {
    if(c==0) return lang::tr(L"Ясно");
    if(c<=2) return lang::tr(L"Переменная облачность");
    if(c==3) return lang::tr(L"Облачно");
    if(c==45 || c==48) return lang::tr(L"Туман");
    if(c<=57) return lang::tr(L"Морось");
    if(c<=67 || (c>=80 && c<=82)) return lang::tr(L"Дождь");
    if(c<=86) return lang::tr(L"Снег");
    return lang::tr(L"Гроза");
}
Weather fetchWeather(const std::wstring& city,bool english,const std::atomic<bool>& canceled,Fetch mock) {
    Weather out;
    if(city.empty() || cleanCity(city)!=city || canceled) return out;
    auto get=[&](const wchar_t* host,const std::wstring& path) {
        auto raw=mock?mock(host,path):request(host,path,canceled);
        if(raw.empty() || raw.size()>limit || canceled) return Json{};
        std::string error;
        auto j=Json::parse(raw,&error);
        return error.empty()?j:Json{};
    };
    auto geo=get(geoHost,L"/v1/search?count=1&format=json&language="+std::wstring(english?L"en":L"ru")+L"&name="+escape(city));
    if(!geo.isObject() || geo["error"].boolean() || canceled) return out;
    if(!geo["results"].size()) {out.state=Weather::UnknownCity;return out;}
    const auto& entry=geo["results"][size_t(0)];
    if(!number(entry["latitude"],-90,90) || !number(entry["longitude"],-180,180) || !entry["name"].isString()) return out;
    auto name=cleanCity(widen(entry["name"].str()));
    if(name.empty()) name=city;
    auto path=L"/v1/forecast?latitude="+decimal(entry["latitude"].num())+L"&longitude="+decimal(entry["longitude"].num())+
        L"&current=temperature_2m,weather_code,is_day&temperature_unit=celsius&forecast_days=1";
    if(canceled) return out;
    auto forecast=get(weatherHost,path);
    const auto& current=forecast["current"];
    if(canceled || forecast["error"].boolean() || !number(current["temperature_2m"],-110,80) ||
       !number(current["weather_code"],0,99) || !number(current["is_day"],0,1)) return out;
    const int code=int(current["weather_code"].num());
    constexpr int codes[]={0,1,2,3,45,48,51,53,55,56,57,61,63,65,66,67,71,73,75,77,80,81,82,85,86,95,96,99};
    if(std::find(std::begin(codes),std::end(codes),code)==std::end(codes) || code!=current["weather_code"].num()) return out;
    out.state=Weather::Ready;
    out.city=std::move(name);out.temperature=int(std::lround(current["temperature_2m"].num()));
    out.code=code;out.day=current["is_day"].num()==1;
    return out;
}
} // namespace tahoe::board
