// «Снимок экрана» в острове (docs/architecture.md → «Снимок экрана в острове»): сочетания — из хука клавиатуры, замёрзший
// экран — ui/CaptureOverlay, панель режимов и отсчёт — в острове, файл, буфер обмена и баннер с результатом — здесь.
// Перенесённое из Kadr: запись экрана (platform/ScreenRecorder), «Разметка» (ui/MarkupWindow), закреплённые снимки
// (ui/PinnedShot), текст со снимка (platform/TextRecognizer), перевод (platform/Translator), «Скрыть личное» (platform/PrivacyScan)
#include "app/App.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/InputHooks.h"
#include "platform/PrivacyScan.h"
#include "platform/ScreenFreeze.h"
#include "platform/TextRecognizer.h"
#include "platform/Translator.h"
#include "ui/MenuActions.h"
#include "HookProtocol.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <thread>
#include <wincodec.h>

namespace tahoe {

namespace {

constexpr UINT_PTR kTimerCaptureShot = 50;  // таймер панели снимка истёк — снимаем (или начинаем запись)
constexpr UINT_PTR kTimerCaptureStart = 51; // Пункт управления или Spotlight ушли с экрана — замораживаем его

// Записанный снимок — потоку интерфейса (WM_APP_CAPTURE_SAVED)
struct CaptureSaved {
    std::wstring path;         // файл (режим «только в буфер» — временный: для баннера и перетаскивания)
    std::wstring where;        // подпись баннера
    std::vector<uint8_t> png;  // буфер обмена: «PNG» — с прозрачными углами окна…
    std::vector<uint8_t> bgra; // …и CF_DIB — для программ, которые PNG не берут
    UINT w = 0, h = 0;
    bool ok = false;
    bool banner = true;        // баннер острова (новый снимок); картинка из «Разметки» — только файл и буфер обмена
    bool markup = false;       // «Сразу открывать „Разметку“» — окно вместо баннера
};

const char* kModeNames[5] = {"area", "window", "screen", "recordScreen", "recordArea"};

std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p))) out = p;
    CoTaskMemFree(p);
    return out;
}

// Куда сохранять (theme.island.captureSaveTo) и подпись баннера: «Сохранён в „Снимки экрана“» — имя папки, как его
// показывает Проводник; только в буфер — временная папка оболочки. Запись экрана — туда же, как у Mac
std::wstring captureFolder(const std::string& saveTo, std::wstring& where, bool video = false) {
    std::wstring dir;
    if (saveTo == "desktop") dir = knownFolder(FOLDERID_Desktop);
    else if (saveTo == "documents") dir = knownFolder(FOLDERID_Documents);
    else if (saveTo != "clipboard") dir = knownFolder(FOLDERID_Screenshots);
    if (dir.empty() || saveTo == "clipboard") {
        wchar_t temp[MAX_PATH];
        GetTempPathW(MAX_PATH, temp);
        dir = std::wstring(temp) + L"TahoeShell";
        CreateDirectoryW(dir.c_str(), nullptr);
        where = lang::tr(video ? L"Скопирована в буфер обмена" : L"Скопирован в буфер обмена");
        return dir;
    }
    SHFILEINFOW sfi{};
    const std::wstring name = SHGetFileInfoW(dir.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) ? sfi.szDisplayName : dir;
    where = lang::trf(video ? L"Сохранена в «{0}»" : L"Сохранён в «{0}»", {name});
    return dir;
}

// Свободное имя в папке по шаблону с датой («Снимок экрана 2026-11-02 в 13.05.23» + расширение); занято — « (2)»
std::wstring freeName(const std::wstring& dir, const wchar_t* pattern, const wchar_t* ext) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[160];
    swprintf_s(name, lang::tr(pattern).c_str(), st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring base = name;
    const size_t el = wcslen(ext);
    if (base.size() > el && _wcsicmp(base.c_str() + base.size() - el, ext) == 0) base.resize(base.size() - el);
    std::wstring path = dir + L"\\" + base + ext;
    for (int i = 2; GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES && i < 100; ++i) path = dir + L"\\" + base + L" (" + std::to_wstring(i) + L")" + ext;
    return path;
}

