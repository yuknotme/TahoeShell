#include "platform/AppStoreIcons.h"
#include "core/Json.h"
#include "core/Log.h"
#include "platform/AppleIcons.h"

#include <shlobj.h>
#include <wincodec.h>
#include <winhttp.h>

#include <atomic>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#pragma comment(lib, "winhttp.lib")

namespace tahoe::appstore {

namespace {

std::mutex g_mutex;
std::thread g_thread;
HANDLE g_stop = nullptr;           // событие «заканчивай»
std::atomic<bool> g_running{false};
std::mutex g_reqMutex;
HINTERNET g_req = nullptr;         // идущий запрос: stop() закрывает его, и ожидание ответа обрывается

constexpr int kRetryDays = 30;     // не нашлось — снова искать через месяц
constexpr DWORD kPauseMs = 3000;   // между запросами (поиск App Store разрешает около 20 в минуту)
// [≈] Оболочке о новых значках — не чаще раза в 15 с (остальные — следом, одним сообщением): каждое сообщение — заново
// вся выгрузка в потоке окон и запрос значков всеми Dock, и при значке на каждый запрос (раз в ~3 с) Dock дёргался
constexpr ULONGLONG kNotifyEveryMs = 15000;

std::string readUtf8(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// GET по https: тело ответа не больше maxBytes; false — не вышло (нет сети, не 200, слишком большое)
bool httpGet(const std::wstring& url, std::string& body, size_t maxBytes) {
    wchar_t host[256] = {}, path[4096] = {};
    URL_COMPONENTS uc{sizeof(uc)};
    uc.lpszHostName = host;
    uc.dwHostNameLength = (DWORD)std::size(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = (DWORD)std::size(path);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) return false;
    HINTERNET session = WinHttpOpen(L"TahoeShell", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return false;
    WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);
    HINTERNET conn = WinHttpConnect(session, host, uc.nPort, 0);
    HINTERNET req = conn ? WinHttpOpenRequest(conn, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                         : nullptr;
    if (req) {
        std::lock_guard<std::mutex> l(g_reqMutex);
        if (g_stop && WaitForSingleObject(g_stop, 0) == WAIT_OBJECT_0) {
            WinHttpCloseHandle(req);
            req = nullptr;
        }
        g_req = req;
    }
    bool ok = req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr);
    DWORD status = 0, len = sizeof(status);
    if (ok)
        ok = WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len,
                                 WINHTTP_NO_HEADER_INDEX) &&
             status == 200;
    while (ok) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail)) ok = false;
        if (!ok || !avail) break;
        const size_t at = body.size();
        if (at + avail > maxBytes) {
            ok = false;
            break;
        }
        body.resize(at + avail);
        DWORD got = 0;
        if (!WinHttpReadData(req, body.data() + at, avail, &got)) ok = false;
        body.resize(at + got);
    }
    {
        std::lock_guard<std::mutex> l(g_reqMutex);
        if (req && g_req == req) WinHttpCloseHandle(req); // иначе его уже закрыл stop()
        g_req = nullptr;
    }
    if (conn) WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return ok;
}

std::wstring urlEncode(const std::wstring& s) {
    std::wstring out;
    for (unsigned char c : narrow(s)) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += (wchar_t)c;
        } else {
            wchar_t b[4];
            swprintf_s(b, L"%%%02X", c);
            out += b;
        }
    }
    return out;
}

// Что искать: название без скобок, разрядности и версии («OBS Studio (64bit)» → OBS Studio, «FL Studio 21» → FL Studio)
std::wstring searchTerm(const std::wstring& name) {
    std::wstring t;
    int depth = 0;
    for (wchar_t c : name) {
        if (c == L'(') ++depth;
        else if (c == L')') depth = std::max(0, depth - 1);
        else if (!depth) t += c;
    }
    std::vector<std::wstring> w;
    std::wistringstream ss(t);
    for (std::wstring x; ss >> x;) w.push_back(x);
    while (w.size() > 1 && (iswdigit(w.back()[0]) || (w.back().size() > 1 && towlower(w.back()[0]) == L'v' && iswdigit(w.back()[1])))) w.pop_back();
    std::wstring out;
    for (const std::wstring& x : w) out += (out.empty() ? L"" : L" ") + x;
    return out;
}

} // namespace

