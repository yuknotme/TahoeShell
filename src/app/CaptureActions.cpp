// «Снимок экрана» в острове (docs/architecture.md → «Снимок экрана в острове»): сочетания — из хука клавиатуры, замёрзший
// экран — ui/CaptureOverlay, панель режимов и отсчёт — в острове, файл, буфер обмена и баннер с результатом — здесь
#include "app/App.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/InputHooks.h"
#include "platform/ScreenFreeze.h"
#include "ui/MenuActions.h"
#include "HookProtocol.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <thread>
#include <wincodec.h>

namespace tahoe {

namespace {

constexpr UINT_PTR kTimerCaptureShot = 50;  // таймер панели снимка истёк — снимаем
constexpr UINT_PTR kTimerCaptureStart = 51; // Пункт управления или Spotlight ушли с экрана — замораживаем его

// Записанный снимок — потоку интерфейса (WM_APP_CAPTURE_SAVED)
struct CaptureSaved {
    std::wstring path;         // файл (режим «только в буфер» — временный: для баннера и перетаскивания)
    std::wstring where;        // подпись баннера
    std::vector<uint8_t> png;  // буфер обмена: «PNG» — с прозрачными углами окна…
    std::vector<uint8_t> bgra; // …и CF_DIB — для программ, которые PNG не берут
    UINT w = 0, h = 0;
    bool ok = false;
};

std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p))) out = p;
    CoTaskMemFree(p);
    return out;
}

// Куда сохранять (theme.island.captureSaveTo) и подпись баннера: «Сохранён в „Снимки экрана“» — имя папки, как его
// показывает Проводник; только в буфер — временная папка оболочки
std::wstring captureFolder(const std::string& saveTo, std::wstring& where) {
    std::wstring dir;
    if (saveTo == "desktop") dir = knownFolder(FOLDERID_Desktop);
    else if (saveTo == "documents") dir = knownFolder(FOLDERID_Documents);
    else if (saveTo != "clipboard") dir = knownFolder(FOLDERID_Screenshots);
    if (dir.empty() || saveTo == "clipboard") {
        wchar_t temp[MAX_PATH];
        GetTempPathW(MAX_PATH, temp);
        dir = std::wstring(temp) + L"TahoeShell";
        CreateDirectoryW(dir.c_str(), nullptr);
        where = lang::tr(L"Скопирован в буфер обмена");
        return dir;
    }
    SHFILEINFOW sfi{};
    const std::wstring name = SHGetFileInfoW(dir.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) ? sfi.szDisplayName : dir;
    where = lang::trf(L"Сохранён в «{0}»", {name});
    return dir;
}

bool encodePng(const std::vector<uint8_t>& bgra, UINT w, UINT h, std::vector<uint8_t>& out) {
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(nullptr, 0));
    if (!stream || FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(w, h)))
        return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA; // обычная (не премультиплицированная) альфа — как у вырезки
    if (FAILED(frame->SetPixelFormat(&fmt)) || fmt != GUID_WICPixelFormat32bppBGRA ||
        FAILED(frame->WritePixels(h, w * 4, (UINT)bgra.size(), const_cast<BYTE*>(bgra.data()))) || FAILED(frame->Commit()) || FAILED(enc->Commit()))
        return false;
    STATSTG st{};
    if (FAILED(stream->Stat(&st, STATFLAG_NONAME)) || st.cbSize.QuadPart == 0 || st.cbSize.QuadPart > (1ull << 31)) return false;
    out.resize((size_t)st.cbSize.QuadPart);
    LARGE_INTEGER zero{};
    ULONG read = 0;
    return SUCCEEDED(stream->Seek(zero, STREAM_SEEK_SET, nullptr)) && SUCCEEDED(stream->Read(out.data(), (ULONG)out.size(), &read)) && read == out.size();
}

} // namespace

bool App::captureEnabled() const {
    const auto& t = cfg_.theme().island;
    return t.enabled && t.captureKeys;
}

int App::captureMode() const {
    const std::string& m = cfg_.theme().island.captureMode;
    return m == "window" ? 1 : m == "screen" ? 2 : 0;
}