bool encodeImage(const std::vector<uint8_t>& bgra, UINT w, UINT h, std::vector<uint8_t>& out, const GUID& container = GUID_ContainerFormatPng) {
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(nullptr, 0));
    if (!stream || FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateEncoder(container, nullptr, &enc)) || FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(w, h)))
        return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA; // обычная (не премультиплицированная) альфа — как у вырезки
    if (FAILED(frame->SetPixelFormat(&fmt))) return false;
    if (fmt == GUID_WICPixelFormat32bppBGRA) {
        if (FAILED(frame->WritePixels(h, w * 4, (UINT)bgra.size(), const_cast<BYTE*>(bgra.data())))) return false;
    } else {
        // JPEG прозрачности не знает — через преобразование в формат кодировщика
        ComPtr<IWICBitmap> src;
        ComPtr<IWICFormatConverter> conv;
        if (FAILED(wic->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGRA, w * 4, (UINT)bgra.size(), const_cast<BYTE*>(bgra.data()), &src)) ||
            FAILED(wic->CreateFormatConverter(&conv)) ||
            FAILED(conv->Initialize(src.Get(), fmt, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) || FAILED(frame->WriteSource(conv.Get(), nullptr)))
            return false;
    }
    if (FAILED(frame->Commit()) || FAILED(enc->Commit())) return false;
    STATSTG st{};
    if (FAILED(stream->Stat(&st, STATFLAG_NONAME)) || st.cbSize.QuadPart == 0 || st.cbSize.QuadPart > (1ull << 31)) return false;
    out.resize((size_t)st.cbSize.QuadPart);
    LARGE_INTEGER zero{};
    ULONG read = 0;
    return SUCCEEDED(stream->Seek(zero, STREAM_SEEK_SET, nullptr)) && SUCCEEDED(stream->Read(out.data(), (ULONG)out.size(), &read)) && read == out.size();
}

bool writeFile(const std::wstring& path, const std::vector<uint8_t>& data, bool overwrite) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, overwrite ? CREATE_ALWAYS : CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(f, data.data(), (DWORD)data.size(), &written, nullptr) && written == data.size();
    CloseHandle(f);
    return ok;
}

PrivacyLevel privacyLevel(const std::string& s) {
    return s == "basic" ? PrivacyLevel::Basic : s == "strict" ? PrivacyLevel::Strict : s == "all" ? PrivacyLevel::All : PrivacyLevel::Off;
}

// Размыть прямоугольники в картинке (три прохода «скользящего среднего» — почти гаусс; радиус — по высоте строки, сильно:
// прочитать нельзя)
void blurRects(std::vector<uint8_t>& bgra, UINT w, UINT h, const std::vector<RectF>& rects) {
    for (const RectF& rf : rects) {
        const int x0 = std::clamp((int)std::floor(rf.x), 0, (int)w), y0 = std::clamp((int)std::floor(rf.y), 0, (int)h);
        const int x1 = std::clamp((int)std::ceil(rf.right()), 0, (int)w), y1 = std::clamp((int)std::ceil(rf.bottom()), 0, (int)h);
        if (x1 - x0 < 2 || y1 - y0 < 2) continue;
        const int r = std::max(4, (int)(rf.h * 0.35f));
        std::vector<int> line;
        auto pass = [&](bool horizontal) {
            const int outer = horizontal ? y1 - y0 : x1 - x0, inner = horizontal ? x1 - x0 : y1 - y0;
            line.resize((size_t)inner * 4);
            for (int o = 0; o < outer; ++o) {
                auto at = [&](int i) -> uint8_t* {
                    const int x = horizontal ? x0 + i : x0 + o, y = horizontal ? y0 + o : y0 + i;
                    return bgra.data() + ((size_t)y * w + x) * 4;
                };
                for (int i = 0; i < inner; ++i)
                    for (int c = 0; c < 4; ++c) line[(size_t)i * 4 + c] = at(i)[c];
                for (int i = 0; i < inner; ++i) {
                    int sum[4]{}, n = 0;
                    for (int k = std::max(0, i - r); k <= std::min(inner - 1, i + r); ++k, ++n)
                        for (int c = 0; c < 4; ++c) sum[c] += line[(size_t)k * 4 + c];
                    for (int c = 0; c < 3; ++c) at(i)[c] = (uint8_t)(sum[c] / n);
                }
            }
        };
        for (int k = 0; k < 3; ++k) {
            pass(true);
            pass(false);
        }
    }
}

