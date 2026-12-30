// «Снимок экрана» в острове (docs/architecture.md → «Снимок экрана в острове»): сочетания — из хука клавиатуры, замёрзший
// экран — ui/CaptureOverlay, панель режимов и отсчёт — в острове, файл, буфер обмена и баннер с результатом — здесь.
// «Вживую» [≈ Kadr]: замёрзший экран с разметкой (ui/CaptureOverlay, ui/MarkupDoc), плашка в острове (ui/IslandLive.cpp).
// Перенесённое из Kadr: запись экрана (platform/ScreenRecorder), закреплённые снимки
// (ui/PinnedShot), текст со снимка (platform/TextRecognizer), перевод (platform/Translator), «Скрыть личное» (platform/PrivacyScan)
#include "app/App.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "platform/InputHooks.h"
#include "platform/Launcher.h"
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

constexpr UINT_PTR kTimerCaptureStart = 51; // Пункт управления или Spotlight ушли с экрана — замораживаем его

// Записанный снимок — потоку интерфейса (WM_APP_CAPTURE_SAVED)
struct CaptureSaved {
    std::wstring path;         // файл (режим «только в буфер» — временный: для баннера и перетаскивания)
    std::wstring where;        // подпись баннера
    std::vector<uint8_t> png;  // буфер обмена: «PNG» — с прозрачными углами окна…
    std::vector<uint8_t> bgra; // …и CF_DIB — для программ, которые PNG не берут
    UINT w = 0, h = 0;
    bool ok = false;
    bool banner = true;        // баннер острова (снимок сразу — сочетанием); «вживую», закреплённый — только файл и буфер обмена
};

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

// Буфер обмена держит другая программа (менеджеры буфера, браузер, удалённый рабочий стол) — обычно миллисекунды: одной
// попыткой снимок и текст молча не копировались, а остров писал «Скопировано»
constexpr int kClipboardTries = 8;      // [≈] до 8 попыток…
constexpr DWORD kClipboardRetryMs = 10; // [≈] …через 10 мс: ~70 мс — короткое ожидание в потоке окон, дольше буфер почти не держат
bool openClipboardRetry(HWND owner) {
    for (int i = 0; i < kClipboardTries; ++i) {
        if (i) Sleep(kClipboardRetryMs);
        if (OpenClipboard(owner)) return true;
    }
    return false;
}

// Удалось ли последнее App::copyText (оно ничего не возвращает, а App.h — общий): подсказке «скопирован» — только при
// успехе. Только поток окон
bool g_textCopied = false;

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
    if (captureState_ != CaptureState::Freezing) return; // отменили, пока снимали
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
    bool instant = captureHow_ == 2;
    if (captureHow_ == 4) {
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
    } else if (captureHow_ == 5) {
        const RECT last = captureOverlay_.lastArea();
        if (last.right - last.left >= 4 && last.bottom - last.top >= 4) {
            capturePick_ = CaptureOverlay::Pick{last};
            instant = true;
        }
    } else if (captureHow_ == 2) {
        capturePick_ = underCursor();
    }
    if (instant) {
        std::vector<uint8_t> px;
        UINT w = 0, h = 0;
        if (cropFrozen(all, capturePick_.rect, capturePick_.corner, px, w, h)) finishCapture(std::move(px), w, h);
        else cancelCapture();
        return;
    }
    // Print Screen, Win+Shift+S, Win+Shift+5, Пункт управления, Spotlight — «вживую» [≈ Kadr]
    if (captureHow_ == 0) {
        openLive(frames);
        return;
    }
    // Win+Shift+4 и «прошлая область» без прошлой — область «отпустил — снимок» (⌘⇧4; Пробел — окно)
    captureState_ = CaptureState::Choosing;
    captureOverlay_.onCancel = [this] { cancelCapture(); }; // Alt+F4 — как Esc
    captureOverlay_.spaceToggles = true;
    captureOverlay_.open(std::move(frames), CaptureOverlay::Mode::Area, captureHow_ == 1);
    if (!captureOverlay_.isOpen()) {
        cancelCapture();
        return;
    }
    setCaptureSession(true); // остров — как был: протянул и отпустил — снимок

}