void App::beginCapture(int how, UINT delayMs) {
    if (!cfg_.theme().island.enabled || captureState_ != CaptureState::Idle) return; // уже снимаем — то же сочетание ничего не делает
    captureHow_ = how;
    captureState_ = CaptureState::Freezing;
    TLOG("screenshot: begin (%d)", how);
    if (delayMs) SetTimer(wnd_, kTimerCaptureStart, delayMs, nullptr);
    else captureFreeze(1);
}

void App::captureFreeze(WPARAM tag) {
    // Острова на снимке нет (как выреза MacBook): его окна исключены из захвата, пока снимаем; строка меню и Dock — есть
    island_.setCaptureExcluded(true);
    std::vector<std::pair<HMONITOR, RECT>> mons;
    for (const MonitorInfo& m : monitors_) mons.push_back({m.handle, m.rect});
    freezeScreens(std::move(mons), cfg_.theme().island.captureCursor, wnd_, WM_APP_CAPTURE, tag);
}

void App::captureFrozen(WPARAM tag, std::vector<FrozenScreen>& frames) {
    island_.setCaptureExcluded(false);
    if (captureState_ != CaptureState::Freezing && captureState_ != CaptureState::Shooting) return; // отменили, пока снимали
    if (frames.empty()) {
        TLOG("screenshot: nothing captured");
        cancelCapture();
        return;
    }
    std::vector<const FrozenScreen*> all;
    for (const FrozenScreen& f : frames) all.push_back(&f);
    if (tag == 2 || captureHow_ == 2) {
        // После таймера — выбранное; «весь экран сразу» — монитор под курсором
        if (tag != 2) {
            POINT c{};
            GetCursorPos(&c);
            const FrozenScreen* under = all.front();
            for (const FrozenScreen* f : all)
                if (PtInRect(&f->rect, c)) under = f;
            capturePick_ = CaptureOverlay::Pick{under->rect};
        }
        std::vector<uint8_t> px;
        UINT w = 0, h = 0;
        if (cropFrozen(all, capturePick_.rect, capturePick_.corner, px, w, h)) finishCapture(std::move(px), w, h);
        else cancelCapture();
        return;
    }
    // Win+Shift+4 — область «отпустил — снимок» (⌘⇧4); панель — область с ручками и «Снять» (⌘⇧5)
    const int mode = captureHow_ == 1 ? 0 : captureMode();
    captureState_ = CaptureState::Choosing;
    captureOverlay_.open(std::move(frames), (CaptureOverlay::Mode)mode, captureHow_ == 1);
    if (!captureOverlay_.isOpen()) {
        cancelCapture();
        return;
    }
    island_.captureBar(mode, (int)cfg_.theme().island.captureTimer);
    island_.captureReady(captureOverlay_.canShoot());
    setCaptureSession(true);
}

void App::capturePicked(const CaptureOverlay::Pick& pick) {
    capturePick_ = pick;
    const int timer = (int)cfg_.theme().island.captureTimer;
    if (timer > 0) {
        // Таймер: замёрзший экран уходит — снимок через timer секунд, как он будет тогда (меню успеют открыть)
        captureOverlay_.close();
        captureState_ = CaptureState::Counting;
        island_.captureCountdown(timer);
        SetTimer(wnd_, kTimerCaptureShot, (UINT)timer * 1000, nullptr);
        return;
    }
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (captureOverlay_.crop(pick.rect, pick.corner, px, w, h)) finishCapture(std::move(px), w, h);
    else cancelCapture();
}

void App::cancelCapture() {
    KillTimer(wnd_, kTimerCaptureShot);
    KillTimer(wnd_, kTimerCaptureStart);
    captureOverlay_.close();
    island_.captureEnd();
    setCaptureSession(false);
    if (captureState_ != CaptureState::Idle) TLOG("screenshot: cancelled");
    captureState_ = CaptureState::Idle;
}