const MonitorInfo* monitorAtPoint(const std::vector<MonitorInfo>& monitors, POINT p) {
    const HMONITOR h = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    for (const MonitorInfo& m : monitors)
        if (m.handle == h) return &m;
    return monitors.empty() ? nullptr : &monitors.front();
}

} // namespace

bool App::captureEnabled() const {
    const auto& t = cfg_.theme().island;
    return t.enabled && t.captureKeys;
}

int App::captureMode() const {
    const std::string& m = cfg_.theme().island.captureMode;
    for (int i = 0; i < 5; ++i)
        if (m == kModeNames[i]) return i;
    return 0;
}

void App::beginCapture(int how, UINT delayMs) {
    if (!cfg_.theme().island.enabled) return;
    // Идёт запись — то же сочетание её останавливает (Kadr: стоп — Print Screen; Mac — кнопка в строке меню)
    if (captureState_ == CaptureState::Recording) {
        stopRecording();
        return;
    }
    if (captureState_ != CaptureState::Idle) return; // уже снимаем — то же сочетание ничего не делает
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
    auto underCursor = [&] {
        POINT c{};
        GetCursorPos(&c);
        const FrozenScreen* under = all.front();
        for (const FrozenScreen* f : all)
            if (PtInRect(&f->rect, c)) under = f;
        return CaptureOverlay::Pick{under->rect};
    };
    // Сразу, без выбора: весь экран, активное окно (Ctrl+Print Screen), прошлая область (Ctrl+Shift+Print Screen)
    bool instant = tag == 2 || captureHow_ == 2;
    if (tag != 2 && captureHow_ == 4) {
        // [≈ Kadr] активное окно — как его выбрали бы в режиме «окно»: рамка без тени, углы Windows 11 прозрачные
        capturePick_ = underCursor();
        if (HWND w = GetForegroundWindow()) {
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            wchar_t cls[64]{};
            GetClassNameW(w, cls, (int)std::size(cls));
            RECT r{};
            if (pid != GetCurrentProcessId() && wcscmp(cls, L"Progman") != 0 && wcscmp(cls, L"WorkerW") != 0 && wcscmp(cls, L"Shell_TrayWnd") != 0 &&
                SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) && r.right - r.left >= 8 && r.bottom - r.top >= 8) {
                const LONG_PTR st = GetWindowLongPtrW(w, GWL_STYLE);
                const bool round = !IsZoomed(w) && (st & (WS_CAPTION | WS_THICKFRAME)) != 0;
                const UINT dpi = GetDpiForWindow(w);
                capturePick_ = CaptureOverlay::Pick{r, w, round ? cfg_.theme().island.captureCorner * (float)(dpi ? dpi : 96) / 96.0f : 0.0f};
            }
        }
        instant = true;
    } else if (tag != 2 && captureHow_ == 5) {
        const RECT last = captureOverlay_.lastArea();
        if (last.right - last.left >= 4 && last.bottom - last.top >= 4) {
            capturePick_ = CaptureOverlay::Pick{last};
            instant = true;
        }
    } else if (tag != 2 && captureHow_ == 2) {
        capturePick_ = underCursor();
    }
    if (instant) {
        std::vector<uint8_t> px;
        UINT w = 0, h = 0;
        if (cropFrozen(all, capturePick_.rect, capturePick_.corner, px, w, h)) finishCapture(std::move(px), w, h);
        else cancelCapture();
        return;
    }
    // Win+Shift+4 и «прошлая область» без прошлой — область «отпустил — снимок» (⌘⇧4); панель — режим из настроек (⌘⇧5)
    const int mode = captureHow_ == 1 || captureHow_ == 5 ? 0 : captureMode();
    const CaptureOverlay::Mode om = mode == 3 ? CaptureOverlay::Mode::Screen : mode == 4 ? CaptureOverlay::Mode::Area : (CaptureOverlay::Mode)mode;
    captureState_ = CaptureState::Choosing;
    captureOverlay_.spaceToggles = mode < 3; // запись: Пробел не переключает на окно
    captureOverlay_.open(std::move(frames), om, captureHow_ == 1);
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
    const bool record = captureHow_ != 1 && captureHow_ != 5 && captureMode() >= 3;
    if (timer > 0) {
        // Таймер: замёрзший экран уходит — снимок (или запись) через timer секунд, как он будет тогда (меню успеют открыть)
        captureOverlay_.close();
        captureState_ = CaptureState::Counting;
        recordPending_ = record;
        island_.captureCountdown(timer);
        SetTimer(wnd_, kTimerCaptureShot, (UINT)timer * 1000, nullptr);
        return;
    }
    if (record) {
        startRecording(pick);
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
    recordPending_ = false;
    if (captureState_ == CaptureState::Recording) return; // запись останавливает только «стоп» (stopRecording)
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
    const std::wstring path = freeName(dir, L"Снимок экрана %04d-%02d-%02d в %02d.%02d.%02d.png", L".png");
    const bool clipboard = systemTouchAllowed();
    const bool markup = cfg_.theme().island.captureMarkup;
    // [≈ Kadr «Скрывать данные при копировании»] почты, телефоны, карты… размываются до файла и буфера обмена
    const PrivacyLevel privacy = privacyLevel(cfg_.theme().island.capturePrivacy);
    const float ocrScale = cfg_.theme().island.ocrScale;
    HWND notify = wnd_;
    TLOG("screenshot: %ux%u -> file%s%s", w, h, clipboard ? " and clipboard" : "", privacy != PrivacyLevel::Off ? ", private data hidden" : "");
    // PNG во весь экран кодируется десятки мс — в своём потоке
    std::thread([bgra = std::move(bgra), w, h, path, where, clipboard, notify, markup, privacy, ocrScale]() mutable {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto* r = new CaptureSaved;
        r->path = path;
        r->where = where;
        r->w = w;
        r->h = h;
        r->markup = markup;
        if (privacy != PrivacyLevel::Off) {
            const TextScan scan = recognizeTextNow(bgra.data(), w, h, ocrScale);
            const auto rects = privacyRects(scan, privacy);
            blurRects(bgra, w, h, rects);
            TLOG("screenshot: %zu private places hidden", rects.size());
        }
        std::vector<uint8_t> png;
        if (encodeImage(bgra, w, h, png)) {
            r->ok = writeFile(path, png, false);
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
    if (!r->banner) return; // из «Разметки»: файл и буфер — без нового баннера
    captureSavedForTest_ = r->path;
    // Kadr: после снимка — сразу редактор; у нас — «Разметка» вместо миниатюры (параметр в «⋯»)
    if (r->markup && openMarkup(r->path)) return;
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
    if (recordPending_) {
        recordPending_ = false;
        startRecording(capturePick_);
        return true;
    }
    captureState_ = CaptureState::Shooting;
    captureFreeze(2);
    return true;
}

void App::captureKey(WPARAM what, LPARAM vk) {
    InputHooks::get().acknowledge();
    if (what <= 2 || what == 4 || what == 5) {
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
    else if (k == "captureLoupe") is.captureLoupe = value.boolean(false);
    else if (k == "captureMarkup") is.captureMarkup = value.boolean(false);
    else if (k == "capturePrivacy") is.capturePrivacy = value.str("off");
    else if (k == "recordFormat") is.recordFormat = value.str("mp4");
    else if (k == "recordAudio") is.recordAudio = value.boolean(true);
    else if (k == "recordMic") is.recordMic = value.boolean(false);
    if (systemTouchAllowed()) cfg_.setUser("theme.island." + k, std::move(value));
    if (k == "captureLoupe") captureOverlay_.raise(); // лупа появится сразу (перерисовка по мыши)
}

std::vector<std::wstring> App::recentShots(size_t max) const {
    // Последние снимки в папке сохранения (у Mac — на рабочем столе): картинки, новые первыми
    std::wstring where;
    const std::wstring dir = captureFolder(cfg_.theme().island.captureSaveTo, where);
    std::vector<std::pair<ULONGLONG, std::wstring>> found;
    for (const wchar_t* mask : {L"\\*.png", L"\\*.jpg"}) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + mask).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            found.push_back({(ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime, dir + L"\\" + fd.cFileName});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::wstring> out;
    for (size_t i = 0; i < found.size() && out.size() < max; ++i) out.push_back(found[i].second);
    return out;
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
    // [≈ Mac ⌘⇧5 → «Параметры»]: куда сохранить, указатель на снимке; из Kadr — лупа, разметка сразу, скрывать личное,
    // запись (формат, звук, микрофон) и недавние снимки
    items.push_back(MenuItem::section(L"Сохранять в"));
    static const std::pair<const char*, const wchar_t*> places[] = {
        {"screenshots", L"Снимки экрана"}, {"desktop", L"Рабочий стол"}, {"documents", L"Документы"}, {"clipboard", L"Только в буфер обмена"}};
    for (const auto& [key, title] : places) {
        const std::string k = key;
        items.push_back(item(title, nullptr, t.captureSaveTo == k, [this, k] { setCaptureOption("captureSaveTo", Json(k)); }));
    }
    items.push_back(MenuItem::sep());
    items.push_back(MenuItem::section(L"Параметры"));
    items.push_back(item(L"Показывать указатель мыши", nullptr, t.captureCursor, [this] {
        setCaptureOption("captureCursor", Json(!cfg_.theme().island.captureCursor));
    }));
    items.push_back(item(L"Лупа у курсора", nullptr, t.captureLoupe, [this] { setCaptureOption("captureLoupe", Json(!cfg_.theme().island.captureLoupe)); }));
    items.push_back(item(L"Сразу открывать «Разметку»", nullptr, t.captureMarkup, [this] {
        setCaptureOption("captureMarkup", Json(!cfg_.theme().island.captureMarkup));
    }));
    {
        MenuItem hide = item(L"Скрывать личное", nullptr, t.capturePrivacy != "off", nullptr);
        static const std::pair<const char*, const wchar_t*> levels[] = {
            {"off", L"Нет"}, {"basic", L"Почты, телефоны и карты"}, {"strict", L"Ещё имена, адреса, коды и пароли"}, {"all", L"Весь текст"}};
        for (const auto& [key, title] : levels) {
            const std::string k = key;
            hide.children.push_back(item(title, nullptr, t.capturePrivacy == k, [this, k] { setCaptureOption("capturePrivacy", Json(k)); }));
        }
        items.push_back(hide);
    }
    items.push_back(MenuItem::sep());
    items.push_back(MenuItem::section(L"Запись экрана"));
    items.push_back(item(L"MP4 со звуком", nullptr, t.recordFormat != "gif", [this] { setCaptureOption("recordFormat", Json(std::string("mp4"))); }));
    items.push_back(item(L"GIF без звука", nullptr, t.recordFormat == "gif", [this] { setCaptureOption("recordFormat", Json(std::string("gif"))); }));
    MenuItem audio = item(L"Звук компьютера", nullptr, t.recordAudio, [this] { setCaptureOption("recordAudio", Json(!cfg_.theme().island.recordAudio)); });
    audio.enabled = t.recordFormat != "gif";
    items.push_back(audio);
    MenuItem mic = item(L"Микрофон", nullptr, t.recordMic, [this] { setCaptureOption("recordMic", Json(!cfg_.theme().island.recordMic)); });
    mic.enabled = t.recordFormat != "gif";
    items.push_back(mic);
    // Недавние снимки — открыть в «Разметке» [≈ Kadr «Недавние»]
    const auto recent = recentShots(8);
    if (!recent.empty()) {
        items.push_back(MenuItem::sep());
        MenuItem rec = item(L"Недавние снимки", "clock.arrow.circlepath", false, nullptr);
        for (const std::wstring& path : recent) {
            MenuItem m;
            m.title = PathFindFileNameW(path.c_str());
            m.raw = true;
            m.icon = "photo";
            m.action = [this, path] {
                cancelCapture();
                openMarkup(path);
            };
            rec.children.push_back(m);
        }
        items.push_back(rec);
    }
    if (const MonitorInfo* m = monitorAtPoint(monitors_, at)) menus_.openAt(std::move(items), at, *m, backdropFor(m->handle), MenuPlace::Below);
}

// ───────────────────────────── запись экрана ─────────────────────────────

void App::startRecording(const CaptureOverlay::Pick& pick) {
    captureOverlay_.close();
    setCaptureSession(false);
    island_.captureEnd();
    const auto& t = cfg_.theme().island;
    const MonitorInfo* mon = monitorAtPoint(monitors_, POINT{(pick.rect.left + pick.rect.right) / 2, (pick.rect.top + pick.rect.bottom) / 2});
    RECT r{};
    if (!mon || !IntersectRect(&r, &pick.rect, &mon->rect)) {
        captureState_ = CaptureState::Idle;
        return;
    }
    const bool gif = t.recordFormat == "gif";
    std::wstring dir = captureFolder(t.captureSaveTo, recordWhere_, true);
    if (!opts_.selfTestDir.empty()) {
        dir = opts_.selfTestDir;
        while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
    }
    RecordRequest req;
    req.monitor = mon->handle;
    req.monitorRect = mon->rect;
    req.rect = r;
    req.gif = gif;
    req.path = freeName(dir, gif ? L"Запись экрана %04d-%02d-%02d в %02d.%02d.%02d.gif" : L"Запись экрана %04d-%02d-%02d в %02d.%02d.%02d.mp4", gif ? L".gif" : L".mp4");
    req.cursor = true; // [A] у Mac указатель в записи виден
    req.systemAudio = t.recordAudio && opts_.selfTestDir.empty(); // самопроверка — без звука пользователя
    req.microphone = t.recordMic && opts_.selfTestDir.empty();
    req.fps = (UINT)std::max(1.0f, t.recordFps);
    req.gifFps = (UINT)std::max(1.0f, t.recordGifFps);
    req.gifMaxWidth = (UINT)std::max(64.0f, t.recordGifWidth);
    // Острова в записи нет (как выреза MacBook): его окна исключены из захвата, пока пишем
    island_.setCaptureExcluded(true);
    std::wstring error;
    if (!recorder_.start(req, wnd_, &error)) {
        TLOG("record: did not start: %ls", error.c_str());
        island_.setCaptureExcluded(false);
        captureState_ = CaptureState::Idle;
        island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Запись не началась"));
        return;
    }
    TLOG("record: started %ldx%ld %s", r.right - r.left, r.bottom - r.top, gif ? "gif" : "mp4");
    captureState_ = CaptureState::Recording;
    island_.recordStarted();
}

void App::stopRecording() {
    if (captureState_ != CaptureState::Recording) return;
    recorder_.stop(); // файл дописывается в фоне — ответ WM_APP_RECORD_DONE
    captureState_ = CaptureState::Idle;
    island_.recordEnded();
    island_.setCaptureExcluded(false);
    TLOG("record: stop");
}

void App::recordDone(LPARAM lp) {
    std::unique_ptr<RecordResult> r(reinterpret_cast<RecordResult*>(lp));
    if (!r || r->cancelled) return;
    if (!r->ok) {
        TLOG("record: failed: %ls", r->error.c_str());
        island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Запись не удалась"));
        return;
    }
    TLOG("record: %ux%u, %.1f s", r->width, r->height, r->seconds);
    recordSavedForTest_ = r->path;
    // Файл — в буфер обмена (вставить в чат) [≈ Kadr «видео в буфер»]
    if (systemTouchAllowed() && OpenClipboard(wnd_)) {
        EmptyClipboard();
        const size_t bytes = sizeof(DROPFILES) + (r->path.size() + 2) * sizeof(wchar_t);
        if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes)) {
            if (auto* df = (DROPFILES*)GlobalLock(h)) {
                df->pFiles = sizeof(DROPFILES);
                df->fWide = TRUE;
                memcpy((uint8_t*)df + sizeof(DROPFILES), r->path.c_str(), r->path.size() * sizeof(wchar_t));
                GlobalUnlock(h);
                if (!SetClipboardData(CF_HDROP, h)) GlobalFree(h);
            }
        }
        CloseClipboard();
    }
    island_.screenshotSaved(r->path, true, recordWhere_);
}

// ───────────────────────────── «Разметка», закреплённые снимки, текст ─────────────────────────────

bool App::loadShot(const std::wstring& path, std::vector<uint8_t>& bgra, UINT& w, UINT& h) {
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (!dev_.wic || FAILED(dev_.wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) ||
        FAILED(dec->GetFrame(0, &frame)) || FAILED(dev_.wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(conv->GetSize(&w, &h)) || !w || !h || (uint64_t)w * h > (1ull << 28))
        return false;
    bgra.resize((size_t)w * h * 4);
    return SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT)bgra.size(), bgra.data()));
}

