// Обязательно /DTAHOE_QA_ARGUS во всех единицах трансляции. Реальный Argus не нужен.
#ifndef TAHOE_QA_ARGUS
#error Build with TAHOE_QA_ARGUS.
#endif
#include "platform/ArgusTemperature.h"
#ifdef TAHOE_QA_STATS
#include "platform/SystemStats.h"
#endif
#include "core/Json.h"
#include <iostream>
#include <atomic>
#include <thread>
#include <cmath>

using namespace tahoe;
namespace {
int cases = 0;
void check(bool ok, const char* text) {
    if (!ok) {
        std::cerr << "FAIL " << text << " Win32=" << GetLastError() << std::endl;
        std::exit(1);
    }
    ++cases;
    std::cout << "PASS " << text << std::endl;
}
void set(const char* mode) { SetEnvironmentVariableA("TAHOE_QA_MODE",mode); }
Json line() {
    std::string s;
    if (!std::getline(std::cin,s)) std::exit(0);
    return Json::parse(s);
}
void reply(const std::string& text, int id, bool err, bool split) {
    Json part = Json::object();
    part.set("type",Json(std::string("text")));
    part.set("text",Json(text));
    Json a = Json::array(); a.push(std::move(part));
    Json r = Json::object();
    r.set("content",std::move(a));
    r.set("isError",Json(err));
    Json msg = Json::object();
    msg.set("jsonrpc",Json(std::string("2.0")));
    msg.set("id",Json(id));
    msg.set("result",std::move(r));
    const auto out = msg.dump(0);
    if (split) {
        std::cout << out.substr(0,out.size()/2) << std::flush;
        Sleep(20);
        std::cout << out.substr(out.size()/2) << std::endl;
    } else std::cout << out << std::endl;
}
int fake() {
    char scenario[64]{};
    GetEnvironmentVariableA("TAHOE_QA_MODE",scenario,64);
    const std::string mode(scenario);
    wchar_t tag[96]{};
    if (GetEnvironmentVariableW(L"TAHOE_QA_STARTED",tag,96)) {
        HANDLE started = OpenEventW(EVENT_MODIFY_STATE, FALSE, tag);
        if (started) { SetEvent(started); CloseHandle(started); }
    }
    auto init = line();
    if (init["method"].str() != "initialize" || init["id"].num() != 1 || init["params"]["protocolVersion"].str() != "2025-06-18" ||
        init["params"]["clientInfo"]["name"].str() != "TahoeShell") return 8;
    if (mode=="silent-init") Sleep(10000);
    if (mode=="wrong-server") {
        std::cout << R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","serverInfo":{"name":"another"},"capabilities":{"tools":{}}}})" << std::endl;
        return 0;
    }
    std::cout << R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","serverInfo":{"name":"argus","version":"0.10.1"},"capabilities":{"tools":{}}}})" << std::endl;
    auto hello = line();
    if (hello["method"].str()!="notifications/initialized" || !hello["id"].isNull()) return 9;
    for (int seq=2;;++seq) {
        auto call = line();
        if (call["method"].str()!="tools/call" || call["id"].num()!=seq || call["params"]["name"].str()!="get_overview" ||
            !call["params"]["arguments"].isObject() || call["params"]["arguments"].size()) return 10;
        if (mode=="exit") return 0;
        if (mode=="silent" || (mode=="expiring" && seq>2)) Sleep(10000);
        if (mode=="oversize") { std::cout << std::string(300*1024,'x') << std::endl; return 0; }
        if (mode=="bad") { std::cout << "{" << std::endl; continue; }
        if (mode=="rpc-error") { std::cout << R"({"jsonrpc":"2.0","id":2,"error":{"code":-32600,"message":"unavailable"}})" << std::endl; continue; }
        if (mode=="notify")
            std::cout << R"({"jsonrpc":"2.0","method":"notifications/message","params":{}})" << std::endl;
        std::string temperature = seq==2 ? "52.75" : "53.25", age="0.2";
        if (mode=="no-sensor" || (mode=="flap" && seq==3)) temperature="null";
        if (mode=="bool") temperature="true";
        if (mode=="string") temperature="\"52\"";
        if (mode=="negative") temperature="-1";
        if (mode=="too-high") temperature="500";
        if (mode=="zero") temperature="0";
        if (mode=="stale") age="35";
        if (mode=="tray") age="30.4";
        if (mode=="expiring") age="33.8";
        if (mode=="bad-age") age="-0.01";
        if (mode=="unknown-age") age="null";
        std::string text = "{\"sampleAgeSeconds\":"+age+",\"cpu\":{\"packageCelsius\":"+temperature+
                           ",\"usagePercent\":80,\"packageWatts\":42},\"gpus\":[{\"celsius\":77}]}";
        if (mode=="missing-cpu") text=R"({"sampleAgeSeconds":0,"gpu":{"celsius":75}})";
        if (mode=="unrelated") text=R"({"sampleAgeSeconds":0,"cpu":{"usagePercent":65},"gpus":[{"celsius":75}]})";
        if (mode=="malformed") text="not an overview";
        if (mode=="large") { text.pop_back(); text += ",\"unused\":\""+std::string(100*1024,'a')+"\"}"; }
        reply(text,mode=="wrong-id"?23:seq,mode=="denied",mode=="split");
    }
}

DWORD handles() {
    DWORD n = 0;
    GetProcessHandleCount(GetCurrentProcess(),&n);
    return n;
}
#ifdef TAHOE_QA_STATS
// Действующий поток SystemStats в связке с фиктивным stdio и заглушками остальных датчиков.
void workerCases() {
    auto tag=L"Local\\TahoeQaStarted-"+std::to_wstring(GetCurrentProcessId());
    HANDLE started=CreateEventW(nullptr, TRUE, FALSE, tag.c_str());
    check(started && SetEnvironmentVariableW(L"TAHOE_QA_STARTED",tag.c_str()), "worker fixture");
    SystemStats stats;
    auto wait=[&](auto predicate, unsigned timeout=2900u) {
        ULONGLONG until=GetTickCount64()+timeout;
        do {
            if (predicate(stats.sample())) return true;
            Sleep(6);
        } while (GetTickCount64()<until);
        return false;
    };
    auto idle=[&]{return WaitForSingleObject(started,0)==WAIT_TIMEOUT;};
    set("good");
    stats.setInterval(.5f);
    stats.start(nullptr);
    stats.setActive(false,true);
    check(WaitForSingleObject(started,120)==WAIT_TIMEOUT,"hidden panel does not start client");
    stats.setActive(true);
    check(wait([](auto s){return s.cpuTemp==38.5f && s.argus==ArgusState::Off;}) && idle(), "default off uses fallback only");
    stats.setActive(true,true);
    check(wait([](auto s){return s.cpuTemp==52.75f && s.argus==ArgusState::Ok;}) && !idle(),"opt-in selects CPU package");
    ResetEvent(started);
    check(wait([](auto s){return s.cpuTemp==53.25f;}) && idle(),"worker reuses one client");
    stats.setActive(false,true);
    check(stats.sample().cpuTemp<0 && stats.sample().argus==ArgusState::Off, "hide clears displayed value");
    set("denied");
    stats.setActive(true,true);
    check(wait([](auto s){return s.cpuTemp==38.5f && s.argus==ArgusState::Unavailable;}), "permission denied falls back");
    stats.setActive(false,true);
    set("expiring");
    stats.setActive(true,true);
    check(wait([](auto s){return s.cpuTemp==52.75f && s.argus==ArgusState::Ok;}),"near-expiry sample accepted");
    check(wait([](auto s){return s.cpuTemp<0 && s.argus==ArgusState::Stale;}),"expired sample hidden during slow read");
    check(wait([](auto s){return s.cpuTemp==38.5f && s.argus==ArgusState::Unavailable;}),"slow read falls back");
    stats.setActive(false,true);
    set("silent-init");
    ResetEvent(started);
    stats.setActive(true,true);
    check(WaitForSingleObject(started,1000)==WAIT_OBJECT_0, "blocked initialization reached");
    stats.setActive(true,false);
    check(wait([](auto s){return s.cpuTemp==38.5f && s.argus==ArgusState::Off;},1100), "opt-out cancels in-flight results");
    ResetEvent(started);
    stats.setActive(true,true);
    check(WaitForSingleObject(started,1000)==WAIT_OBJECT_0, "blocked initialization restarted");
    const auto before=GetTickCount64();
    stats.stop();
    check(GetTickCount64()-before<700, "stop interrupts blocked client");
    SetEnvironmentVariableW(L"TAHOE_QA_STARTED",nullptr);
    CloseHandle(started);
}
#endif
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc==2 && std::wstring(argv[1])==L"--mcp") return fake();
    auto ok=[] {return false;};
    ArgusTemperature source;
    set("good");
    check(source.read([] {return true;}).state==ArgusState::Off, "off cancels before process creation");
    auto first=source.read(ok);
    std::cout << "first state " << (int)first.state << " value " << first.celsius << std::endl;
    check(first.state==ArgusState::Ok && first.celsius==52.75f && first.expires>GetTickCount64(), "UTF-8 stdio handshake + CPU Package");
    check(source.read(ok).celsius==53.25f, "one client reused for two queries");
    source.disconnect();
    auto initial=handles();
    auto expect=[&](const char* scenario,ArgusState state) {
        set(scenario);
        auto r=source.read(ok);
        check(r.state==state && (state==ArgusState::Ok ? r.celsius==52.75f : r.celsius<0 && !r.expires),scenario);
        source.disconnect();
    };
    for(auto mode:{"split","tray","notify","large"}) expect(mode,ArgusState::Ok);
    for(auto mode:{"no-sensor","bool","string","negative","too-high","zero","unrelated"}) expect(mode,ArgusState::NoSensor);
    for(auto mode:{"stale","bad-age","unknown-age"}) expect(mode,ArgusState::Stale);
    for(auto mode:{"denied","wrong-id","wrong-server","malformed","missing-cpu","rpc-error","bad","oversize","exit"})
        expect(mode,ArgusState::Unavailable);
    set("flap");
    check(source.read(ok).celsius==52.75f && source.read(ok).state==ArgusState::NoSensor && source.read(ok).celsius==53.25f,
          "lost reading never retained; recovery without restart");
    source.disconnect();
    set("silent");
    auto t=GetTickCount64();
    const auto failed=source.read(ok);
    auto elapsed=GetTickCount64()-t;
    std::cout << "timeout elapsed " << elapsed << " ms" << std::endl;
    check(failed.state==ArgusState::Unavailable && elapsed>=900 && elapsed<2400, "bounded timeout");
    set("good");
    t=GetTickCount64();
    check(source.read(ok).state==ArgusState::Unavailable && GetTickCount64()-t<100, "backoff after timeout");
    source.disconnect();
    check(source.read(ok).state==ArgusState::Ok,"explicit disconnect + immediate reconnect");
    source.disconnect();
    set("silent-init");
    t=GetTickCount64();
    check(source.read([&]{return GetTickCount64()-t>=100;}).state==ArgusState::Off && GetTickCount64()-t<700, "cancel hanging startup");
    set("good");
    bool repeated=true;
    for(int i=0;i<16;++i) {
        repeated &= source.read(ok).state==ArgusState::Ok;
        source.disconnect();
    }
    check(repeated,"16 process start/stop cycles");
    auto finalCount=handles();
    std::cout << "handles: " << initial << " -> " << finalCount << std::endl;
    check(initial && finalCount<=initial+1,"no handle accumulation");
#ifdef TAHOE_QA_STATS
    workerCases();
#endif
    std::cout << cases << " checks, only simulated Argus, PASS" << std::endl;
    return 0;
}