void App::capturePicked(const CaptureOverlay::Pick& pick) {
    capturePick_ = pick;
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (captureOverlay_.crop(pick.rect, pick.corner, px, w, h)) finishCapture(std::move(px), w, h);
    else cancelCapture();
}

void App::cancelCapture() {
    KillTimer(wnd_, kTimerCaptureStart);
    captureOverlay_.close();
    island_.captureEnd();
    setCaptureSession(false);
    if (captureState_ == CaptureState::Recording) return; // запись останавливает только «стоп» (stopRecording)
    if (captureState_ != CaptureState::Idle) TLOG("screenshot: cancelled");
    captureState_ = CaptureState::Idle;
}

void App::finishCapture(std::vector<uint8_t> bgra, UINT w, UINT h) {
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
    // [≈ Kadr «Скрывать данные при копировании»] почты, телефоны, карты… размываются до файла и буфера обмена
    const PrivacyLevel privacy = privacyLevel(cfg_.theme().island.capturePrivacy);
    const float ocrScale = cfg_.theme().island.ocrScale;
    HWND notify = wnd_;
    TLOG("screenshot: %ux%u -> file%s%s", w, h, clipboard ? " and clipboard" : "", privacy != PrivacyLevel::Off ? ", private data hidden" : "");
    // PNG во весь экран кодируется десятки мс — в своём потоке
    std::thread([bgra = std::move(bgra), w, h, path, where, clipboard, notify, privacy, ocrScale]() mutable {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto* r = new CaptureSaved;
        r->path = path;
        r->where = where;
        r->w = w;
        r->h = h;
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
    if (!r) return;
    // Файл не записался (папка на отключённом диске или в OneDrive, нет прав, диск полон): раньше — только строка в журнале,
    // пользователь не узнавал, и в буфер обмена ничего не попадало, хотя картинка готова. Теперь буфер — всё равно, и подсказка
    if (!r->ok) TLOG("screenshot: file not written");
    bool copied = false, busy = false;
    if (!r->png.empty() && !openClipboardRetry(wnd_)) {
        busy = true;
        TLOG("screenshot: clipboard busy, not copied");
    } else if (!r->png.empty()) {
        EmptyClipboard();
        // CF_DIB: 32 бита, строки снизу вверх — так его понимают все
        const size_t stride = (size_t)r->w * 4;
        if (HGLOBAL dib = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + stride * r->h)) {
            if (auto* p = (uint8_t*)GlobalLock(dib)) {
                BITMAPINFOHEADER bi{sizeof(BITMAPINFOHEADER), (LONG)r->w, (LONG)r->h, 1, 32, BI_RGB, (DWORD)(stride * r->h)};
                memcpy(p, &bi, sizeof(bi));
                for (UINT y = 0; y < r->h; ++y) memcpy(p + sizeof(bi) + stride * (r->h - 1 - y), r->bgra.data() + stride * y, stride);
                GlobalUnlock(dib);
                if (SetClipboardData(CF_DIB, dib)) copied = true;
                else GlobalFree(dib);
            }
        }
        if (HGLOBAL png = GlobalAlloc(GMEM_MOVEABLE, r->png.size())) {
            if (void* p = GlobalLock(png)) {
                memcpy(p, r->png.data(), r->png.size());
                GlobalUnlock(png);
                if (SetClipboardData(RegisterClipboardFormatW(L"PNG"), png)) copied = true;
                else GlobalFree(png);
            }
        }
        CloseClipboard();
    }
    // «Только в буфер» (captureFolder): файл — временный, для баннера; подпись обещает буфер обмена
    const bool clipboardOnly = r->banner && r->where == lang::tr(L"Скопирован в буфер обмена");
    if (!r->ok) {
        if (r->path.empty()) return; // только в буфер, и картинка не закодировалась — ни файла, ни буфера (журнал выше)
        // Баннера нет: его файла нет. «Только в буфер» и в буфер попало — пользователь получил, что хотел
        if (clipboardOnly && copied) island_.showHud(Island::Hud::Info, 0, false, r->where, IslandIcon::Copy);
        else island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Не удалось сохранить снимок"), IslandIcon::ShotArea);
        return;
    }
    if (!r->banner) {
        // «вживую», закреплённый снимок: файл и буфер — без нового баннера; подсказка «Скопировано» уже показана — заменить
        if (busy) island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Буфер обмена занят"), IslandIcon::Copy);
        return;
    }
    captureSavedForTest_ = r->path;
    island_.screenshotSaved(r->path, true, busy && clipboardOnly ? lang::tr(L"Буфер обмена занят") : r->where);
}

bool App::captureTimer(UINT_PTR id) {
    if (id != kTimerCaptureStart) return false;
    KillTimer(wnd_, id);
    if (captureState_ == CaptureState::Freezing) captureFreeze(1);
    return true;
}

void App::captureKey(WPARAM what, LPARAM vk) {
    InputHooks::get().acknowledge();
    if (what <= 2 || what == 4 || what == 5) {
        beginCapture((int)what);
        return;
    }
    if (captureState_ == CaptureState::Live) liveKey((UINT)vk, false, false);
    else if (vk == VK_ESCAPE) cancelCapture();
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
    if (k == "captureSaveTo") is.captureSaveTo = value.str("screenshots");
    else if (k == "captureCursor") is.captureCursor = value.boolean(false);
    else if (k == "captureLoupe") is.captureLoupe = value.boolean(false);
    else if (k == "capturePrivacy") is.capturePrivacy = value.str("off");
    else if (k == "recordFormat") is.recordFormat = value.str("mp4");
    else if (k == "recordAudio") is.recordAudio = value.boolean(true);
    else if (k == "recordMic") is.recordMic = value.boolean(false);
    if (systemTouchAllowed()) cfg_.setUser("theme.island." + k, std::move(value));
    if (k == "captureLoupe") captureOverlay_.raise(); // лупа появится сразу (перерисовка по мыши)
}

// ───────────────────────────── «вживую» [≈ Kadr] ─────────────────────────────

namespace {

// Миниатюра «Недавних»: вписана в 256 × 160 усреднением (обычная альфа → премультиплицированная)
Island::LiveThumb makeThumb(const std::vector<uint8_t>& bgra, UINT w, UINT h) {
    Island::LiveThumb t;
    if (!w || !h || bgra.size() < (size_t)w * h * 4) return t;
    const float k = std::min(1.0f, std::min(256.0f / w, 160.0f / h));
    t.w = std::max(1u, (UINT)std::lround(w * k));
    t.h = std::max(1u, (UINT)std::lround(h * k));
    t.pbgra.resize((size_t)t.w * t.h * 4);
    for (UINT y = 0; y < t.h; ++y) {
        const UINT sy0 = (UINT)((uint64_t)y * h / t.h), sy1 = std::max(sy0 + 1, (UINT)((uint64_t)(y + 1) * h / t.h));
        for (UINT x = 0; x < t.w; ++x) {
            const UINT sx0 = (UINT)((uint64_t)x * w / t.w), sx1 = std::max(sx0 + 1, (UINT)((uint64_t)(x + 1) * w / t.w));
            uint32_t sum[4]{}, n = 0;
            // Не больше 8 × 8 точек на точку миниатюры — быстро и без ряби
            const UINT stepX = std::max(1u, (sx1 - sx0) / 8), stepY = std::max(1u, (sy1 - sy0) / 8);
            for (UINT sy = sy0; sy < sy1; sy += stepY)
                for (UINT sx = sx0; sx < sx1; sx += stepX, ++n) {
                    const uint8_t* p = bgra.data() + ((size_t)sy * w + sx) * 4;
                    const uint32_t a = p[3];
                    sum[0] += p[0] * a / 255, sum[1] += p[1] * a / 255, sum[2] += p[2] * a / 255, sum[3] += a;
                }
            uint8_t* o = t.pbgra.data() + ((size_t)y * t.w + x) * 4;
            for (int c = 0; c < 4; ++c) o[c] = (uint8_t)(sum[c] / std::max(1u, n));
        }
    }
    return t;
}

std::wstring recentFolder() {
    const std::wstring dir = appDataDir() + L"\\recent";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring timeCaption(const FILETIME& ft) {
    FILETIME local{};
    SYSTEMTIME st{};
    FileTimeToLocalFileTime(&ft, &local);
    FileTimeToSystemTime(&local, &st);
    wchar_t s[16];
    swprintf_s(s, L"%d:%02d", st.wHour, st.wMinute);
    return s;
}

} // namespace

void App::openLive(std::vector<FrozenScreen>& frames) {
    // Print Screen, Win+Shift+S [≈ Kadr]: со старта — окно под курсором; плашка со всеми инструментами — в острове
    captureState_ = CaptureState::Live;
    liveShown_ = Island::LiveState{};
    // Под островом — замёрзший экран его монитора: стекло окошек плашки видит его
    const RECT ir = island_.contentRect();
    for (const FrozenScreen& f : frames)
        if (PtInRect(&f.rect, POINT{(ir.left + ir.right) / 2, ir.top + 2})) island_.captureBackdrop(f.bgra.data(), f.width, f.height, f.rect);
    captureOverlay_.onCancel = [this] { cancelCapture(); }; // Alt+F4 — закрыть сразу, не шагами Esc
    captureOverlay_.openLive(std::move(frames));
    if (!captureOverlay_.isOpen()) {
        cancelCapture();
        return;
    }
    MarkupDoc& doc = captureOverlay_.doc();
    doc.setColor(Island::kLivePalette[std::clamp(liveColor_, 0, 5)]);
    doc.onToast = [this](const std::wstring& text) { island_.liveToast(text); };
    doc.onCopyText = [this](const std::wstring& text) {
        copyText(text);
        return g_textCopied;
    };
    doc.onRecognize = [this](std::vector<uint8_t> px, UINT w, UINT h, WPARAM tag) { recognizeText(std::move(px), w, h, cfg_.theme().island.ocrScale, wnd_, tag); };
    doc.onTranslate = [this](std::vector<std::wstring> lines, WPARAM tag) { translateLines(std::move(lines), wnd_, tag); };
    liveLoadRecents();
    Island::LiveState st = liveStateNow();
    island_.captureLive(st);
    liveShown_ = st;
    liveSendRecents();
    setCaptureSession(true);
    captureOverlay_.focus();
    TLOG("screenshot: live");
}

Island::LiveState App::liveStateNow() {
    MarkupDoc& d = captureOverlay_.doc();
    const auto& t = cfg_.theme().island;
    Island::LiveState st;
    st.tool = (int)d.tool();
    st.blurKind = (int)d.blurKind();
    st.colorValue = d.color();
    st.color = -1;
    for (int i = 0; i < 6; ++i)
        if (std::abs(Island::kLivePalette[i].r - st.colorValue.r) + std::abs(Island::kLivePalette[i].g - st.colorValue.g) +
                std::abs(Island::kLivePalette[i].b - st.colorValue.b) < 0.02f)
            st.color = i;
    st.width = d.widthIndex();
    st.textStyle = (int)d.textStyle();
    st.blurStrength = d.blurStrength();
    st.censor = (int)d.privacy();
    st.canUndo = d.canUndo();
    st.canRedo = d.canRedo();
    st.translated = d.translationShown();
    st.busy = d.translating();
    st.recordAudio = t.recordAudio;
    st.recordMic = t.recordMic;
    st.saveTo = t.captureSaveTo == "desktop" ? 1 : t.captureSaveTo == "documents" ? 2 : 0;
    st.loupe = t.captureLoupe;
    return st;
}

void App::liveState() {
    // Плашке — только когда её вид меняется (разметка зовёт на каждое движение мыши)
    if (captureState_ != CaptureState::Live) return;
    const Island::LiveState st = liveStateNow();
    if (st == liveShown_) return;
    liveShown_ = st;
    island_.captureLiveState(st);
}

void App::liveLoadRecents() {
    // [≈ Kadr «Недавние»] снимки, скопированные и сохранённые из живого снимка, — файлами в папке данных; миниатюры — один раз
    if (liveRecentsLoaded_) return;
    liveRecentsLoaded_ = true;
    std::vector<std::pair<ULONGLONG, std::wstring>> found;
    WIN32_FIND_DATAW fd;
    const std::wstring dir = recentFolder();
    HANDLE h = FindFirstFileW((dir + L"\\*.png").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do found.push_back({(ULONGLONG)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime, dir + L"\\" + fd.cFileName});
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = 0; i < found.size(); ++i) {
        if (i >= kLiveRecentMax) {
            DeleteFileW(found[i].second.c_str());
            continue;
        }
        LiveRecent r;
        r.path = found[i].second;
        FILETIME ft{(DWORD)found[i].first, (DWORD)(found[i].first >> 32)};
        r.thumb.caption = timeCaption(ft);
        if (i < 6) { // в окошке видно 6 — их миниатюры сразу
            std::vector<uint8_t> px;
            UINT w = 0, h2 = 0;
            if (loadShot(r.path, px, w, h2)) {
                const std::wstring caption = r.thumb.caption;
                r.thumb = makeThumb(px, w, h2);
                r.thumb.caption = caption;
            }
        }
        liveRecents_.push_back(std::move(r));
    }
}

void App::liveSendRecents() {
    std::vector<Island::LiveThumb> thumbs;
    for (const LiveRecent& r : liveRecents_) thumbs.push_back(r.thumb);
    island_.captureLiveRecents(thumbs);
}

void App::liveRemember(const std::vector<uint8_t>& bgra, UINT w, UINT h) {
    if (!systemTouchAllowed()) return; // самопроверка и снимки — «Недавние» пользователя не трогают
    liveLoadRecents();
    LiveRecent r;
    r.path = freeName(recentFolder(), L"%04d-%02d-%02d %02d.%02d.%02d.png", L".png");
    r.thumb = makeThumb(bgra, w, h);
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    r.thumb.caption = timeCaption(ft);
    liveRecents_.insert(liveRecents_.begin(), r);
    while (liveRecents_.size() > kLiveRecentMax) {
        DeleteFileW(liveRecents_.back().path.c_str());
        liveRecents_.pop_back();
    }
    // PNG — в фоне (десятки мс во весь экран)
    std::thread([bgra, w, h, path = r.path]() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::vector<uint8_t> png;
        if (encodeImage(bgra, w, h, png)) writeFile(path, png, true);
        CoUninitialize();
    }).detach();
}

void App::liveFinish() {
    captureOverlay_.close();
    island_.captureEnd();
    setCaptureSession(false);
    captureState_ = CaptureState::Idle;
}

bool App::liveExport(std::vector<uint8_t>& bgra, UINT& w, UINT& h) {
    // Выделенное с разметкой; выделения нет — окно под курсором (по рабочему столу — монитор) [≈ Kadr]
    return captureOverlay_.exportSelection(bgra, w, h);
}

void App::liveCopy() {
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (!liveExport(px, w, h)) return;
    TLOG("screenshot: live copy %ux%u", w, h);
    liveRemember(px, w, h);
    liveFinish();
    captureSavedForTest_.clear();
    exportShot(std::move(px), w, h, std::wstring(), true);
    island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Скопировано"), IslandIcon::Copy);
}

void App::liveSave(bool as) {
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (!liveExport(px, w, h)) return;
    std::wstring where;
    std::string saveTo = cfg_.theme().island.captureSaveTo;
    if (saveTo == "clipboard") saveTo = "screenshots"; // «только в буфер» — у «Сохранить» папка всё равно нужна
    std::wstring dir = captureFolder(saveTo, where);
    if (!opts_.selfTestDir.empty()) {
        dir = opts_.selfTestDir;
        while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
    }
    std::wstring path = freeName(dir, L"Снимок экрана %04d-%02d-%02d в %02d.%02d.%02d.png", L".png");
    liveRemember(px, w, h);
    liveFinish(); // [≈ Kadr] «Сохранить как…» — сначала уходит замёрзший экран, потом окно выбора файла
    if (as) {
        if (!systemTouchAllowed()) return;
        ComPtr<IFileSaveDialog> dlg;
        if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
        const std::wstring png = lang::tr(L"Картинка PNG"), jpg = lang::tr(L"Картинка JPEG");
        const COMDLG_FILTERSPEC types[] = {{png.c_str(), L"*.png"}, {jpg.c_str(), L"*.jpg;*.jpeg"}};
        dlg->SetFileTypes(2, types);
        dlg->SetDefaultExtension(L"png");
        dlg->SetFileName(PathFindFileNameW(path.c_str()));
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(dir.c_str(), nullptr, IID_PPV_ARGS(&folder)))) dlg->SetFolder(folder.Get());
        if (FAILED(dlg->Show(nullptr))) return;
        ComPtr<IShellItem> item;
        PWSTR chosen = nullptr;
        if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen))) return;
        path = chosen;
        CoTaskMemFree(chosen);
        SHFILEINFOW sfi{};
        const std::wstring folderPath = path.substr(0, path.find_last_of(L"\\/"));
        where = lang::trf(L"Сохранён в «{0}»", {SHGetFileInfoW(folderPath.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) ? sfi.szDisplayName : folderPath});
    }
    TLOG("screenshot: live save %ux%u", w, h);
    captureSavedForTest_ = path;
    exportShot(std::move(px), w, h, path, false);
    island_.showHud(Island::Hud::Info, 0, false, where, IslandIcon::Folder);
}