MarkupWindow* App::openMarkup(const std::wstring& path, std::vector<uint8_t> bgra, UINT w, UINT h) {
    // Окно на снимок (уже открыто — вперёд), не больше 8
    for (auto& m : markups_)
        if (m->isOpen() && !path.empty() && _wcsicmp(m->path().c_str(), path.c_str()) == 0) {
            SetForegroundWindow(m->inputWindow());
            return m.get();
        }
    MarkupWindow* win = nullptr;
    for (auto& m : markups_)
        if (!m->isOpen() && !m->visible()) win = m.get();
    if (!win) {
        if (markups_.size() >= 8) return nullptr;
        markups_.push_back(std::make_unique<MarkupWindow>());
        win = markups_.back().get();
        win->init(popupEnv_);
        win->onPopupMenu = [this](std::vector<MenuItem> items, POINT at) {
            if (const MonitorInfo* m = monitorAtPoint(monitors_, at)) menus_.openAt(std::move(items), at, *m, backdropFor(m->handle), MenuPlace::Below);
        };
        win->onPin = [this](std::vector<uint8_t> px, UINT pw, UINT ph) { pinShot(std::move(px), pw, ph); };
        win->onExport = [this](std::vector<uint8_t> px, UINT pw, UINT ph, std::wstring file, bool clip) { exportShot(std::move(px), pw, ph, std::move(file), clip); };
        win->onCopyText = [this](const std::wstring& text) { copyText(text); };
        win->onRecognize = [this](std::vector<uint8_t> px, UINT pw, UINT ph, WPARAM tag) {
            recognizeText(std::move(px), pw, ph, cfg_.theme().island.ocrScale, wnd_, tag);
        };
        win->onTranslate = [this](std::vector<std::wstring> lines, WPARAM tag) { translateLines(std::move(lines), wnd_, tag); };
        win->onActive = [this, win] { updateAppMenus(win->inputWindow()); };
    }
    win->activateOnShow = systemTouchAllowed(); // самопроверка: окно не отнимает фокус у пользователя
    win->setTesting(!systemTouchAllowed());
    POINT c{};
    GetCursorPos(&c);
    const MonitorInfo* m = monitorAtPoint(monitors_, c);
    if (!m || !win->open(path, std::move(bgra), w, h, *m)) return nullptr;
    return win;
}