void App::finishCapture(std::vector<uint8_t> bgra, UINT w, UINT h) {
    KillTimer(wnd_, kTimerCaptureShot);
    captureOverlay_.close();
    island_.captureEnd();
    setCaptureSession(false);
    captureState_ = CaptureState::Idle;
    // Имя — как у Mac: «Снимок экрана 2026-11-02 в 13.05.23.png»; такой уже есть — « (2)»
    std::wstring where;
    std::wstring dir = captureFolder(cfg_.theme().island.captureSaveTo, where);
    if (!opts_.selfTestDir.empty()) {
        dir = opts_.selfTestDir; // самопроверка: снимки — в её папку, буфер обмена пользователя не трогаем
        while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[160];
    swprintf_s(name, lang::tr(L"Снимок экрана %04d-%02d-%02d в %02d.%02d.%02d.png").c_str(), st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
               st.wSecond);
    std::wstring base = name;
    if (base.size() > 4 && _wcsicmp(base.c_str() + base.size() - 4, L".png") == 0) base.resize(base.size() - 4);
    std::wstring path = dir + L"\\" + base + L".png";
    for (int i = 2; GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES && i < 100; ++i)
        path = dir + L"\\" + base + L" (" + std::to_wstring(i) + L").png";
    const bool clipboard = systemTouchAllowed();
    HWND notify = wnd_;
    TLOG("screenshot: %ux%u -> file%s", w, h, clipboard ? " and clipboard" : "");
    // PNG во весь экран кодируется десятки мс — в своём потоке
    std::thread([bgra = std::move(bgra), w, h, path, where, clipboard, notify]() mutable {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto* r = new CaptureSaved;
        r->path = path;
        r->where = where;
        r->w = w;
        r->h = h;
        std::vector<uint8_t> png;
        if (encodePng(bgra, w, h, png)) {
            HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            DWORD written = 0;
            if (f != INVALID_HANDLE_VALUE) {
                r->ok = WriteFile(f, png.data(), (DWORD)png.size(), &written, nullptr) && written == png.size();
                CloseHandle(f);
            }
            if (clipboard) {
                r->png = std::move(png);
                r->bgra = std::move(bgra);
            }
        }
        CoUninitialize();
        if (!PostMessageW(notify, WM_APP_CAPTURE_SAVED, 0, (LPARAM)r)) delete r;
    }).detach();
}

void App::captureSaved(LPARAM lp) {
    std::unique_ptr<CaptureSaved> r(reinterpret_cast<CaptureSaved*>(lp));
    if (!r || !r->ok) {
        TLOG("screenshot: file not written");
        return;
    }
    if (!r->png.empty() && OpenClipboard(wnd_)) {
        EmptyClipboard();
        // CF_DIB: 32 бита, строки снизу вверх — так его понимают все
        const size_t stride = (size_t)r->w * 4;
        if (HGLOBAL dib = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + stride * r->h)) {
            if (auto* p = (uint8_t*)GlobalLock(dib)) {
                BITMAPINFOHEADER bi{sizeof(BITMAPINFOHEADER), (LONG)r->w, (LONG)r->h, 1, 32, BI_RGB, (DWORD)(stride * r->h)};
                memcpy(p, &bi, sizeof(bi));
                for (UINT y = 0; y < r->h; ++y) memcpy(p + sizeof(bi) + stride * (r->h - 1 - y), r->bgra.data() + stride * y, stride);
                GlobalUnlock(dib);
                if (!SetClipboardData(CF_DIB, dib)) GlobalFree(dib);
            }
        }
        if (HGLOBAL png = GlobalAlloc(GMEM_MOVEABLE, r->png.size())) {
            if (void* p = GlobalLock(png)) {
                memcpy(p, r->png.data(), r->png.size());
                GlobalUnlock(png);
                if (!SetClipboardData(RegisterClipboardFormatW(L"PNG"), png)) GlobalFree(png);
            }
        }
        CloseClipboard();
    }
    captureSavedForTest_ = r->path;
    island_.screenshotSaved(r->path, true, r->where);
}