void App::livePin() {
    // [≈ Kadr «Поверх окон»] снимок — окном поверх всех, там же, где выделение
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (!liveExport(px, w, h)) return;
    const RECT at = captureOverlay_.selectionRect();
    liveRemember(px, w, h);
    liveFinish();
    pinShot(std::move(px), w, h, at);
}

void App::liveOcr() {
    // [≈ Kadr «Текст»] распознать выделенное (размытое уже размыто — не прочитается), весь текст — в буфер, закрыть
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (!liveExport(px, w, h)) return;
    liveFinish();
    island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Распознаю текст…"));
    recognizeText(std::move(px), w, h, cfg_.theme().island.ocrScale, wnd_, 0);
}

void App::liveRecord() {
    // [≈ Kadr «Запись области»] выделенное (нет — окно под курсором) пишется вживую, без разметки
    if (!captureOverlay_.ensureSelection()) return;
    CaptureOverlay::Pick pick{captureOverlay_.selectionRect(), captureOverlay_.selectionWindow(), 0};
    if (pick.rect.right - pick.rect.left < 16 || pick.rect.bottom - pick.rect.top < 16) {
        island_.liveToast(lang::tr(L"Область слишком мала для записи"));
        return;
    }
    startRecording(pick); // замёрзший экран и плашка уходят там же
}