void App::pinShot(std::vector<uint8_t> bgra, UINT w, UINT h, std::optional<RECT> at) {
    PinnedShot* pin = nullptr;
    for (auto& p : pins_)
        if (!p->isOpen() && !p->visible()) pin = p.get();
    if (!pin) {
        // [≈ Kadr] не больше 20 сразу
        if (pins_.size() >= 20) {
            island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Закреплено 20 — закройте один"));
            return;
        }
        pins_.push_back(std::make_unique<PinnedShot>());
        pin = pins_.back().get();
        pin->init(popupEnv_);
        pin->onCopy = [this](std::vector<uint8_t> px, UINT pw, UINT ph) { exportShot(std::move(px), pw, ph, std::wstring(), true); };
        pin->onMarkup = [this](std::vector<uint8_t> px, UINT pw, UINT ph) { openMarkup(std::wstring(), std::move(px), pw, ph); };
        pin->onMenu = [this](std::vector<MenuItem> items, POINT p) {
            if (const MonitorInfo* m = monitorAtPoint(monitors_, p)) menus_.openAt(std::move(items), p, *m, backdropFor(m->handle), MenuPlace::Below);
        };
    }
    pin->activateOnShow = systemTouchAllowed();
    POINT c{};
    GetCursorPos(&c);
    const MonitorInfo* m = monitorAtPoint(monitors_, c);
    if (!m) return;
    pin->pin(std::move(bgra), w, h, *m, backdropFor(m->handle), at);
}