// Подходит ли программа App Store: программа для Mac, то же название (подзаголовок после «:» / « - » не в счёт;
// «Microsoft Copilot» = «Copilot» от Microsoft) и тот же издатель (у переименованной пользователем — только название)
bool fits(const macicons::WantedApp& w, const Json& r) {
    if (r["kind"].str("") != "mac-software" || r["artworkUrl512"].str("").empty()) return false;
    std::wstring track = widen(r["trackName"].str(""));
    for (const wchar_t* sep : {L":", L" - ", L" – ", L" — "})
        if (const size_t p = track.find(sep); p != std::wstring::npos && p > 0) track.resize(p);
    const std::wstring artist = widen(r["artistName"].str("")), seller = widen(r["sellerName"].str("")), bundle = widen(r["bundleId"].str(""));
    const std::wstring tk = macicons::appKey(track), wk = macicons::appKey(w.name);
    bool name = !tk.empty() && tk == wk;
    if (!name && !w.renamed) name = tk == macicons::appKey(artist.substr(0, artist.find(L' ')) + L" " + w.name);
    return name && macicons::samePublisher(w.publisher, artist + L" " + seller + L" " + bundle);
}

namespace {

// Картинка App Store (сетка значков Mac: прозрачные поля, сквиркл посередине) → icon@N.png всех размеров выгрузки.
// false — не значок Mac (квадрат без полей) или не PNG
bool saveSizes(const std::string& png, const std::wstring& dir) {
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> in;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> pbgra;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) || FAILED(wic->CreateStream(&in)) ||
        FAILED(in->InitializeFromMemory((BYTE*)png.data(), (DWORD)png.size())) ||
        FAILED(wic->CreateDecoderFromStream(in.Get(), &GUID_ContainerFormatPng, WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(dec->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&pbgra)) ||
        FAILED(pbgra->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    UINT w = 0, h = 0;
    pbgra->GetSize(&w, &h);
    if (w != h || w < 512) return false;
    // Уголок прозрачный — у значков Mac поля сетки (у картинок iPhone-программ их нет)
    BYTE corner[4] = {};
    WICRect one{2, 2, 1, 1};
    if (FAILED(pbgra->CopyPixels(&one, 4, 4, corner)) || corner[3] != 0) return false;
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    for (int s : macicons::iconSizes()) {
        ComPtr<IWICBitmapScaler> scaler;
        ComPtr<IWICFormatConverter> bgra;
        ComPtr<IWICStream> out;
        ComPtr<IWICBitmapEncoder> enc;
        ComPtr<IWICBitmapFrameEncode> fe;
        const std::wstring file = dir + L"\\icon@" + std::to_wstring(s) + L".png", tmp = file + L".tmp";
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        bool ok = SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
                  SUCCEEDED(scaler->Initialize(pbgra.Get(), s, s, WICBitmapInterpolationModeHighQualityCubic)) &&
                  SUCCEEDED(wic->CreateFormatConverter(&bgra)) &&
                  SUCCEEDED(bgra->Initialize(scaler.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
                  SUCCEEDED(wic->CreateStream(&out)) && SUCCEEDED(out->InitializeFromFilename(tmp.c_str(), GENERIC_WRITE)) &&
                  SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && SUCCEEDED(enc->Initialize(out.Get(), WICBitmapEncoderNoCache)) &&
                  SUCCEEDED(enc->CreateNewFrame(&fe, nullptr)) && SUCCEEDED(fe->Initialize(nullptr)) && SUCCEEDED(fe->SetSize(s, s)) &&
                  SUCCEEDED(fe->SetPixelFormat(&fmt)) && SUCCEEDED(fe->WriteSource(bgra.Get(), nullptr)) && SUCCEEDED(fe->Commit()) &&
                  SUCCEEDED(enc->Commit());
        fe.Reset();
        enc.Reset();
        out.Reset();
        if (ok) ok = MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
        if (!ok) {
            DeleteFileW(tmp.c_str());
            return false;
        }
    }
    return true;
}

std::wstring safeName(std::wstring s) {
    for (wchar_t& c : s)
        if (wcschr(L"/\\:*?\"<>|=,", c)) c = L'_';
    return s;
}

void run(HWND notify, UINT msg) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    // Не мешаем первым секундам после запуска
    if (WaitForSingleObject(g_stop, 15000) == WAIT_TIMEOUT) {
        const std::wstring root = appleicons::root();
        const std::wstring missPath = root + L"\\appstore-misses.json";
        Json misses = Json::parse(readUtf8(missPath));
        if (!misses.isObject()) misses = Json::object();
        const double now = (double)time(nullptr);
        int found = 0, asked = 0;
        bool pending = false; // новые значки, о которых оболочка ещё не знает
        ULONGLONG notified = 0;
        auto notifyShell = [&] {
            PostMessageW(notify, msg, 0, 0); // новые значки — оболочке
            notified = GetTickCount64();
            pending = false;
        };
        for (const macicons::WantedApp& w : macicons::wantedApps()) {
            if (WaitForSingleObject(g_stop, 0) == WAIT_OBJECT_0) break;
            const std::string key = narrow(w.name);
            if (now - misses[key].num(0) < kRetryDays * 86400.0) continue;
            ++asked;
            std::wstring why;
            if (!fetch(w, root, &why).empty()) {
                ++found;
                pending = true;
            } else {
                misses.set(key, Json(now));
                std::ofstream(missPath, std::ios::binary | std::ios::trunc) << misses.dump(1);
            }
            // Проверяем и после промахов: найденное раньше не ждёт следующей находки
            if (pending && (!notified || GetTickCount64() - notified >= kNotifyEveryMs)) notifyShell();
            TLOG("appstore: %s -> %s", key.c_str(), why.empty() ? "ok" : narrow(why).c_str());
            if (WaitForSingleObject(g_stop, kPauseMs) == WAIT_OBJECT_0) break;
        }
        // Отложенные — одним сообщением в конце (оболочка закрывается — уже не нужно)
        if (pending && WaitForSingleObject(g_stop, 0) == WAIT_TIMEOUT) notifyShell();
        TLOG("appstore: asked %d, found %d", asked, found);
    }
    CoUninitialize();
    g_running = false;
}

} // namespace

std::wstring fetch(const macicons::WantedApp& app, const std::wstring& dest, std::wstring* why) {
    auto fail = [&](const wchar_t* w) {
        if (why) *why = w;
        return std::wstring();
    };
    const std::wstring term = searchTerm(app.name);
    if (term.empty()) return fail(L"no name");
    std::string body;
    if (!httpGet(L"https://itunes.apple.com/search?entity=macSoftware&limit=10&country=us&term=" + urlEncode(term), body, 2u << 20))
        return fail(L"search failed");
    const Json j = Json::parse(body);
    const Json* best = nullptr;
    for (const Json& r : j["results"].items())
        if (fits(app, r)) {
            best = &r;
            break;
        }
    if (!best) return fail(L"not in the App Store");
    // Картинка 1024 PNG (с прозрачными полями) вместо 512 из ответа
    std::wstring art = widen((*best)["artworkUrl512"].str(""));
    const size_t slash = art.find_last_of(L'/');
    if (slash == std::wstring::npos) return fail(L"no artwork");
    art = art.substr(0, slash + 1) + L"1024x1024bb.png";
    std::string png;
    if (!httpGet(art, png, 8u << 20)) return fail(L"artwork download failed");
    std::wstring track = widen((*best)["trackName"].str(""));
    for (const wchar_t* sep : {L":", L" - ", L" – ", L" — "})
        if (const size_t p = track.find(sep); p != std::wstring::npos && p > 0) track.resize(p);
    const std::wstring folder = safeName(track) + L" (App Store).app";
    const std::wstring dir = dest + L"\\Default\\apps\\" + folder;
    if (!saveSizes(png, dir)) return fail(L"artwork is not a Mac icon");
    Json e = Json::object();
    e.set("windows", Json(narrow(app.name)));
    e.set("exe", Json(narrow(app.exe)));
    e.set("folder", Json(narrow(folder)));
    e.set("name", Json(narrow(track)));
    e.set("id", Json((*best)["bundleId"].str("")));
    e.set("publisher", Json((*best)["artistName"].str("")));
    e.set("source", Json("appstore"));
    macicons::mergeIndex(dest, {e});
    if (why) why->clear();
    return dir;
}

void start(HWND notify, UINT msg) {
    std::lock_guard<std::mutex> l(g_mutex);
    if (g_running) return;
    if (g_thread.joinable()) g_thread.join();
    if (!g_stop) g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ResetEvent(g_stop);
    g_running = true;
    g_thread = std::thread(run, notify, msg);
}

void stop() {
    std::lock_guard<std::mutex> l(g_mutex);
    if (g_stop) SetEvent(g_stop);
    {
        std::lock_guard<std::mutex> r(g_reqMutex);
        if (g_req) WinHttpCloseHandle(g_req);
        g_req = nullptr;
    }
    if (g_thread.joinable()) g_thread.join();
}

} // namespace tahoe::appstore