bool App::captureTimer(UINT_PTR id) {
    if (id == kTimerCaptureStart) {
        KillTimer(wnd_, id);
        if (captureState_ == CaptureState::Freezing) captureFreeze(1);
        return true;
    }
    if (id != kTimerCaptureShot) return false;
    KillTimer(wnd_, id);
    if (captureState_ != CaptureState::Counting) return true;
    // Выбранное окно могли сдвинуть, пока шёл отсчёт, — где оно сейчас
    RECT r{};
    if (capturePick_.window && IsWindow(capturePick_.window) &&
        SUCCEEDED(DwmGetWindowAttribute(capturePick_.window, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) && r.right > r.left)
        capturePick_.rect = r;
    captureState_ = CaptureState::Shooting;
    captureFreeze(2);
    return true;
}

void App::captureKey(WPARAM what, LPARAM vk) {
    InputHooks::get().acknowledge();
    if (what <= 2) {
        beginCapture((int)what);
        return;
    }
    if (vk == VK_ESCAPE) cancelCapture();
    else if (captureState_ == CaptureState::Choosing) captureOverlay_.key((UINT)vk);
}

void App::setCaptureSession(bool on) {
    captureSessionOn_ = on;
    InputHooks::get().setCaptureSession(on);
    syncCaptureGate();
}

void App::syncCaptureGate() {
    // Помощник администратора берёт сочетания, только пока впереди окно администратора (там хук оболочки слеп)
    UINT_PTR flags = 0;
    if (captureEnabled() && systemTouchAllowed()) flags |= tahoehook::kCaptureKeysOn;
    if (captureSessionOn_) flags |= tahoehook::kCaptureSessionOn;
    gate_.setCaptureFlags(flags);
}

void App::setCaptureOption(const char* key, Json value) {
    // В памяти — сразу (панель и замёрзший экран меняются без перечитывания настроек); в user.json — на следующий раз
    auto& is = cfg_.islandForTest();
    const std::string k = key;
    if (k == "captureMode") is.captureMode = value.str("area");
    else if (k == "captureTimer") is.captureTimer = (float)value.num(0);
    else if (k == "captureSaveTo") is.captureSaveTo = value.str("screenshots");
    else if (k == "captureCursor") is.captureCursor = value.boolean(false);
    if (systemTouchAllowed()) cfg_.setUser("theme.island." + k, std::move(value));
}

void App::captureOptions(POINT at) {
    const auto& t = cfg_.theme().island;
    auto item = [](const wchar_t* title, const char* icon, bool checked, std::function<void()> fn) {
        MenuItem m;
        m.title = lang::tr(title);
        m.raw = true;
        m.icon = icon ? icon : "";
        m.checked = checked;
        m.action = std::move(fn);
        return m;
    };
    std::vector<MenuItem> items;
    // [≈ Mac ⌘⇧5 → «Параметры»]: куда сохранить, указатель на снимке; запись экрана — у «Ножниц» Windows
    items.push_back(MenuItem::section(lang::tr(L"Сохранять в")));
    static const std::pair<const char*, const wchar_t*> places[] = {
        {"screenshots", L"Снимки экрана"}, {"desktop", L"Рабочий стол"}, {"documents", L"Документы"}, {"clipboard", L"Только в буфер обмена"}};
    for (const auto& [key, title] : places) {
        const std::string k = key;
        items.push_back(item(title, nullptr, t.captureSaveTo == k, [this, k] { setCaptureOption("captureSaveTo", Json(k)); }));
    }
    items.push_back(MenuItem::sep());
    items.push_back(MenuItem::section(lang::tr(L"Параметры")));
    items.push_back(item(L"Показывать указатель мыши", nullptr, t.captureCursor, [this] {
        setCaptureOption("captureCursor", Json(!cfg_.theme().island.captureCursor));
    }));
    items.push_back(MenuItem::sep());
    items.push_back(item(L"Записать экран…", "record.circle", false, [this] {
        cancelCapture();
        sendKeys(parseKeys(L"Win+Shift+R")); // запись — «Ножницы» Windows (подложенное нажатие хук не берёт)
    }));
    const HMONITOR h = MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST);
    for (const MonitorInfo& m : monitors_)
        if (m.handle == h) menus_.openAt(std::move(items), at, m, backdropFor(h), MenuPlace::Below);
}

} // namespace tahoe