void App::exportShot(std::vector<uint8_t> bgra, UINT w, UINT h, std::wstring path, bool clipboard) {
    clipboard = clipboard && systemTouchAllowed();
    if (path.empty() && !clipboard) return;
    HWND notify = wnd_;
    std::thread([bgra = std::move(bgra), w, h, path, clipboard, notify]() mutable {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto* r = new CaptureSaved;
        r->banner = false;
        r->path = path;
        r->w = w;
        r->h = h;
        std::vector<uint8_t> png;
        const bool pngOk = encodeImage(bgra, w, h, png);
        r->ok = pngOk;
        if (!path.empty()) {
            const wchar_t* ext = PathFindExtensionW(path.c_str());
            const bool jpeg = ext && (_wcsicmp(ext, L".jpg") == 0 || _wcsicmp(ext, L".jpeg") == 0);
            std::vector<uint8_t> jpg;
            r->ok = jpeg ? encodeImage(bgra, w, h, jpg, GUID_ContainerFormatJpeg) && writeFile(path, jpg, true) : pngOk && writeFile(path, png, true);
            TLOG("markup: %ux%u saved %s", w, h, r->ok ? "ok" : "FAILED");
        }
        if (clipboard && pngOk) {
            r->png = std::move(png);
            r->bgra = std::move(bgra);
        }
        CoUninitialize();
        if (!PostMessageW(notify, WM_APP_CAPTURE_SAVED, 0, (LPARAM)r)) delete r;
    }).detach();
}