void App::liveRecent(int index) {
    // Недавний снимок — снова в буфер обмена, замёрзший экран уходит
    if (index < 0 || index >= (int)liveRecents_.size()) return;
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (!loadShot(liveRecents_[index].path, px, w, h)) {
        island_.liveToast(lang::tr(L"Снимок не найден"));
        return;
    }
    liveFinish();
    exportShot(std::move(px), w, h, std::wstring(), true);
    island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Скопировано"), IslandIcon::Copy);
}

void App::liveAction(Island::LiveAction a, int v) {
    using A = Island::LiveAction;
    if (captureState_ != CaptureState::Live) return;
    MarkupDoc& d = captureOverlay_.doc();
    switch (a) {
    case A::Tool:
        if (v >= 100) {
            d.setBlurKind((MarkupDoc::BlurKind)std::clamp(v - 100, 0, 3));
            captureOverlay_.setTool(MarkupDoc::Tool::Blur);
        } else {
            captureOverlay_.setTool((MarkupDoc::Tool)v);
        }
        break;
    case A::Color:
        liveColor_ = std::clamp(v, 0, 5);
        d.setColor(Island::kLivePalette[liveColor_]);
        break;
    case A::Width: d.setWidthIndex(v); break;
    case A::TextStyle: d.setTextStyle((MarkupDoc::TextStyle)std::clamp(v, 0, 3)); break;
    case A::BlurStrength: d.setBlurStrength(v); break;
    case A::Censor:
        if (!captureOverlay_.ensureSelection()) break;
        d.applyPrivacy((PrivacyLevel)std::clamp(v, 0, 3));
        break;
    case A::Undo: d.undo(false); break;
    case A::Redo: d.undo(true); break;
    case A::Close: cancelCapture(); return;
    case A::Recent: liveRecent(v); return;
    case A::Record: liveRecord(); return;
    case A::RecordAudio: setCaptureOption("recordAudio", Json(v != 0)); break;
    case A::RecordMic: setCaptureOption("recordMic", Json(v != 0)); break;
    case A::Pin: livePin(); return;
    case A::Ocr: liveOcr(); return;
    case A::Translate:
        if (!captureOverlay_.ensureSelection()) break;
        d.toggleTranslation();
        break;
    case A::Save: liveSave(false); return;
    case A::SaveAs: liveSave(true); return;
    case A::Copy: liveCopy(); return;
    case A::SaveTo: {
        static const char* places[3] = {"screenshots", "desktop", "documents"};
        setCaptureOption("captureSaveTo", Json(std::string(places[std::clamp(v, 0, 2)])));
        break;
    }
    case A::Loupe: setCaptureOption("captureLoupe", Json(v != 0)); break;
    }
    captureOverlay_.focus(); // клавиатура — снова замёрзшему экрану (нажатие по острову её не берёт, но на всякий случай)
    liveState();
}