void App::copyText(const std::wstring& text) {
    if (!systemTouchAllowed()) {
        copiedForTest_ = text; // самопроверка: буфер обмена пользователя не трогаем
        return;
    }
    if (!OpenClipboard(wnd_)) return;
    EmptyClipboard();
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
        if (void* p = GlobalLock(h)) {
            memcpy(p, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(h);
            if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
        }
    }
    CloseClipboard();
}

void App::shotText(const std::wstring& path) {
    // «Скопировать текст» баннера [≈ Live Text у Mac, Kadr «Скопировать текст»]: распознать в фоне, текст — в буфер
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (!loadShot(path, px, w, h)) return;
    recognizeText(std::move(px), w, h, cfg_.theme().island.ocrScale, wnd_, 0);
}

void App::textFound(WPARAM tag, LPARAM lp) {
    std::unique_ptr<TextScan> scan(reinterpret_cast<TextScan*>(lp));
    if (!scan) return;
    if (tag == 0) {
        const std::wstring text = scan->all();
        if (!scan->ok && text.empty()) {
            island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Нет распознавания текста"));
        } else if (text.empty()) {
            island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Текст не найден"));
        } else {
            copyText(text);
            island_.showHud(Island::Hud::Info, 0, false, lang::tr(scan->lines.empty() ? L"QR-код скопирован" : L"Текст скопирован"));
        }
        return;
    }
    for (auto& m : markups_)
        if (m->tag() == tag) {
            m->textFound(std::move(*scan));
            return;
        }
}

void App::translated(WPARAM tag, LPARAM lp) {
    std::unique_ptr<Translation> t(reinterpret_cast<Translation*>(lp));
    if (!t) return;
    for (auto& m : markups_)
        if (m->tag() == tag) {
            m->translated(std::move(*t));
            return;
        }
}

void App::captureColor(const std::wstring& hex) {
    copyText(hex);
    island_.showHud(Island::Hud::Info, 0, false, lang::trf(L"Цвет {0} скопирован", {hex}));
}

} // namespace tahoe