bool App::liveKey(UINT vk, bool ctrl, bool shift) {
    if (captureState_ != CaptureState::Live) return false;
    if (vk == VK_ESCAPE) {
        // [≈ Kadr] шаг за шагом: окошко острова, разметка (текст, фигура, инструмент), потом закрыть
        if (island_.closeLivePopover()) return true;
        if (captureOverlay_.escape()) {
            liveState();
            return true;
        }
        cancelCapture();
        return true;
    }
    if (vk == VK_RETURN && !ctrl) {
        liveCopy();
        return true;
    }
    if (ctrl) {
        switch (vk) {
        case 'C':
            if (shift) liveOcr();
            else liveCopy();
            return true;
        case 'S': liveSave(shift); return true;
        case 'T': liveAction(Island::LiveAction::Translate, 0); return true;
        case 'D': livePin(); return true;
        case 'H': island_.toggleLivePopover(7); return true;
        default: return false;
        }
    }
    if (vk >= '1' && vk <= '6') {
        liveAction(Island::LiveAction::Color, (int)(vk - '1'));
        return true;
    }
    return false;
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
        island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Запись не началась"), IslandIcon::RecordArea);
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
    // Запись кончилась сама (монитор отключили, диск полон, сбой кодировщика), без stopRecording: остров показывал бы
    // красную точку и время дальше и оставался невидимым для снимков. Итог прошлой записи при уже идущей новой — не трогает
    if (captureState_ == CaptureState::Recording && !recorder_.running()) {
        captureState_ = CaptureState::Idle;
        island_.recordEnded();
        island_.setCaptureExcluded(false);
        TLOG("record: ended by itself");
    }
    if (!r || r->cancelled) return;
    if (!r->ok) {
        TLOG("record: failed: %ls", r->error.c_str());
        island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Запись не удалась"), IslandIcon::RecordArea);
        return;
    }
    TLOG("record: %ux%u, %.1f s", r->width, r->height, r->seconds);
    recordSavedForTest_ = r->path;
    // Файл — в буфер обмена (вставить в чат) [≈ Kadr «видео в буфер»]. Буфер занят — «только в буфер» об этом и скажет
    std::wstring where = recordWhere_;
    if (systemTouchAllowed() && !openClipboardRetry(wnd_)) {
        TLOG("record: clipboard busy, not copied");
        if (where == lang::tr(L"Скопирована в буфер обмена")) where = lang::tr(L"Буфер обмена занят");
    } else if (systemTouchAllowed()) {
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
    island_.screenshotSaved(r->path, true, where);
}

// ───────────────────────────── закреплённые снимки, текст ─────────────────────────────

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

void App::pinShot(std::vector<uint8_t> bgra, UINT w, UINT h, std::optional<RECT> at) {
    PinnedShot* pin = nullptr;
    for (auto& p : pins_)
        if (!p->isOpen() && !p->visible()) pin = p.get();
    if (!pin) {
        // [≈ Kadr] не больше 20 сразу
        if (pins_.size() >= 20) {
            island_.showHud(Island::Hud::Info, 0, false, lang::tr(L"Закреплено 20 — закройте один"), IslandIcon::ShotArea);
            return;
        }
        pins_.push_back(std::make_unique<PinnedShot>());
        pin = pins_.back().get();
        pin->init(popupEnv_);
        pin->onCopy = [this](std::vector<uint8_t> px, UINT pw, UINT ph) { exportShot(std::move(px), pw, ph, std::wstring(), true); };
        pin->onMenu = [this](std::vector<MenuItem> items, POINT p) {
            if (const MonitorInfo* m = monitorAtPoint(monitors_, p)) menus_.openAt(std::move(items), p, *m, backdropFor(m->handle), MenuPlace::Below);
        };
    }
    pin->activateOnShow = systemTouchAllowed();
    POINT c{};
    GetCursorPos(&c);
    const MonitorInfo* m = monitorAtPoint(monitors_, c);
    if (!m) return;
    if (at) {
        HMONITOR which = MonitorFromRect(&*at, MONITOR_DEFAULTTONEAREST);
        for (const auto& display : monitors_)
            if (display.handle == which) m = &display;
    }
    // Снимок рисует свои пиксели и тень. Захват окон под ним ему не нужен.
    pin->pin(std::move(bgra), w, h, *m, nullptr, at);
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
            TLOG("screenshot: %ux%u saved %s", w, h, r->ok ? "ok" : "FAILED");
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
    g_textCopied = false;
    if (!systemTouchAllowed()) {
        copiedForTest_ = text; // самопроверка: буфер обмена пользователя не трогаем
        g_textCopied = true;
        return;
    }
    if (!openClipboardRetry(wnd_)) {
        TLOG("clipboard: busy, text not copied");
        return;
    }
    EmptyClipboard();
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
        if (void* p = GlobalLock(h)) {
            memcpy(p, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(h);
            if (SetClipboardData(CF_UNICODETEXT, h)) g_textCopied = true;
            else GlobalFree(h);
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
            island_.showHud(Island::Hud::Info, 0, false,
                            lang::tr(!g_textCopied ? L"Буфер обмена занят" : scan->lines.empty() ? L"QR-код скопирован" : L"Текст скопирован"));
        }
        return;
    }
    if (captureOverlay_.live()) captureOverlay_.doc().textFound(tag, std::move(*scan));
    liveState();
}

void App::translated(WPARAM tag, LPARAM lp) {
    std::unique_ptr<Translation> t(reinterpret_cast<Translation*>(lp));
    if (!t) return;
    if (captureOverlay_.live()) captureOverlay_.doc().translated(tag, std::move(*t));
    liveState();
}

void App::captureColor(const std::wstring& hex) {
    copyText(hex);
    island_.showHud(Island::Hud::Info, 0, false, g_textCopied ? lang::trf(L"Цвет {0} скопирован", {hex}) : lang::tr(L"Буфер обмена занят"), IslandIcon::Copy);
}

} // namespace tahoe
