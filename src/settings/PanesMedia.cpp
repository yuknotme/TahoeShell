// «Дисплеи», «Обои» (и заставка), «Оформление», «Звук» — по Mac пользователя [M] s4, s6, s7
#include "core/Log.h"
#include "core/Paths.h"
#include "design/Design.h"
#include "platform/AppleIcons.h"
#include "platform/Launcher.h"
#include "platform/MacIcons.h"
#include "platform/Monitors.h"
#include "render/Draw2D.h"
#include "settings/AudioEndpoints.h"
#include "settings/PrefsBuild.h"
#include "core/Lang.h"
#include "settings/WinSettings.h"

#include <endpointvolume.h>
#include <audiopolicy.h>
#include <commdlg.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <mmsystem.h>
#include <shellscalingapi.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <icm.h>
#include <mutex>
#include <thread>

#pragma comment(lib, "mscms.lib")

namespace tahoe::prefs {

using namespace b;

namespace {

// ───────────────────────────── дисплеи ─────────────────────────────

std::wstring g_display;           // выбранный монитор (\\.\DISPLAYn); пусто — основной
bool g_allModes = false;          // «Показать все разрешения»

struct Mode {
    DWORD w = 0, h = 0, hz = 0;
};

std::vector<Mode> displayModes(const std::wstring& dev) {
    std::vector<Mode> out;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    for (DWORD i = 0; EnumDisplaySettingsExW(dev.c_str(), i, &dm, 0); ++i) {
        if (dm.dmBitsPerPel < 24) continue;
        out.push_back({dm.dmPelsWidth, dm.dmPelsHeight, dm.dmDisplayFrequency});
    }
    return out;
}

DEVMODEW currentMode(const std::wstring& dev) {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    EnumDisplaySettingsExW(dev.c_str(), ENUM_CURRENT_SETTINGS, &dm, 0);
    return dm;
}

std::wstring displayName(const MonitorInfo& m) {
    DISPLAY_DEVICEW dd{sizeof(dd)};
    // Имя монитора (второй уровень EnumDisplayDevices — сам монитор, а не видеокарта)
    if (EnumDisplayDevicesW(m.device.c_str(), 0, &dd, 0) && dd.DeviceString[0]) {
        std::wstring s = dd.DeviceString;
        if (s.find(L"Generic") != std::wstring::npos || s.find(L"PnP") != std::wstring::npos)
            return m.primary ? L"Основной монитор" : L"Монитор";
        return s;
    }
    return m.primary ? L"Основной монитор" : L"Монитор";
}

// Монитор index сдвинули на (dx, dy) px рабочего стола [M] «Дисплеи» Mac: он прилипает к ближайшему краю соседа (вдоль края —
// к его верху, низу или середине, если ближе snap px), основной остаётся в (0, 0) — сдвигаются остальные; Windows применяет
// (setDisplayPositions — SetDisplayConfig, как «Параметры» Windows)
void arrangeDisplay(const std::vector<MonitorInfo>& mons, size_t index, float dx, float dy, float snap) {
    if (index >= mons.size() || mons.size() < 2) return;
    std::vector<RECT> pos;
    for (const MonitorInfo& m : mons) pos.push_back(m.rect);
    const RECT cur = pos[index];
    const LONG w = cur.right - cur.left, h = cur.bottom - cur.top;
    const float L = cur.left + dx, T = cur.top + dy;
    float bestD = 1e30f, bestL = L, bestT = T;
    for (size_t o = 0; o < pos.size(); ++o) {
        if (o == index) continue;
        const RECT& R = pos[o];
        // Вдоль края: перекрытие хотя бы в пиксель; рядом с верхом, низом или серединой соседа — ровно по ним
        auto along = [snap](float v, float lo, float hi, float a, float b, float c) {
            v = std::clamp(v, lo, hi);
            for (float t : {a, b, c})
                if (std::abs(v - t) <= snap) return t;
            return v;
        };
        const float vT = along(T, (float)R.top - h + 1, (float)R.bottom - 1, (float)R.top, (float)R.bottom - h, (R.top + R.bottom - h) / 2.0f);
        const float hL = along(L, (float)R.left - w + 1, (float)R.right - 1, (float)R.left, (float)R.right - w, (R.left + R.right - w) / 2.0f);
        const float cand[4][2] = {{(float)R.left - w, vT}, {(float)R.right, vT}, {hL, (float)R.top - h}, {hL, (float)R.bottom}};
        for (const auto& c : cand) {
            const float d = std::hypot(c[0] - L, c[1] - T);
            if (d < bestD) {
                bestD = d;
                bestL = c[0];
                bestT = c[1];
            }
        }
    }
    pos[index] = RECT{(LONG)std::lround(bestL), (LONG)std::lround(bestT), (LONG)std::lround(bestL) + w, (LONG)std::lround(bestT) + h};
    // Основной — в (0, 0)
    for (size_t i = 0; i < mons.size(); ++i)
        if (mons[i].primary) {
            const LONG ox = pos[i].left, oy = pos[i].top;
            for (RECT& r : pos) OffsetRect(&r, -ox, -oy);
        }
    if (win::sandboxBlocks(L"дисплеи: расстановка")) return;
    std::vector<std::pair<std::wstring, POINT>> moved;
    for (size_t i = 0; i < mons.size(); ++i)
        if (pos[i].left != mons[i].rect.left || pos[i].top != mons[i].rect.top) moved.push_back({mons[i].device, POINT{pos[i].left, pos[i].top}});
    if (!moved.empty() && !setDisplayPositions(moved)) TLOG("displays: arrangement not applied");
}

// Сменить режим монитора с подтверждением: через 15 с без ответа — назад (как в Windows; у Mac — без вопроса)
void applyMode(const Ctx& c, const std::wstring& dev, DEVMODEW next) {
    DEVMODEW old = currentMode(dev);
    next.dmSize = sizeof(next);
    if (ChangeDisplaySettingsExW(dev.c_str(), &next, nullptr, CDS_TEST, nullptr) != DISP_CHANGE_SUCCESSFUL) {
        c.alert(L"Этот режим недоступен", L"Монитор или видеокарта не поддерживают его.", {{L"OK", {}, true, true}});
        return;
    }
    if (ChangeDisplaySettingsExW(dev.c_str(), &next, nullptr, CDS_UPDATEREGISTRY, nullptr) != DISP_CHANGE_SUCCESSFUL) return;
    // Срок — по часам, а не суммой времени кадров: кадры идут, только пока в окне что-то движется (между ними отсчёт
    // стоял, и погасший от неподходящего режима экран сам не возвращался). Будит окно будильник листа (PrefsWindow::tick)
    const ULONGLONG deadline = GetTickCount64() + (ULONGLONG)(std::max(1.0, c.motion().prefs.displayRevert) * 1000.0);
    auto shown = std::make_shared<int>(-1);
    auto done = std::make_shared<bool>(false);
    auto revert = [dev, old]() mutable { ChangeDisplaySettingsExW(dev.c_str(), &old, nullptr, CDS_UPDATEREGISTRY, nullptr); };
    Sheet s;
    s.alert = true;
    s.title = L"Сохранить эти параметры дисплея?";
    s.message = L"Если не ответить, через 15 с вернутся прежние.";
    s.icon = icon("display", tint::blue, 0.6f);
    s.buttons = {{lang::trc(L"дисплей", L"Сохранить"), {}, true, false}, {L"Вернуть", revert, false, true}};
    PrefsWindow* w = c.win;
    s.tick = [deadline, shown, done, revert, w](double) mutable {
        if (*done) return false;
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            *done = true;
            revert();
            w->closeSheet();
            return true;
        }
        const int left = (int)((deadline - now + 999) / 1000);
        const bool changed = left != *shown;
        *shown = left;
        return changed;
    };
    c.sheet(std::move(s));
}

// ───────────────────────────── обои ─────────────────────────────

using win::currentWallpaper;
using win::desktopColor;

void setWallpaper(const std::wstring& path) {
    ComPtr<IDesktopWallpaper> dw;
    if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw)))) {
        dw->Enable(TRUE);
        dw->SetWallpaper(nullptr, path.c_str());
    }
}

void setSolidColor(COLORREF c) {
    ComPtr<IDesktopWallpaper> dw;
    if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw)))) {
        dw->SetBackgroundColor(c);
        dw->Enable(FALSE); // без картинки — сплошной цвет
    }
}

std::vector<std::wstring> imagesIn(const std::wstring& dir, bool recursive, size_t limit) {
    std::vector<std::wstring> out;
    std::vector<std::wstring> stack{dir};
    while (!stack.empty() && out.size() < limit) {
        const std::wstring d = stack.back();
        stack.pop_back();
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW((d + L"\\*").c_str(), &fd);
        if (f == INVALID_HANDLE_VALUE) continue;
        do {
            const std::wstring n = fd.cFileName;
            if (n == L"." || n == L"..") continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (recursive) stack.push_back(d + L"\\" + n);
                continue;
            }
            const std::wstring low = toLower(n);
            for (const wchar_t* ext : {L".jpg", L".jpeg", L".png", L".bmp", L".webp"})
                if (low.size() > wcslen(ext) && low.compare(low.size() - wcslen(ext), wcslen(ext), ext) == 0) {
                    out.push_back(d + L"\\" + n);
                    break;
                }
        } while (FindNextFileW(f, &fd) && out.size() < limit);
        FindClose(f);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::map<std::string, bool> g_expanded; // «Показать все» по разделам

// Рабочий стол — сплошной цвет (картинки нет)
bool solidColorDesktop() { return currentWallpaper().empty(); }

Color colorOf(COLORREF c) { return Color{GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f, 1}; }

// Названия обоев Windows — из её тем (Resources\Themes\*.theme): DisplayName (строка ресурса — на языке Windows) по
// картинке темы; остальные картинки той же папки — тем же названием
const std::wstring& themeName(const std::wstring& file) {
    static std::map<std::wstring, std::wstring> byFile, byFolder;
    static bool loaded = false;
    if (!loaded) {
        loaded = true;
        wchar_t windir[MAX_PATH];
        GetWindowsDirectoryW(windir, MAX_PATH);
        const std::wstring dir = std::wstring(windir) + L"\\Resources\\Themes\\";
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW((dir + L"*.theme").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                const std::wstring path = dir + fd.cFileName;
                wchar_t wp[1024] = {}, dn[512] = {}, full[1024] = {};
                GetPrivateProfileStringW(L"Control Panel\\Desktop", L"Wallpaper", L"", wp, (DWORD)std::size(wp), path.c_str());
                GetPrivateProfileStringW(L"Theme", L"DisplayName", L"", dn, (DWORD)std::size(dn), path.c_str());
                if (!wp[0] || !dn[0]) continue;
                ExpandEnvironmentStringsW(wp, full, (DWORD)std::size(full));
                std::wstring name = dn;
                if (name[0] == L'@') {
                    wchar_t src[512] = {}, buf[512] = {};
                    ExpandEnvironmentStringsW(dn, src, (DWORD)std::size(src));
                    name = SUCCEEDED(SHLoadIndirectString(src, buf, (UINT)std::size(buf), nullptr)) ? buf : L"";
                }
                if (name.empty()) continue;
                const std::wstring low = toLower(full);
                byFile.emplace(low, name);
                byFolder.emplace(low.substr(0, low.find_last_of(L'\\')), name);
            } while (FindNextFileW(f, &fd));
            FindClose(f);
        }
    }
    static const std::wstring none;
    const std::wstring low = toLower(file);
    if (auto it = byFile.find(low); it != byFile.end()) return it->second;
    if (auto it = byFolder.find(low.substr(0, low.find_last_of(L'\\'))); it != byFolder.end()) return it->second;
    return none;
}

// Название обоев: тема Windows или имя файла без расширения
std::wstring wallpaperName(const std::wstring& file) {
    if (const std::wstring& theme = themeName(file); !theme.empty()) return theme;
    std::wstring name = file.substr(file.find_last_of(L"\\/") + 1);
    if (const size_t dot = name.find_last_of(L'.'); dot != std::wstring::npos && dot > 0) name.resize(dot);
    return name;
}

// Не влезает — середина заменяется «…» («Водоросли у берего…ифорнии» [M] s4)
std::wstring middleTruncate(const Font& f, const std::wstring& text, float width) {
    if (design().measure(f, text) <= width) return text;
    for (size_t keep = text.size(); keep > 1; --keep) {
        const size_t head = (keep + 1) / 2, tail = keep / 2;
        std::wstring cut = text.substr(0, head) + L"\u2026" + text.substr(text.size() - tail);
        if (design().measure(f, cut) <= width) return cut;
    }
    return L"\u2026";
}

// Картинка с обрезкой лишнего (заполнение без искажений) в скруглённой рамке
void drawCover(DrawCtx& d, const std::wstring& file, RectF r, float radius) {
    PrefsWindow& w = *d.win;
    ID2D1Bitmap* bmp = file.empty() ? nullptr : w.imageFor(file);
    if (!bmp && !file.empty()) w.requestImage(file);
    ComPtr<ID2D1RoundedRectangleGeometry> clip;
    w.device()->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(r), radius, radius), &clip);
    ComPtr<ID2D1Layer> layer;
    d.d2d->CreateLayer(&layer);
    d.d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), layer.Get());
    d.d2d->FillRectangle(toD2D(r), w.brush(w.C().wallTileFill));
    if (bmp) {
        const D2D1_SIZE_F bs = bmp->GetSize();
        const float k = std::max(r.w / std::max(1.0f, bs.width), r.h / std::max(1.0f, bs.height));
        const float bw = bs.width * k, bh = bs.height * k;
        const D2D1_RECT_F dst = D2D1::RectF(r.cx() - bw / 2, r.cy() - bh / 2, r.cx() + bw / 2, r.cy() + bh / 2);
        d.d2d->DrawBitmap(bmp, &dst, 1, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
    }
    d.d2d->PopLayer();
    // Кромка [M] несжатые снимки c-00.24.43, c-00.24.53: 2 px по краю картинки — 1 px снаружи, 1 px поверх неё
    // (в тёмном белая 4 %: фон 45 → 53, в светлом чёрная 4 %: 255 → 245) — картинка не сливается с окном
    const float e = 2 * std::max(1.0f, std::round(w.pt(1)));
    d.d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(r), radius, radius), w.brush(w.C().wallTileEdge), e);
}

// Цветовой профиль монитора по умолчанию («Управление цветом» Windows: свой у пользователя или общий) — имя файла
// без расширения; пусто — профиля нет (Windows считает монитор sRGB)
std::wstring displayProfileName(const std::wstring& adapterDevice) {
    DISPLAY_DEVICEW dd{sizeof(dd)};
    if (adapterDevice.empty() || !EnumDisplayDevicesW(adapterDevice.c_str(), 0, &dd, EDD_GET_DEVICE_INTERFACE_NAME) || !dd.DeviceID[0]) return {};
    BOOL perUser = FALSE;
    WcsGetUsePerUserProfiles(dd.DeviceID, CLASS_MONITOR, &perUser);
    const WCS_PROFILE_MANAGEMENT_SCOPE scope = perUser ? WCS_PROFILE_MANAGEMENT_SCOPE_CURRENT_USER : WCS_PROFILE_MANAGEMENT_SCOPE_SYSTEM_WIDE;
    DWORD size = 0;
    if (!WcsGetDefaultColorProfileSize(scope, dd.DeviceID, CPT_ICC, CPST_NONE, 0, &size) || size < sizeof(wchar_t) * 2) return {};
    std::wstring buf(size / sizeof(wchar_t), L'\0');
    if (!WcsGetDefaultColorProfile(scope, dd.DeviceID, CPT_ICC, CPST_NONE, 0, size, buf.data())) return {};
    buf.resize(wcslen(buf.c_str()));
    if (const size_t dot = buf.find_last_of(L'.'); dot != std::wstring::npos && dot > 0) buf.resize(dot);
    return buf;
}

// Размер картинки в пикселях (заголовок файла, без декодирования); {0, 0} — не удалось
SIZE imagePixelSize(const std::wstring& file) {
    SIZE s{0, 0};
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT w = 0, h = 0;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
        SUCCEEDED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)))
        s = SIZE{(LONG)w, (LONG)h};
    return s;
}

// Превью в шапке «Обоев» [M] c-00.24.53 (попиксельно): у Mac это уменьшенный экран целиком — обои разложены по форме
// монитора так, как выбрано в размещении, и картинка экрана сжата в плитку 160 × 100 неравномерно (экран 16:9 →
// плитка 16:10: масштаб 0.0833 по ширине и 0.0926 по высоте — клетки тестовых обоев 41.5/30 и 37.5/28 px, как у Mac).
// Галерея ниже — обычная обрезка по плитке (drawCover). Поля «вписать» и «по центру» — цветом рабочего стола
void drawScreenPreview(DrawCtx& d, const std::wstring& file, SIZE imagePx, int pos, COLORREF back, RectF r, float radius) {
    PrefsWindow& w = *d.win;
    ID2D1Bitmap* bmp = file.empty() ? nullptr : w.imageFor(file);
    if (!bmp && !file.empty()) w.requestImage(file);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(w.hwnd(), MONITOR_DEFAULTTOPRIMARY), &mi);
    const float mw = (float)std::max<LONG>(1, mi.rcMonitor.right - mi.rcMonitor.left);
    const float mh = (float)std::max<LONG>(1, mi.rcMonitor.bottom - mi.rcMonitor.top);
    ComPtr<ID2D1RoundedRectangleGeometry> clip;
    w.device()->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(r), radius, radius), &clip);
    ComPtr<ID2D1Layer> layer;
    d.d2d->CreateLayer(&layer);
    d.d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), layer.Get());
    d.d2d->FillRectangle(toD2D(r), w.brush(bmp ? colorOf(back) : w.C().wallTileFill));
    if (bmp) {
        const D2D1_SIZE_F bs = bmp->GetSize();
        // Картинка на экране — в пикселях монитора (миниатюра меньше подлинника: размер — из файла)
        const float iw = imagePx.cx > 0 ? (float)imagePx.cx : bs.width, ih = imagePx.cy > 0 ? (float)imagePx.cy : bs.height;
        const float sx = r.w / mw, sy = r.h / mh; // экран → плитка
        auto toTile = [&](float x0, float y0, float x1, float y1) {
            return D2D1::RectF(r.x + x0 * sx, r.y + y0 * sy, r.x + x1 * sx, r.y + y1 * sy);
        };
        if (pos == DWPOS_TILE) {
            // Мозаика: подлинный размер от левого верхнего угла экрана, повтор
            ComPtr<ID2D1BitmapBrush> tile;
            if (SUCCEEDED(d.d2d->CreateBitmapBrush(bmp, D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP,
                                                                                     D2D1_BITMAP_INTERPOLATION_MODE_LINEAR),
                                                   &tile))) {
                tile->SetTransform(D2D1::Matrix3x2F::Scale(iw / std::max(1.0f, bs.width) * sx, ih / std::max(1.0f, bs.height) * sy) *
                                   D2D1::Matrix3x2F::Translation(r.x, r.y));
                d.d2d->FillRectangle(toD2D(r), tile.Get());
            }
        } else {
            float k = 1, dw = mw, dh = mh;
            if (pos == DWPOS_FIT) k = std::min(mw / iw, mh / ih);
            else if (pos == DWPOS_CENTER) k = 1;
            else if (pos != DWPOS_STRETCH) k = std::max(mw / iw, mh / ih); // заполнить (и «на все мониторы»)
            if (pos != DWPOS_STRETCH) dw = iw * k, dh = ih * k;
            const D2D1_RECT_F dst = toTile((mw - dw) / 2, (mh - dh) / 2, (mw + dw) / 2, (mh + dh) / 2);
            d.d2d->DrawBitmap(bmp, &dst, 1, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
        }
    }
    d.d2d->PopLayer();
    const float e = 2 * std::max(1.0f, std::round(w.pt(1)));
    d.d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(r), radius, radius), w.brush(w.C().wallTileEdge), e);
}

// Подпись под картинкой [M] s4: по центру, до двух строк; что не влезло во вторую — многоточием в середине
void drawTileLabel(DrawCtx& d, const std::wstring& text, float cx, float top, float width) {
    PrefsWindow& w = *d.win;
    const auto& t = w.T();
    const Font f = w.font(t.wallLabelSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    const float line = w.pt(t.wallLabelLine);
    auto lay = w.wrapped(f, text, width, line);
    if (!lay) return;
    UINT32 lines = 0;
    lay->GetLineMetrics(nullptr, 0, &lines);
    if (lines <= 2) {
        d.d2d->DrawTextLayout(D2D1::Point2F(cx - width / 2, top), lay.Get(), w.brush(w.C().label));
        return;
    }
    std::vector<DWRITE_LINE_METRICS> lm(lines);
    lay->GetLineMetrics(lm.data(), lines, &lines);
    std::wstring first = text.substr(0, lm[0].length), rest = text.substr(std::min<size_t>(text.size(), lm[0].length));
    while (!first.empty() && iswspace(first.back())) first.pop_back();
    while (!rest.empty() && iswspace(rest.front())) rest.erase(rest.begin());
    design().drawText(d.d2d, f, first, D2D1::RectF(cx - width / 2, top, cx + width / 2, top + line), w.brush(w.C().label));
    design().drawText(d.d2d, f, middleTruncate(f, rest, width), D2D1::RectF(cx - width / 2, top + line, cx + width / 2, top + line * 2),
                      w.brush(w.C().label));
}

// Плитка ленты «Обоев»
struct WallItem {
    std::wstring file;             // картинка; пусто — своя (цвет, «Добавить фото…», «+»)
    std::wstring label;            // подпись под картинкой (у обоев Windows — название темы)
    Color color{0, 0, 0, 0};       // кружок цвета
    enum class Special { None, AddPhoto, AddColor } special = Special::None;
    bool selected = false;
};

// Лента «Обоев» [M] s4, s7: картинки 108 × 70 через 117.5 (кружки цветов 48 через 58.75) от края содержимого до края
// окна — последняя обрезана окном; «Показать все» раскрывает ленту в сетку по ширине содержимого. Выбранная —
// картинка меньше на 3.5 в серой рамке
Row wallpaperStrip(const Ctx& c, std::string id, std::vector<WallItem> items, bool circles, std::function<void(size_t)> pick) {
    Row r;
    r.kind = Kind::Custom;
    r.id = id;
    r.keywords = {"обои"};
    PrefsWindow* win = c.win;
    bool labels = false;
    for (const WallItem& it : items) labels |= !it.label.empty();
    const bool expanded = g_expanded[id];
    const size_t n = items.size();
    struct Geo {
        float cw, ch, pitch, rowPitch, top, below;
    };
    auto geo = [win, circles, labels] {
        const auto& t = win->T();
        Geo g;
        g.cw = win->pt(circles ? t.wallColorSize : t.wallTileWidth);
        g.ch = win->pt(circles ? t.wallColorSize : t.wallTileHeight);
        g.pitch = win->pt(circles ? t.wallColorPitch : t.wallTilePitch);
        g.below = win->pt(labels ? t.wallLabelArea : 1);
        g.rowPitch = g.ch + (labels ? win->pt(t.wallLabelArea + t.wallRowGap) : g.pitch - g.cw);
        g.top = win->pt(t.wallTileTop);
        return g;
    };
    // Клетки (от левого верхнего угла строки): свёрнутая лента — до края окна, раскрытая — сетка в ширину содержимого
    auto cells = [win, geo, expanded, n](float width, std::vector<RectF>& out) {
        const Geo g = geo();
        const int cols = std::max(1, (int)((width + g.pitch - g.cw) / g.pitch));
        if (!expanded) {
            const float limit = width + win->pt(win->T().contentRight);
            for (size_t i = 0; i < n && (float)i * g.pitch < limit; ++i) out.push_back(RectF{(float)i * g.pitch, g.top, g.cw, g.ch});
            return;
        }
        for (size_t i = 0; i < n; ++i) out.push_back(RectF{(float)(i % cols) * g.pitch, g.top + (float)(i / cols) * g.rowPitch, g.cw, g.ch});
    };
    r.height = [geo, expanded, n](float width) {
        const Geo g = geo();
        const int cols = std::max(1, (int)((width + g.pitch - g.cw) / g.pitch));
        const size_t rows = expanded ? std::max<size_t>(1, (n + cols - 1) / cols) : 1;
        return g.top + (float)(rows - 1) * g.rowPitch + g.ch + g.below;
    };
    auto lastWidth = std::make_shared<float>(0.0f);
    r.draw = [items, circles, cells, geo, lastWidth](DrawCtx& d) {
        *lastWidth = d.rect.w;
        std::vector<RectF> cs;
        cells(d.rect.w, cs);
        PrefsWindow& w = *d.win;
        const auto& T = w.T();
        const PrefsColors& C = w.C();
        const Geo g = geo();
        for (size_t i = 0; i < cs.size() && i < items.size(); ++i) {
            const WallItem& it = items[i];
            // Края — по пикселям [M] c-00.24.43: шаг 117.5 у Mac округляется (280, 398, 515, 633, 750) — иначе каждая
            // вторая картинка с кромкой и рамкой размыта на полпикселя
            const float x0 = std::round(d.rect.x + cs[i].x), y0 = std::round(d.rect.y + cs[i].y);
            const RectF cr{x0, y0, std::round(d.rect.x + cs[i].x + cs[i].w) - x0, std::round(d.rect.y + cs[i].y + cs[i].h) - y0};
            // Кружок цвета: кольцо с зазором; плитка — рамка прямо по краю картинки (ниже)
            const float in = it.selected && circles ? w.pt(T.wallSelInset) : 0;
            const RectF ir{cr.x + in, cr.y + in, cr.w - in * 2, cr.h - in * 2};
            if (circles) {
                const D2D1_ELLIPSE e = D2D1::Ellipse(D2D1::Point2F(ir.cx(), ir.cy()), ir.w / 2, ir.h / 2);
                if (it.special == WallItem::Special::AddColor) {
                    // «+» — свой цвет [M] s4: серый кружок с плюсом
                    d.d2d->FillEllipse(e, w.brush(C.wallTileFill, 2.0f));
                    design().drawSymbol(d.d2d, "plus", D2D1::Point2F(ir.cx(), ir.cy()), w.pt(20), w.brush(C.wallAddGlyph, 2.0f));
                } else {
                    d.d2d->FillEllipse(e, w.brush(it.color));
                }
            } else if (it.special == WallItem::Special::AddPhoto) {
                // «Добавить фото…» [M] s4: серая плитка, значок фото с плюсом, подпись внутри
                w.fillRound(d.d2d, ir, w.pt(T.wallTileRadius), C.wallTileFill);
                const D2D1_POINT_2F ic = D2D1::Point2F(ir.cx() - w.pt(3), ir.y + w.pt(T.wallAddIconY));
                design().drawSymbol(d.d2d, "photo", ic, w.pt(T.wallAddIcon), w.brush(C.wallAddGlyph));
                // Плюс в кружке — с вырезом цвета плитки вокруг
                const Color under = w.windowColor(); // фон окна с оттенком обоев
                const Color fill{under.r + (C.wallTileFill.r - under.r) * C.wallTileFill.a, under.g + (C.wallTileFill.g - under.g) * C.wallTileFill.a,
                                 under.b + (C.wallTileFill.b - under.b) * C.wallTileFill.a, 1};
                const D2D1_POINT_2F bc = D2D1::Point2F(ic.x + w.pt(T.wallAddIcon * 0.55f), ic.y + w.pt(T.wallAddIcon * 0.36f));
                d.d2d->FillEllipse(D2D1::Ellipse(bc, w.pt(T.wallAddIcon * 0.4f), w.pt(T.wallAddIcon * 0.4f)), w.brush(fill));
                design().drawSymbol(d.d2d, "plus.circle.fill", bc, w.pt(T.wallAddIcon * 0.62f), w.brush(C.wallAddGlyph));
                design().drawText(d.d2d, w.font(T.wallLabelSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center), L"Добавить фото\u2026",
                                  D2D1::RectF(ir.x, ir.y + w.pt(T.wallAddTextY) - w.pt(T.wallLabelLine) / 2, ir.right(),
                                              ir.y + w.pt(T.wallAddTextY) + w.pt(T.wallLabelLine) / 2),
                                  w.brush(C.secondaryLabel));
            } else {
                drawCover(d, it.file, ir, std::max(w.pt(1), w.pt(T.wallTileRadius) - in * 0.5f));
            }
            if (it.selected) {
                const float e = w.pt(circles ? T.wallColorSelRing : T.wallSelRing);
                const Color ring = w.contentFocused() ? C.wallSelectionFocus : C.wallSelection;
                if (circles) {
                    const RectF rr{cr.x + e / 2, cr.y + e / 2, cr.w - e, cr.h - e};
                    d.d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(rr.cx(), rr.cy()), rr.w / 2, rr.h / 2), w.brush(ring), e);
                } else {
                    // [M] c-00.24.38…24.59: рамка 2 px по краю картинки (как кромка — 1 px снаружи, 1 px поверх), под ней
                    // внутрь — линия 1 px (в тёмном чёрная 75 %, в светлом белая 75 %): у Mac между рамкой и картинкой
                    // нет полосы цвета окна
                    const float rad = w.pt(T.wallTileRadius);
                    d.d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(cr), rad, rad), w.brush(ring), e);
                    const float gap = std::max(1.0f, std::round(w.pt(1)));
                    const float gi = e / 2 + gap / 2;
                    d.d2d->DrawRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(cr.x + gi, cr.y + gi, cr.right() - gi, cr.bottom() - gi), std::max(0.0f, rad - gi),
                                          std::max(0.0f, rad - gi)),
                        w.brush(C.wallSelectionGap), gap);
                }
            }
            if (!it.label.empty()) drawTileLabel(d, it.label, cr.cx(), cr.bottom() + w.pt(T.wallLabelTop), g.pitch - w.pt(4));
        }
    };
    r.mouse = [cells, pick, lastWidth](UINT msg, float x, float y) {
        if (msg != WM_LBUTTONUP || *lastWidth <= 0) return false;
        std::vector<RectF> cs;
        cells(*lastWidth, cs);
        for (size_t i = 0; i < cs.size(); ++i)
            if (cs[i].contains(x, y)) {
                pick(i);
                return true;
            }
        return false;
    };
    return r;
}

// Раздел ленты: заголовок вровень с картинками, «Показать все (N)» справа — если целиком видно не всё [M] s4, s7
Group stripGroup(const Ctx& c, std::string id, std::wstring title, std::vector<WallItem> items, bool circles, std::function<void(size_t)> pick) {
    const auto& t = c.win->T();
    size_t count = 0;
    for (const WallItem& it : items) count += it.special == WallItem::Special::None ? 1 : 0;
    const float width = t.windowWidth - t.contentLeft - t.contentRight;
    const float cw = circles ? t.wallColorSize : t.wallTileWidth, pitch = circles ? t.wallColorPitch : t.wallTilePitch;
    const size_t fit = (size_t)std::max(1.0f, std::floor((width + pitch - cw) / pitch));
    const size_t n = items.size();
    Group g = group({wallpaperStrip(c, id, std::move(items), circles, std::move(pick))}, std::move(title));
    g.plain = true;
    g.flush = true;
    g.id = id;
    if (n > fit) {
        g.titleLink = g_expanded[id] ? lang::tr(L"Показать меньше") : lang::trf(L"Показать все ({0})", {std::to_wstring(count)});
        g.titleLinkAction = [c, id] {
            g_expanded[id] = !g_expanded[id];
            c.refresh();
        };
    }
    return g;
}

// ───────────────────────────── звук ─────────────────────────────

MIDL_INTERFACE("f8679f50-850a-41cf-9c72-430f290290c8")
IPolicyConfigPrefs : public IUnknown {
public:
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR id, ERole role) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};
const CLSID kPolicyConfig = {0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};

// PKEY_AudioEndpoint_FormFactor (в SDK объявлен, определён только с INITGUID)
const PROPERTYKEY kFormFactor = {{0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 0};

struct Endpoint {
    std::wstring id, name, type;
    bool isDefault = false;
    bool disabled = false; // отключено (как «Отключить» в звуке Windows) — в списке серым, включается правым щелчком
};

std::vector<Endpoint> endpoints(EDataFlow flow, bool withDisabled = false) {
    std::vector<Endpoint> out;
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return out;
    std::wstring def;
    ComPtr<IMMDevice> d;
    if (SUCCEEDED(en->GetDefaultAudioEndpoint(flow, eConsole, &d))) {
        LPWSTR id = nullptr;
        if (SUCCEEDED(d->GetId(&id))) {
            def = id;
            CoTaskMemFree(id);
        }
    }
    ComPtr<IMMDeviceCollection> col;
    UINT n = 0;
    const DWORD mask = DEVICE_STATE_ACTIVE | (withDisabled ? DEVICE_STATE_DISABLED : 0);
    if (FAILED(en->EnumAudioEndpoints(flow, mask, &col)) || FAILED(col->GetCount(&n))) return out;
    for (UINT i = 0; i < n; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(col->Item(i, &dev))) continue;
        Endpoint e;
        LPWSTR id = nullptr;
        if (SUCCEEDED(dev->GetId(&id))) {
            e.id = id;
            CoTaskMemFree(id);
        }
        ComPtr<IPropertyStore> ps;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(ps->GetValue(PKEY_Device_DeviceDesc, &v)) && v.vt == VT_LPWSTR) e.name = v.pwszVal;
            PropVariantClear(&v);
            if (SUCCEEDED(ps->GetValue(PKEY_DeviceInterface_FriendlyName, &v)) && v.vt == VT_LPWSTR && e.name.empty()) e.name = v.pwszVal;
            PropVariantClear(&v);
            if (SUCCEEDED(ps->GetValue(kFormFactor, &v)) && v.vt == VT_UI4) {
                switch (v.ulVal) {
                case Speakers: e.type = L"Динамики"; break;
                case Headphones: e.type = L"Наушники"; break;
                case Headset: e.type = L"Гарнитура"; break;
                case Microphone: e.type = L"Микрофон"; break;
                case DigitalAudioDisplayDevice: e.type = L"HDMI / DisplayPort"; break;
                case SPDIF: e.type = L"Цифровой выход"; break;
                case LineLevel: e.type = L"Линейный"; break;
                default: e.type = flow == eRender ? L"Выход" : L"Вход";
                }
            }
            PropVariantClear(&v);
            if (SUCCEEDED(ps->GetValue(PKEY_DeviceInterface_FriendlyName, &v)) && v.vt == VT_LPWSTR) {
                const std::wstring iface = v.pwszVal;
                if (!iface.empty() && iface != e.name) e.name += L" (" + iface + L")";
            }
            PropVariantClear(&v);
        }
        e.isDefault = e.id == def;
        DWORD state = DEVICE_STATE_ACTIVE;
        dev->GetState(&state);
        e.disabled = state == DEVICE_STATE_DISABLED;
        if (e.disabled) e.type = L"Отключено";
        out.push_back(e);
    }
    return out;
}

void setDefaultEndpoint(const std::wstring& id) {
    ComPtr<IPolicyConfigPrefs> policy;
    if (SUCCEEDED(CoCreateInstance(kPolicyConfig, nullptr, CLSCTX_ALL, __uuidof(IPolicyConfigPrefs), (void**)&policy)))
        for (ERole role : {eConsole, eMultimedia, eCommunications}) policy->SetDefaultEndpoint(id.c_str(), role);
}

// Выключить или включить устройство звука — как «Отключить» / «Включить» в звуке Windows (IPolicyConfig, без прав
// администратора [M] опыт 27.10.2026: Steam Streaming Speakers 2 → 1 → 2)
void setEndpointEnabled(const std::wstring& id, bool on) {
    if (win::sandboxBlocks(std::wstring(L"звук: ") + (on ? L"включить " : L"выключить ") + id)) return;
    ComPtr<IPolicyConfigPrefs> policy;
    if (SUCCEEDED(CoCreateInstance(kPolicyConfig, nullptr, CLSCTX_ALL, __uuidof(IPolicyConfigPrefs), (void**)&policy)))
        policy->SetEndpointVisibility(id.c_str(), on ? 1 : 0);
}

ComPtr<IAudioEndpointVolume> endpointVolume(EDataFlow flow) {
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> d;
    ComPtr<IAudioEndpointVolume> v;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(flow, eConsole, &d)))
        d->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)v.GetAddressOf());
    return v;
}

ComPtr<IAudioMeterInformation> inputMeter() {
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> d;
    ComPtr<IAudioMeterInformation> m;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(eCapture, eConsole, &d)))
        d->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr, (void**)m.GetAddressOf());
    return m;
}

// Громкость сеанса «Системные звуки» (то, что macOS зовёт «Громкость уведомлений»)
ComPtr<ISimpleAudioVolume> systemSoundsVolume() {
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> d;
    ComPtr<IAudioSessionManager2> mgr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
        FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &d)) ||
        FAILED(d->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void**)mgr.GetAddressOf())))
        return nullptr;
    ComPtr<IAudioSessionEnumerator> list;
    int n = 0;
    if (FAILED(mgr->GetSessionEnumerator(&list)) || FAILED(list->GetCount(&n))) return nullptr;
    for (int i = 0; i < n; ++i) {
        ComPtr<IAudioSessionControl> s;
        ComPtr<IAudioSessionControl2> s2;
        if (FAILED(list->GetSession(i, &s)) || FAILED(s.As(&s2))) continue;
        if (s2->IsSystemSoundsSession() == S_OK) {
            ComPtr<ISimpleAudioVolume> v;
            s.As(&v);
            return v;
        }
    }
    return nullptr;
}

std::wstring g_soundTab = L"out";

// ───────────────────────────── акцент ─────────────────────────────

struct Accent {
    const char* key;
    const wchar_t* title;
    Color c;
};
// [M] s4: «Многоцветный» и 8 цветов Tahoe (синий, лиловый, розовый, красный, оранжевый, жёлтый, зелёный, графит);
// цвета — theme.json → accents (здесь — на случай, если их там нет)
Accent kAccents[] = {
    {"multicolor", L"Многоцветный", {0.0f, 0.48f, 1.0f, 1}},      {"blue", L"Синий", {0.063f, 0.431f, 0.973f, 1}},
    {"purple", L"Лиловый", {0.549f, 0.275f, 0.549f, 1}},          {"pink", L"Розовый", {0.969f, 0.329f, 0.584f, 1}},
    {"red", L"Красный", {0.859f, 0.208f, 0.216f, 1}},             {"orange", L"Оранжевый", {0.969f, 0.475f, 0.231f, 1}},
    {"yellow", L"Желтый", {0.996f, 0.761f, 0.231f, 1}},           {"green", L"Зеленый", {0.341f, 0.698f, 0.239f, 1}},
    {"graphite", L"Графит", {0.557f, 0.557f, 0.557f, 1}},
};

// Цвета кружков — из темы (theme.json → accents)
void syncAccents(const Theme& th) {
    for (Accent& a : kAccents)
        for (const AccentSwatch& s : th.accents)
            if (s.key == a.key) a.c = s.color;
}

DWORD abgr(Color c, float k = 0) {
    auto ch = [k](float v) { return (DWORD)std::clamp((int)std::lround((k >= 0 ? v + (1 - v) * k : v * (1 + k)) * 255), 0, 255); };
    return 0xFF000000u | (ch(c.b) << 16) | (ch(c.g) << 8) | ch(c.r);
}

// Акцент Windows: палитра из 8 оттенков, цвет акцента DWM и меню «Пуск»; «Многоцветный» — Windows подбирает по обоям
void setWindowsAccent(const Accent& a) {
    const wchar_t* desk = L"Control Panel\\Desktop";
    if (std::string(a.key) == "multicolor") {
        win::setRegDword(HKEY_CURRENT_USER, desk, L"AutoColorization", 1);
        win::broadcastSetting(L"ImmersiveColorSet");
        return;
    }
    win::setRegDword(HKEY_CURRENT_USER, desk, L"AutoColorization", 0);
    uint8_t palette[32];
    const float steps[8] = {0.55f, 0.38f, 0.2f, 0.0f, -0.2f, -0.38f, -0.55f, -0.7f};
    for (int i = 0; i < 8; ++i) {
        const DWORD v = abgr(a.c, steps[i]);
        palette[i * 4] = (uint8_t)(v & 0xFF);
        palette[i * 4 + 1] = (uint8_t)((v >> 8) & 0xFF);
        palette[i * 4 + 2] = (uint8_t)((v >> 16) & 0xFF);
        palette[i * 4 + 3] = 0;
    }
    const wchar_t* acc = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent";
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, acc, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(k, L"AccentPalette", 0, REG_BINARY, palette, sizeof(palette));
        RegCloseKey(k);
    }
    win::setRegDword(HKEY_CURRENT_USER, acc, L"AccentColorMenu", abgr(a.c, -0.2f));
    win::setRegDword(HKEY_CURRENT_USER, acc, L"StartColorMenu", abgr(a.c, -0.38f));
    const DWORD base = abgr(a.c);
    const DWORD argb = 0xC4000000u | ((base & 0xFF) << 16) | (base & 0xFF00) | ((base >> 16) & 0xFF);
    win::setRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", abgr(a.c, -0.2f));
    win::setRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"ColorizationColor", argb);
    win::setRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"ColorizationAfterglow", argb);
    win::broadcastSetting(L"ImmersiveColorSet");
}

// Картинка плитки «Оформление»: окно на обоях (светлое, тёмное, половинки) [M] s4
// Картинка Mac из выгрузки — каталог Assets.car пакета «Системных настроек»: @1x на 100 %, иначе @2x; тёмный вариант
// выгружен только @2x («-dark@2x»). Размер совпал с картинкой — на целых пикселях, без размытия
bool drawAsset(DrawCtx& d, const wchar_t* bundle, const std::wstring& name, bool darkVariant, RectF dst) {
    std::wstring path;
    if (darkVariant) path = appleicons::asset(bundle, name + L"-dark@2x.png");
    if (path.empty()) path = appleicons::asset(bundle, name + (d.scale > 1.01f ? L"@2x.png" : L"@1x.png"));
    if (path.empty()) path = appleicons::asset(bundle, name + L"@2x.png");
    ID2D1Bitmap* bmp = path.empty() ? nullptr : d.win->pngBitmap(path);
    if (!bmp) return false;
    const D2D1_SIZE_U px = bmp->GetPixelSize();
    if (std::fabs(dst.w - (float)px.width) < 0.5f && std::fabs(dst.h - (float)px.height) < 0.5f)
        dst = RectF{std::round(dst.x), std::round(dst.y), (float)px.width, (float)px.height};
    d.d2d->DrawBitmap(bmp, toD2D(dst), d.enabled ? 1.0f : 0.5f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
    return true;
}

void drawAppearanceTile(DrawCtx& d, int mode) {
    PrefsWindow& w = *d.win;
    const RectF r = d.rect;
    const float s = d.scale;
    // Картинка Mac (выгрузка): окна на обоях Tahoe, 67 × 44 в плитке 69 × 46 (по краю плитки у Mac — тень картинки)
    static const wchar_t* kNames[3] = {L"AppearanceAuto", L"AppearanceLight", L"AppearanceDark"};
    if (drawAsset(d, L"Appearance.appex", kNames[std::clamp(mode, 0, 2)], false, RectF{r.x + s, r.y + s, r.w - 2 * s, r.h - 2 * s})) return;
    ComPtr<ID2D1RoundedRectangleGeometry> clip;
    w.device()->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(r), 7 * s, 7 * s), &clip);
    ComPtr<ID2D1Layer> layer;
    d.d2d->CreateLayer(&layer);
    d.d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), layer.Get());
    auto half = [&](RectF part, bool dark) {
        d.d2d->PushAxisAlignedClip(toD2D(part), D2D1_ANTIALIAS_MODE_ALIASED);
        // Обои: синий градиент (тёмные — глубже)
        D2D1_GRADIENT_STOP st[2] = {{0, dark ? D2D1::ColorF(0.08f, 0.12f, 0.35f) : D2D1::ColorF(0.35f, 0.62f, 0.95f)},
                                    {1, dark ? D2D1::ColorF(0.22f, 0.10f, 0.40f) : D2D1::ColorF(0.95f, 0.75f, 0.85f)}};
        ComPtr<ID2D1GradientStopCollection> coll;
        ComPtr<ID2D1LinearGradientBrush> g;
        if (SUCCEEDED(d.d2d->CreateGradientStopCollection(st, 2, &coll)) &&
            SUCCEEDED(d.d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(r.x, r.y), D2D1::Point2F(r.right(), r.bottom())),
                                                       coll.Get(), &g)))
            d.d2d->FillRectangle(toD2D(r), g.Get());
        // Окно с полосой меню и светофором
        const RectF win{r.x + 8 * s, r.y + 8 * s, r.w - 16 * s, r.h - 12 * s};
        w.fillRound(d.d2d, win, 4 * s, dark ? Color{0.16f, 0.16f, 0.18f, 1} : Color{0.98f, 0.98f, 0.99f, 1});
        w.fillRound(d.d2d, RectF{win.x + 4 * s, win.y + 5 * s, win.w * 0.55f, 4 * s}, 2 * s, Color{0.0f, 0.48f, 1.0f, 1});
        w.fillRound(d.d2d, RectF{win.x + 4 * s, win.y + 12 * s, win.w * 0.4f, 3 * s}, 1.5f * s, dark ? Color{1, 1, 1, 0.3f} : Color{0, 0, 0, 0.18f});
        const Color dots[3] = {{1, 0.37f, 0.38f, 1}, {0.98f, 0.78f, 0.01f, 1}, {0.19f, 0.78f, 0.34f, 1}};
        for (int i = 0; i < 3; ++i)
            d.d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(win.right() - (16 - i * 4.5f) * s, win.bottom() - 6 * s), 1.6f * s, 1.6f * s),
                               w.brush(dots[i]));
        d.d2d->PopAxisAlignedClip();
    };
    if (mode == 0) {
        half(RectF{r.x, r.y, r.w / 2, r.h}, false);
        half(RectF{r.cx(), r.y, r.w / 2, r.h}, true);
    } else {
        half(r, mode == 2);
    }
    d.d2d->PopLayer();
}

// «Оформление значков и виджетов» [M] s8: значок «Погоды» в стиле плитки (выгрузка с Mac), сквиркл — во весь прямоугольник;
// стиля ещё нет в выгрузке — значок «По умолчанию», бледно
void drawIconStyleTile(DrawCtx& d) {
    static const char* kStyles[4] = {"default", "dark", "clear", "tinted"};
    // Плитки — светлые варианты, как у Mac и в тёмном оформлении
    const appleicons::Style style = appleicons::styleFrom(kStyles[std::clamp(d.index, 0, 3)], false);
    const float canvas = d.rect.w / d.win->config()->theme().dock.appleIconFraction;
    const std::wstring path = appleicons::app(L"Weather", appleicons::hasStyle(style) ? style : appleicons::Style::Default, (int)std::ceil(canvas));
    ID2D1Bitmap* bmp = path.empty() ? nullptr : d.win->pngBitmap(path);
    if (!bmp) return;
    const RectF dst{d.rect.cx() - canvas * 0.5f, d.rect.cy() - canvas * 0.5f, canvas, canvas};
    d.d2d->DrawBitmap(bmp, toD2D(dst), d.enabled ? 1.0f : 0.35f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
}

// «Liquid Glass»: прозрачное / однотонное — капсула на обоях
void drawGlassTile(DrawCtx& d, bool tinted) {
    PrefsWindow& w = *d.win;
    const RectF r = d.rect;
    const float s = d.scale;
    // Картинка Mac (выгрузка), в тёмном оформлении — её тёмный вариант
    if (drawAsset(d, L"Appearance.appex", tinted ? L"GlassTinted" : L"GlassClear", w.config()->isDark(),
                  RectF{r.x + s, r.y + s, r.w - 2 * s, r.h - 2 * s}))
        return;
    D2D1_GRADIENT_STOP st[2] = {{0, D2D1::ColorF(0.95f, 0.78f, 0.45f)}, {1, D2D1::ColorF(0.3f, 0.55f, 0.95f)}};
    ComPtr<ID2D1GradientStopCollection> coll;
    ComPtr<ID2D1LinearGradientBrush> g;
    if (SUCCEEDED(d.d2d->CreateGradientStopCollection(st, 2, &coll)) &&
        SUCCEEDED(d.d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(r.x, r.y), D2D1::Point2F(r.right(), r.bottom())),
                                                   coll.Get(), &g))) {
        ComPtr<ID2D1RoundedRectangleGeometry> geo;
        w.device()->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(r), 7 * s, 7 * s), &geo);
        d.d2d->FillGeometry(geo.Get(), g.Get());
    }
    const RectF pill{r.x + 10 * s, r.cy() - 9 * s, r.w - 20 * s, 18 * s};
    w.fillRound(d.d2d, pill, 9 * s, tinted ? Color{0.96f, 0.96f, 0.97f, 0.92f} : Color{1, 1, 1, 0.45f});
    d.d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(pill), 9 * s, 9 * s), w.brush(Color{1, 1, 1, 0.8f}), 1 * s);
}

// Значки программ этого ПК с их Mac-версий (platform/MacIcons). У Mac такого нет — там у каждой программы свой значок;
// здесь — скрипт для Mac со списком программ этого ПК и приём его архива (TahoeIcons4.zip). Архив распаковывается в фоне:
// окно не ждёт
struct MacImport {
    std::mutex m;
    bool running = false, done = false;
    int added = 0;
    std::wstring error;
};
// Не разрушается при выходе: фоновый поток может ещё работать, когда программа закрывается
MacImport& g_macImport = *new MacImport;

void importMacIcons(const Ctx& c, const std::wstring& zip) {
    {
        std::lock_guard<std::mutex> l(g_macImport.m);
        if (g_macImport.running) return;
        g_macImport.running = true;
        g_macImport.done = false;
    }
    std::thread([c, zip] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::wstring error;
        const int n = macicons::importArchive(zip, &error);
        if (n > 0) {
            appleicons::load(c.app->configDir_); // новые значки — и в этом окне,
            c.shell("{\"cmd\":\"reload\"}");     // и в Dock, Spotlight, меню
        }
        CoUninitialize();
        {
            std::lock_guard<std::mutex> l(g_macImport.m);
            g_macImport.running = false;
            g_macImport.done = true;
            g_macImport.added = n;
            g_macImport.error = error;
        }
        PostMessageW(FindWindowW(L"TahoeShell.SettingsApp", nullptr), WM_APP_RADIO, 0, 0); // страница перестроится с итогом
    }).detach();
    c.refresh();
}

std::vector<Row> macIconRows(const Ctx& c) {
    const int extra = appleicons::extraApps();
    Row script = button("appearance.macIcons", L"Значки программ этого ПК", L"Скрипт для Mac…", [c] {
        if (win::sandboxBlocks(L"файл: скрипт значков для Mac в «Загрузках»")) return;
        const std::vector<macicons::WantedApp> apps = macicons::wantedApps(true);
        if (apps.empty()) {
            c.alert(L"У всех программ уже есть значки Apple", L"Новые программы попадут в скрипт, когда появятся в Dock или в меню «Пуск».",
                    {{L"OK", {}, true, true}});
            return;
        }
        const std::wstring path = macicons::writeMacScript(c.app->configDir_, apps);
        if (path.empty()) {
            c.alert(L"Не удалось сохранить скрипт", L"Папка «Загрузки» недоступна для записи.", {{L"OK", {}, true, true}});
            return;
        }
        revealInExplorer(path);
        c.alert(L"Скрипт для Mac готов",
                lang::trf(L"В «Загрузках» — export-app-icons.js ({0}). Положите его на Mac в «Загрузки» и выполните в Терминале:\n\n"
                          L"osascript -l JavaScript ~/Downloads/export-app-icons.js\n\nГотовый TahoeIcons4.zip добавьте здесь кнопкой «Добавить…».",
                          {lang::plural((long long)apps.size(), L"программа", L"программы", L"программ", L"app", L"apps")}),
                {{L"Готово", {}, true, true}});
    });
    script.desc = L"Для программ, которых нет на вашем Mac: скрипт скачает их Mac-версии из каталога Homebrew, снимет значки и удалит "
                  L"скачанное — на Mac ничего не устанавливается.";
    script.keywords = {"значки", "иконки", "mac", "homebrew", "discord", "steam", "icons"};
    std::lock_guard<std::mutex> l(g_macImport.m);
    if (g_macImport.running) {
        Row busy = info("appearance.macIconsZip", L"Архив с Mac", L"Добавляются значки…");
        busy.spinner = true;
        return {script, busy};
    }
    Row zip = button("appearance.macIconsZip", L"Архив с Mac", L"Добавить…", [c] {
        if (win::sandboxBlocks(L"диалог: архив значков с Mac")) return;
        ComPtr<IFileOpenDialog> dlg;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg)))) return;
        const std::wstring kind = lang::tr(L"Архив значков с Mac");
        COMDLG_FILTERSPEC spec[] = {{kind.c_str(), L"*.zip"}};
        dlg->SetFileTypes(1, spec);
        dlg->SetTitle(lang::tr(L"Выберите TahoeIcons4.zip").c_str());
        ComPtr<IShellItem> it;
        LPWSTR path = nullptr;
        if (SUCCEEDED(dlg->Show(c.win->hwnd())) && SUCCEEDED(dlg->GetResult(&it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            importMacIcons(c, path);
            CoTaskMemFree(path);
        }
    });
    if (g_macImport.done && g_macImport.added < 0) zip.desc = lang::trf(L"Не удалось добавить: {0}.", {lang::tr(g_macImport.error)});
    else if (g_macImport.done) zip.desc = lang::trf(L"Добавлено: {0}.", {lang::plural(g_macImport.added, L"программа", L"программы", L"программ", L"app", L"apps")});
    else if (extra > 0) zip.desc = lang::trf(L"Значки с Mac-версий: {0}.", {lang::plural(extra, L"программа", L"программы", L"программ", L"app", L"apps")});
    else zip.desc = L"TahoeIcons4.zip — его делает скрипт для Mac.";
    return {script, zip};
}

// Значки из App Store и список программ, получивших значок Apple (выключить неудачный — вернётся значок Windows)
std::vector<Row> appStoreRows(const Ctx& c) {
    std::vector<Row> rows;
    Row store = toggle("appearance.appStoreIcons", L"Значки из App Store", [c] { return c.theme().appStoreIcons; },
                       [c](bool on) { c.setUser("theme.appStoreIcons", Json(on)); },
                       L"Для программ без Mac-версии — значок из Mac App Store, если там есть программа с тем же названием и издателем. "
                       L"Названия программ отправляются в поиск App Store.");
    // Описание и «Найдено: …» переводятся по отдельности: склеенной строки в таблице перевода нет
    if (const int n = appleicons::appStoreApps(); n > 0 && c.theme().appStoreIcons)
        store.desc = lang::tr(store.desc) + L" " + lang::trf(L"Найдено: {0}.", {lang::plural(n, L"программа", L"программы", L"программ", L"app", L"apps")});
    store.keywords = {"app store", "значки", "иконки", "icons"};
    rows.push_back(store);
    if (const size_t n = macicons::extraList().size())
        rows.push_back(nav("appearance.appIcons", L"Программы со значками Apple", {}, "appearance/appicons", std::to_wstring(n)));
    return rows;
}

} // namespace

void registerMediaPanes(Registry& r) {
    // ───────────── Дисплеи [M] s4, s7 ─────────────
    r.page("displays", [](const Ctx& c) {
        Page p;
        p.title = L"Дисплеи";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:display";
        const std::vector<MonitorInfo> mons = enumerateMonitors();
        MonitorInfo sel = mons.empty() ? MonitorInfo{} : mons.front();
        for (const MonitorInfo& m : mons) {
            if (g_display.empty() && m.primary) sel = m;
            if (m.device == g_display) sel = m;
        }
        // Полоса с мониторами и обоями на них (как расставлены) — клик выбирает монитор
        {
            Row band;
            band.kind = Kind::Custom;
            band.id = "displays.band";
            band.wide = true;
            const std::wstring wall = currentWallpaper();
            const COLORREF back = desktopColor();
            const float s = c.win->scale();
            band.height = [s](float) { return 196 * s; };
            // Раскладка мониторов в полосе (px от левого верхнего угла полосы) — общая для рисования и щелчка
            struct Placed {
                MonitorInfo m;
                RectF r; // экран монитора (без рамки)
            };
            auto place = [mons](float width, float s, float* scaleOut = nullptr) {
                std::vector<Placed> out;
                if (mons.empty()) return out;
                RECT all = mons.front().rect;
                for (const MonitorInfo& m : mons) UnionRect(&all, &all, &m.rect);
                const float aw = (float)(all.right - all.left), ah = (float)(all.bottom - all.top);
                // [≈] как «Дисплеи» Mac: мониторы — с промежутком между рамками, самый высокий — до 128 pt. Промежуток шире обводки
                // выбранного (5 pt за экраном с каждой стороны): обводка не упирается в рамку соседа
                const float maxH = 128 * s, gap = 18 * s;
                const float k = std::min((width - 96 * s) / aw, maxH / ah) * (mons.size() == 1 ? 0.62f : 1.0f);
                const float ox = width / 2 - aw * k / 2, oy = 18 * s + (maxH - ah * k) / 2;
                if (scaleOut) *scaleOut = k;
                for (const MonitorInfo& m : mons) {
                    RectF r{ox + (m.rect.left - all.left) * k, oy + (m.rect.top - all.top) * k, (m.rect.right - m.rect.left) * k,
                            (m.rect.bottom - m.rect.top) * k};
                    // Промежуток там, где монитор касается соседа (у одиночного — нет)
                    if (mons.size() > 1) r = RectF{r.x + gap / 2, r.y + gap / 2, r.w - gap, r.h - gap};
                    out.push_back({m, r});
                }
                return out;
            };
            auto rowWidth = std::make_shared<float>(0.0f);
            // Перетаскивание монитора [M] «Дисплеи» Mac: какой (номер в mons), откуда взяли, сдвиг (px полосы)
            struct ArrangeDrag {
                int index = -1;
                float x0 = 0, y0 = 0, dx = 0, dy = 0;
                bool moved = false;
            };
            auto drag = std::make_shared<ArrangeDrag>();
            band.draw = [mons, sel, wall, back, place, rowWidth, drag](DrawCtx& d) {
                PrefsWindow& w = *d.win;
                const float s = d.scale;
                *rowWidth = d.rect.w;
                d.d2d->FillRectangle(toD2D(d.rect), w.brush(w.C().groupBackground, 1.4f));
                d.d2d->FillRectangle(D2D1::RectF(d.rect.x, d.rect.bottom() - std::max(1.0f, s), d.rect.right(), d.rect.bottom()), w.brush(w.C().groupSeparator, 3.0f));
                ID2D1Bitmap* bmp = w.imageFor(wall);
                if (!bmp && !wall.empty()) w.requestImage(wall);
                std::vector<Placed> placed = place(d.rect.w, s);
                // Перетаскиваемый — поверх остальных и там, куда его ведут
                if (drag->index >= 0 && drag->index < (int)placed.size()) {
                    Placed moving = placed[(size_t)drag->index];
                    moving.r.x += drag->dx;
                    moving.r.y += drag->dy;
                    placed.erase(placed.begin() + drag->index);
                    placed.push_back(moving);
                }
                for (const Placed& pl : placed) {
                    const RectF mr{d.rect.x + pl.r.x, d.rect.y + pl.r.y, pl.r.w, pl.r.h};
                    // Рамка монитора, экран — обои
                    w.fillRound(d.d2d, RectF{mr.x - 3 * s, mr.y - 3 * s, mr.w + 6 * s, mr.h + 6 * s}, 5 * s, Color{0.12f, 0.12f, 0.13f, 1});
                    if (bmp) d.d2d->DrawBitmap(bmp, toD2D(mr), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    else d.d2d->FillRectangle(toD2D(mr), w.brush(colorOf(back))); // сплошной цвет рабочего стола
                    if (pl.m.device == sel.device && placed.size() > 1)
                        d.d2d->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(mr.x - 5 * s, mr.y - 5 * s, mr.right() + 5 * s, mr.bottom() + 5 * s), 7 * s, 7 * s),
                                                    w.brush(w.C().checkOn), 2.5f * s);
                    w.fillRound(d.d2d, RectF{mr.cx() - mr.w * 0.12f, mr.bottom() + 5 * s, mr.w * 0.24f, 3.5f * s}, 1.75f * s, Color{0.55f, 0.55f, 0.57f, 1});
                    // Подпись под монитором — шире узкого (вертикального) монитора можно; на одной высоте с подписью соседа —
                    // до середины между ними (длинная — многоточием), не наползает
                    std::wstring name = displayName(pl.m);
                    if (const size_t b = name.find(L'('); b != std::wstring::npos && b > 0 && name[b - 1] != L' ') name.insert(b, L" ");
                    const float half = std::max(mr.w / 2 + 4 * s, 90 * s);
                    float lx0 = mr.cx() - half, lx1 = mr.cx() + half;
                    for (const Placed& o : placed) {
                        if (o.m.device == pl.m.device || std::abs(o.r.bottom() - pl.r.bottom()) > 20 * s) continue;
                        const float ocx = d.rect.x + o.r.cx();
                        if (ocx < mr.cx()) lx0 = std::max(lx0, (ocx + mr.cx()) / 2);
                        else lx1 = std::min(lx1, (ocx + mr.cx()) / 2);
                    }
                    design().drawText(d.d2d, w.font(12, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center), name,
                                      D2D1::RectF(lx0, mr.bottom() + 14 * s, lx1, mr.bottom() + 31 * s), w.brush(w.C().label));
                }
            };
            PrefsWindow* win = c.win;
            band.mouse = [mons, c, place, rowWidth, win, drag](UINT msg, float x, float y) {
                if (mons.size() < 2 || *rowWidth <= 0) return false;
                const float s = win->scale();
                float k = 1;
                const std::vector<Placed> placed = place(*rowWidth, s, &k);
                switch (msg) {
                case WM_LBUTTONDOWN:
                    // Нажали на монитор (с рамкой и подписью) — его можно вести
                    for (size_t i = 0; i < placed.size(); ++i) {
                        const RectF& r = placed[i].r;
                        if (x >= r.x - 6 * s && x <= r.right() + 6 * s && y >= r.y - 6 * s && y <= r.bottom() + 32 * s) {
                            *drag = ArrangeDrag{(int)i, x, y, 0, 0, false};
                            return true;
                        }
                    }
                    return false;
                case WM_MOUSEMOVE:
                    if (drag->index < 0) return false;
                    drag->dx = x - drag->x0;
                    drag->dy = y - drag->y0;
                    drag->moved |= std::hypot(drag->dx, drag->dy) > 3 * s;
                    return true;
                case WM_LBUTTONUP: {
                    if (drag->index < 0) return false;
                    const ArrangeDrag dr = *drag;
                    *drag = ArrangeDrag{};
                    if (!dr.moved) { // щелчок — выбрать монитор
                        g_display = mons[(size_t)dr.index].device;
                        c.refresh();
                        return true;
                    }
                    arrangeDisplay(mons, (size_t)dr.index, dr.dx / k, dr.dy / k, 20 * s / k);
                    return true;
                }
                }
                return false;
            };
            Group g = group({band});
            g.plain = true;
            g.bleed = true; // [M] s4: полоса во всю ширину колонки
            g.id = "displays.band";
            p.groups.push_back(g);
        }
        // Разрешения: список с выбором, «Показать все разрешения» [M] s4
        const DEVMODEW cur = currentMode(sel.device);
        const std::vector<Mode> modes = displayModes(sel.device);
        DWORD maxW = 0, maxH = 0;
        for (const Mode& m : modes)
            if (m.w * m.h > maxW * maxH) {
                maxW = m.w;
                maxH = m.h;
            }
        std::vector<Option> res;
        std::set<std::pair<DWORD, DWORD>> seen;
        std::vector<Mode> sorted = modes;
        std::sort(sorted.begin(), sorted.end(), [](const Mode& a, const Mode& b) { return a.w * a.h > b.w * b.h; });
        for (const Mode& m : sorted) {
            if (!seen.insert({m.w, m.h}).second) continue;
            const bool sameAspect = maxH && std::abs((double)m.w / m.h - (double)maxW / maxH) < 0.02;
            if (!g_allModes && (!sameAspect || res.size() >= 4)) continue;
            Option o = opt(std::to_string(m.w) + "x" + std::to_string(m.h),
                           std::to_wstring(m.w) + L" × " + std::to_wstring(m.h) + (m.w == maxW && m.h == maxH ? L" " + lang::tr(L"(по умолчанию)") : std::wstring()));
            res.push_back(o);
        }
        Row list;
        list.kind = Kind::List;
        list.id = "displays.resolution";
        list.options = res;
        list.keywords = {"разрешение", "resolution"};
        const std::string curKey = std::to_string(cur.dmPelsWidth) + "x" + std::to_string(cur.dmPelsHeight);
        list.choice = [curKey] { return curKey; };
        const std::wstring dev = sel.device;
        list.choose = [c, dev, cur, modes](const std::string& key) {
            DEVMODEW next = cur;
            next.dmPelsWidth = (DWORD)std::stoul(key.substr(0, key.find('x')));
            next.dmPelsHeight = (DWORD)std::stoul(key.substr(key.find('x') + 1));
            next.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
            // Частота — явно: без DM_DISPLAYFREQUENCY её выбирал драйвер, часто 60 Гц (монитор 240 Гц после смены
            // разрешения работал на 60). Нынешняя, если она есть у нового разрешения, иначе — наибольшая у него
            bool keep = false;
            DWORD best = 0;
            for (const Mode& m : modes)
                if (m.w == next.dmPelsWidth && m.h == next.dmPelsHeight) {
                    keep |= m.hz == cur.dmDisplayFrequency;
                    best = std::max(best, m.hz);
                }
            const DWORD hz = keep ? cur.dmDisplayFrequency : best;
            if (hz) {
                next.dmDisplayFrequency = hz;
                next.dmFields |= DM_DISPLAYFREQUENCY;
            }
            if (next.dmPelsWidth != cur.dmPelsWidth || next.dmPelsHeight != cur.dmPelsHeight) applyMode(c, dev, next);
        };
        // [M] s8 (кадры 11790…12240): под списком — «Показать все разрешения» и сноска — всегда, и при выключенном. У Mac
        // «…может влиять на производительность» (масштаб HiDPI); у Windows разрешение не по умолчанию теряет в чёткости
        std::vector<Row> resRows{list, toggle("displays.all", L"Показать все разрешения", [] { return g_allModes; }, [c](bool on) {
                                     g_allModes = on;
                                     c.refresh();
                                 })};
        resRows.push_back(text("displays.allNote", L"Масштабированное разрешение может влиять на чёткость изображения."));
        p.groups.push_back(group(resRows));
        // [M] s4, s8: «Яркость» и остальное — одной группой
        std::vector<Row> monRows;
        // Частота обновления текущего разрешения
        {
            std::vector<Option> rates;
            std::set<DWORD> hz;
            for (const Mode& m : modes)
                if (m.w == cur.dmPelsWidth && m.h == cur.dmPelsHeight && hz.insert(m.hz).second) rates.push_back(opt(std::to_string(m.hz), lang::trf(L"{0} Гц", {std::to_wstring(m.hz)})));
            std::sort(rates.begin(), rates.end(), [](const Option& a, const Option& b) { return std::stoul(a.key) > std::stoul(b.key); });
            monRows.push_back(popup("displays.refresh", L"Частота обновления", rates, [cur] { return std::to_string(cur.dmDisplayFrequency); },
                                    [c, dev, cur](const std::string& v) {
                                        DEVMODEW next = cur;
                                        next.dmDisplayFrequency = (DWORD)std::stoul(v);
                                        next.dmFields = DM_DISPLAYFREQUENCY;
                                        if (next.dmDisplayFrequency != cur.dmDisplayFrequency) applyMode(c, dev, next);
                                    }));
        }
        // Яркость (DDC/CI): ползунок с солнцами [M] s4
        {
            BrightnessService& br = c.brightness();
            if (br.supported()) {
                Row b0 = slider("displays.brightness", L"Яркость", 0, 1, [&br] { return (double)br.brightness(); },
                                [&br](double v, bool) { br.setBrightness((float)v); });
                b0.minIcon = "sun.min.fill";
                b0.maxIcon = "sun.max.fill";
                b0.keywords = {"яркость", "brightness"};
                monRows.insert(monRows.begin(), b0);
            }
        }
        // Ориентация и масштаб
        {
            const DWORD orient = cur.dmDisplayOrientation;
            UINT dx = 96, dy = 96;
            GetDpiForMonitor(sel.handle, MDT_EFFECTIVE_DPI, &dx, &dy);
            Row scale = info("displays.scale", L"Масштаб", lang::percent(dx * 100 / 96));
            scale.info = true;
            scale.infoAction = [c] {
                c.alert(L"Масштаб", L"У Windows нет открытого способа менять масштаб из других программ — это делается в «Параметрах Windows».",
                        {{L"Открыть в Параметрах Windows…", [c] { c.openWindows(L"ms-settings:display"); }}, {L"OK", {}, true, true}});
            };
            monRows.push_back(popup("displays.rotation", L"Поворот",
                                            {opt("0", L"Стандартный"), opt("1", L"90°"), opt("2", L"180°"), opt("3", L"270°")},
                                            [orient] { return std::to_string(orient); },
                                            [c, dev, cur](const std::string& v) {
                                                DEVMODEW next = cur;
                                                const DWORD o = (DWORD)std::stoul(v);
                                                if (((o & 1) != (cur.dmDisplayOrientation & 1))) std::swap(next.dmPelsWidth, next.dmPelsHeight);
                                                next.dmDisplayOrientation = o;
                                                next.dmFields = DM_DISPLAYORIENTATION | DM_PELSWIDTH | DM_PELSHEIGHT;
                                                // Поворот — тот же режим: частота прежняя (без неё драйвер ставил свою, часто 60 Гц);
                                                // 0 и 1 — «по умолчанию у оборудования», их не передаём
                                                if (cur.dmDisplayFrequency > 1) next.dmFields |= DM_DISPLAYFREQUENCY;
                                                if (o != cur.dmDisplayOrientation) applyMode(c, dev, next);
                                            }));
            monRows.push_back(scale);
        }
        p.groups.push_back(group(monRows));
        // Цветовой профиль [M] s8 кадр 11940: кнопка выбора с профилем монитора и «Настроить…» внизу меню. У Windows профиль
        // монитора — в «Управлении цветом»: показываем его, «Настроить…» открывает его (у Mac — «Настройка ColorSync»)
        {
            const std::wstring prof = displayProfileName(dev);
            Row profile = popup("displays.profile", L"Цветовой профиль",
                                {opt("current", prof.empty() ? L"sRGB (по умолчанию)" : prof), opt("configure", L"Настроить\u2026")},
                                [] { return std::string("current"); }, [c](const std::string& v) {
                                    if (v == "configure") c.open(L"colorcpl.exe");
                                });
            profile.keywords = {"цвет", "профиль", "icc", "калибровка"};
            p.groups.push_back(group({profile}));
        }
        p.buttons.push_back(footer(L"Дополнительно…", [c] { c.openWindows(L"ms-settings:display-advanced"); }));
        p.buttons.push_back(footer(L"Ночной свет…", [c] { c.openWindows(L"ms-settings:nightlight"); }));
        return p;
    });

    // ───────────── Обои [M] s4, s7 ─────────────
    r.page("wallpaper", [](const Ctx& c) {
        Page p;
        p.title = L"Обои";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:personalization-background";
        const auto& t = c.win->T();
        const bool solid = solidColorDesktop();
        const std::wstring cur = solid ? std::wstring{} : currentWallpaper();
        const std::wstring curLow = toLower(cur);
        const COLORREF back = desktopColor();
        // Шапка [M] s4: превью слева, справа — название и размещение, под ними «Заставка…»; не прокручивается
        {
            Row name;
            if (solid) {
                name.kind = Kind::Info;
                name.id = "wallpaper.name";
                name.title = L"Сплошной цвет";
            } else {
                // Название — до кнопки выбора (длинное имя файла — с многоточием в середине)
                const float room = t.windowWidth - t.sidebarInset - t.sidebarWidth - t.heroInset * 2 - t.heroPreviewWidth - t.heroGap - 190;
                name = popup("wallpaper.fit", middleTruncate(c.win->font(t.textSize), wallpaperName(cur), c.win->pt(room)),
                             // Подписи — как у Mac ([M] PNG c-00.24.43: «Во весь экран»; остальные [≈] по macOS) и в его
                             // порядке; «На все мониторы» — только у Windows (одна картинка на несколько экранов)
                             {opt("4", L"Во весь экран"), opt("3", L"По размеру экрана"), opt("2", L"Растянуть на весь экран"),
                              opt("0", L"По центру"), opt("1", L"Мозаикой"), opt("5", L"На все мониторы")},
                             [] {
                                 ComPtr<IDesktopWallpaper> dw;
                                 DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
                                 if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw)))) dw->GetPosition(&pos);
                                 return std::to_string((int)pos);
                             },
                             [](const std::string& v) {
                                 ComPtr<IDesktopWallpaper> dw;
                                 if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw))))
                                     dw->SetPosition((DESKTOP_WALLPAPER_POSITION)std::stoi(v));
                             });
                name.keywords = {"размещение", "заполнение", "растянуть"};
            }
            Group hero = group({name});
            hero.id = "wall.hero";
            hero.leadingWidth = t.heroPreviewWidth;
            hero.leadingHeight = t.heroPreviewHeight;
            // Размещение и подлинный размер картинки — для превью «экрана» (как у Mac)
            int fitPos = DWPOS_FILL;
            if (!solid) {
                ComPtr<IDesktopWallpaper> dw;
                DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
                if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw))) && SUCCEEDED(dw->GetPosition(&pos)))
                    fitPos = (int)pos;
            }
            const SIZE curPx = solid ? SIZE{0, 0} : imagePixelSize(cur);
            hero.leadingDraw = [cur, solid, back, fitPos, curPx](DrawCtx& d) {
                PrefsWindow& w = *d.win;
                if (solid) w.fillRound(d.d2d, d.rect, w.pt(w.T().heroPreviewRadius), colorOf(back));
                else drawScreenPreview(d, cur, curPx, fitPos, back, d.rect, w.pt(w.T().heroPreviewRadius));
            };
            p.groups.push_back(std::move(hero));
            Row buttons;
            buttons.kind = Kind::Buttons;
            buttons.id = "wallpaper.buttons";
            buttons.options = {opt("saver", L"Заставка\u2026")};
            buttons.choose = [c](const std::string&) { c.navigate("wallpaper/saver"); };
            Group bg = group({buttons});
            bg.plain = true;
            p.groups.push_back(std::move(bg));
            p.pinned = 2;
        }
        auto pickFile = [c](std::vector<std::wstring> files) {
            return [c, files](size_t i) {
                if (i < files.size()) setWallpaper(files[i]);
                c.refresh();
            };
        };
        auto item = [&curLow](const std::wstring& f, std::wstring label = {}) {
            WallItem it;
            it.file = f;
            it.label = std::move(label);
            it.selected = !curLow.empty() && toLower(f) == curLow;
            return it;
        };
        // Обои Windows — картинки её тем (как «Динамические обои» Mac), подписи — названия тем; сначала «Windows»
        {
            wchar_t windir[MAX_PATH];
            GetWindowsDirectoryW(windir, MAX_PATH);
            std::vector<std::wstring> files = imagesIn(std::wstring(windir) + L"\\Web\\Wallpaper", true, 40);
            std::stable_partition(files.begin(), files.end(),
                                  [](const std::wstring& f) { return toLower(f).find(L"\\wallpaper\\windows\\") != std::wstring::npos; });
            std::vector<WallItem> items;
            for (const std::wstring& f : files) {
                std::wstring label = themeName(f);
                if (label.empty()) {
                    const std::wstring folder = f.substr(0, f.find_last_of(L'\\'));
                    label = folder.substr(folder.find_last_of(L'\\') + 1);
                }
                items.push_back(item(f, label));
            }
            if (!items.empty()) p.groups.push_back(stripGroup(c, "wall.windows", L"Обои Windows", std::move(items), false, pickFile(files)));
        }
        // Ваши фото — недавние обои Windows; первая плитка — «Добавить фото…» [M] s4
        {
            std::vector<std::wstring> files;
            for (int i = 0; i < 5; ++i) {
                const std::wstring h = win::regString(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Wallpapers",
                                                      (L"BackgroundHistoryPath" + std::to_wstring(i)).c_str());
                if (!h.empty() && GetFileAttributesW(h.c_str()) != INVALID_FILE_ATTRIBUTES) files.push_back(h);
            }
            std::vector<WallItem> items;
            WallItem add;
            add.special = WallItem::Special::AddPhoto;
            items.push_back(add);
            for (const std::wstring& f : files) items.push_back(item(f));
            auto pick = [c, files](size_t i) {
                if (i == 0) {
                    ComPtr<IFileOpenDialog> dlg;
                    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg)))) {
                        const std::wstring images = lang::tr(L"Изображения");
                        COMDLG_FILTERSPEC spec[] = {{images.c_str(), L"*.jpg;*.jpeg;*.png;*.bmp;*.webp"}};
                        dlg->SetFileTypes(1, spec);
                        dlg->SetTitle(lang::tr(L"Выберите фото для обоев").c_str());
                        if (SUCCEEDED(dlg->Show(c.win->hwnd()))) {
                            ComPtr<IShellItem> it;
                            LPWSTR path = nullptr;
                            if (SUCCEEDED(dlg->GetResult(&it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                                setWallpaper(path);
                                CoTaskMemFree(path);
                            }
                        }
                    }
                } else if (i - 1 < files.size()) {
                    setWallpaper(files[i - 1]);
                }
                c.refresh();
            };
            p.groups.push_back(stripGroup(c, "wall.recent", L"Ваши фото", std::move(items), false, pick));
        }
        // Цвета [M] s4 — сплошной цвет рабочего стола; «+» — свой цвет (выбор цвета Windows — как палитра цветов Mac)
        {
            static const COLORREF colors[] = {RGB(0, 0, 0), RGB(98, 95, 158), RGB(22, 158, 199), RGB(219, 92, 104), RGB(64, 92, 213),
                                              RGB(246, 207, 193), RGB(240, 218, 191), RGB(196, 142, 72), RGB(70, 70, 72), RGB(28, 120, 70)};
            std::vector<WallItem> items;
            WallItem add;
            add.special = WallItem::Special::AddColor;
            items.push_back(add);
            for (COLORREF col : colors) {
                WallItem it;
                it.color = colorOf(col);
                it.selected = solid && back == col;
                items.push_back(it);
            }
            auto pick = [c, back](size_t i) {
                if (i == 0) {
                    static COLORREF custom[16] = {};
                    CHOOSECOLORW cc{};
                    cc.lStructSize = sizeof(cc);
                    cc.hwndOwner = c.win->hwnd();
                    cc.rgbResult = back;
                    cc.lpCustColors = custom;
                    cc.Flags = CC_FULLOPEN | CC_RGBINIT;
                    if (ChooseColorW(&cc)) setSolidColor(cc.rgbResult);
                } else if (i - 1 < std::size(colors)) {
                    setSolidColor(colors[i - 1]);
                }
                c.refresh();
            };
            p.groups.push_back(stripGroup(c, "wall.colors", L"Цвета", std::move(items), true, pick));
        }
        // Папка «Изображения» — как папки в «Обоях» Mac: значок папки перед названием, без подписей [M] s4
        {
            wchar_t pics[MAX_PATH];
            if (SHGetFolderPathW(nullptr, CSIDL_MYPICTURES, nullptr, 0, pics) == S_OK) {
                std::vector<std::wstring> files = imagesIn(pics, false, 30);
                std::vector<WallItem> items;
                for (const std::wstring& f : files) items.push_back(item(f));
                if (!items.empty()) {
                    Group g = stripGroup(c, "wall.pictures", L"Изображения", std::move(items), false, pickFile(files));
                    g.titleSymbol = "folder";
                    p.groups.push_back(std::move(g));
                }
            }
        }
        return p;
    });

    // Заставка (Screen Saver) — из «Обоев» и «Экрана блокировки»
    r.page("wallpaper/saver", [](const Ctx& c) {
        Page p;
        p.title = L"Заставка";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:lockscreen";
        wchar_t sys32[MAX_PATH];
        GetSystemDirectoryW(sys32, MAX_PATH);
        std::vector<Option> savers{opt("", L"Нет")};
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW((std::wstring(sys32) + L"\\*.scr").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                const std::wstring path = std::wstring(sys32) + L"\\" + fd.cFileName;
                std::wstring name = fd.cFileName;
                // Название заставки — строка 1 её ресурсов
                if (HMODULE m = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)) {
                    wchar_t buf[256] = {};
                    if (LoadStringW(m, 1, buf, 256) > 0) name = buf;
                    FreeLibrary(m);
                }
                savers.push_back(opt(narrow(toLower(path)), name));
            } while (FindNextFileW(f, &fd));
            FindClose(f);
        }
        const std::wstring cur = toLower(win::regString(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"SCRNSAVE.EXE"));
        Row list;
        list.kind = Kind::List;
        list.id = "saver.list";
        list.options = savers;
        list.choice = [cur] { return narrow(cur); };
        list.choose = [](const std::string& key) {
            if (key.empty()) {
                HKEY k = nullptr;
                if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
                    RegDeleteValueW(k, L"SCRNSAVE.EXE");
                    RegCloseKey(k);
                }
                win::setSpi(SPI_SETSCREENSAVEACTIVE, FALSE);
            } else {
                win::setRegString(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"SCRNSAVE.EXE", widen(key));
                win::setSpi(SPI_SETSCREENSAVEACTIVE, TRUE);
            }
        };
        p.groups.push_back(group({list}));
        {
            std::vector<Option> to;
            for (int m : {1, 2, 3, 5, 10, 15, 20, 30}) to.push_back(opt(std::to_string(m * 60), forCount(m, L"минута", L"минуты", L"минут", L"minute", L"minutes")));
            to.push_back(opt("3600", L"1 час"));
            to.push_back(opt("0", L"Никогда", true));
            Row when = popup("lock.saver", L"Запускать заставку при бездействии", to,
                             [] {
                                 if (!win::screenSaverActive()) return std::string("0");
                                 const UINT t = win::screenSaverTimeout();
                                 UINT best = 60;
                                 for (UINT s : {60u, 120u, 180u, 300u, 600u, 900u, 1200u, 1800u, 3600u})
                                     if ((t > s ? t - s : s - t) < (t > best ? t - best : best - t)) best = s;
                                 return std::to_string(best);
                             },
                             [c](const std::string& v) {
                                 win::setScreenSaver((UINT)std::stoul(v));
                                 c.refresh();
                             });
            p.groups.push_back(group({when}));
        }
        if (!cur.empty()) {
            p.buttons.push_back(footer(L"Параметры…", [c, cur] { c.open(cur, L"/c"); }));
            p.buttons.push_back(footer(L"Просмотр", [c, cur] { c.open(cur, L"/s"); }));
        }
        return p;
    }, "wallpaper");

    // ───────────── Оформление [M] s4, s5 ─────────────
    // Программы этого ПК со значками Apple (архив с Mac, App Store): выключить значок, если программа подобрана неверно
    r.page("appearance/appicons", [](const Ctx& c) {
        Page p;
        p.title = L"Программы со значками Apple";
        p.toolbarTitleAlways = true;
        std::vector<Row> rows;
        const std::wstring root = appleicons::root();
        for (const macicons::ExtraApp& a : macicons::extraList()) {
            const bool on = !a.off;
            Row t = toggle("appicons." + narrow(a.windows), a.windows, [on] { return on; }, [c, a](bool v) {
                if (win::sandboxBlocks(L"значок программы: " + a.windows)) return;
                macicons::setExtraOff(a.windows, !v);
                appleicons::load(c.app->configDir_);
                c.shell("{\"cmd\":\"reload\"}"); // Dock, Spotlight — с новым значком
                c.refresh();
            });
            t.subtitle = a.appStore ? lang::trf(L"App Store: {0}", {a.mac}) : lang::trf(L"Mac: {0}", {a.mac});
            t.icon = Icon::img(root + L"\\Default\\apps\\" + a.folder + L"\\icon@64.png");
            rows.push_back(std::move(t));
        }
        Group g = group(rows, {}, L"Значок выключен — у программы её значок Windows. Выключите, если программа подобрана неверно.");
        p.groups.push_back(std::move(g));
        return p;
    }, "appearance");

    r.page("appearance", [](const Ctx& c) {
        const Theme& th = c.theme();
        Page p;
        p.title = L"Оформление";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:colors";
        Row mode;
        mode.kind = Kind::Tiles;
        mode.id = "appearance.mode";
        mode.title = L"Оформление";
        mode.options = {opt("auto", L"Автоматически"), opt("light", L"Светлое"), opt("dark", L"Темное")};
        // Одна настройка, как на Mac: оболочка всегда в теме Windows; «Светлое»/«Тёмное» меняют её, а выбранной видна
        // та, что у Windows сейчас (её переключает и «Тёмный режим» Пункта управления, и Параметры Windows)
        mode.choice = [&th] { return th.appearance == "auto" ? std::string("auto") : std::string(win::windowsDark() ? "dark" : "light"); };
        mode.choose = [c](const std::string& v) {
            // Светлое/тёмное — тема Windows (за ней идёт TahoeShell); «Автоматически» — TahoeShell следует за Windows
            c.setUser("theme.appearance", Json(v));
            if (v == "light") win::setWindowsDark(false);
            if (v == "dark") win::setWindowsDark(true);
        };
        mode.draw = [](DrawCtx& d) { drawAppearanceTile(d, d.index); };
        mode.keywords = {"тёмная тема", "светлая тема", "dark mode"};
        Row glassRow;
        glassRow.kind = Kind::Tiles;
        glassRow.id = "appearance.glass";
        glassRow.title = L"Liquid Glass";
        glassRow.desc = L"Оформление с эффектом Liquid Glass можно настраивать.";
        glassRow.options = {opt("clear", L"Прозрачное"), opt("tinted", L"Однотонное")};
        glassRow.choice = [c] {
            const Json& j = c.cfg->user("theme.glassStyle");
            return j.str("clear");
        };
        glassRow.choose = [c](const std::string& v) { c.setUser("theme.glassStyle", Json(v)); };
        glassRow.draw = [](DrawCtx& d) { drawGlassTile(d, d.index == 1); };
        p.groups.push_back(group({mode, glassRow}));

        syncAccents(c.theme());
        Row sw;
        sw.kind = Kind::Swatches;
        sw.id = "appearance.accent";
        sw.title = L"Цвет";
        for (const Accent& a : kAccents) {
            Option o = opt(a.key, a.title);
            o.color = a.c;
            sw.options.push_back(o);
        }
        sw.choice = [c] {
            const std::string v = c.cfg->user("theme.accent").str("");
            return v.empty() ? std::string("multicolor") : v;
        };
        sw.choose = [c](const std::string& v) {
            for (const Accent& a : kAccents)
                if (v == a.key) setWindowsAccent(a);
            c.setUser("theme.accent", Json(v));
        };
        sw.keywords = {"акцент", "accent", "цвет выделения"};
        // «Автоматически» — цвета акцента, как у Mac
        Color autoHl = kAccents[0].c;
        for (const Accent& a : kAccents)
            if (c.theme().accent == a.key) autoHl = a.c;
        std::vector<Option> hl{colorOpt("auto", L"Автоматически", autoHl)};
        for (size_t i = 1; i < std::size(kAccents); ++i) hl.push_back(colorOpt(kAccents[i].key, kAccents[i].title, kAccents[i].c, i == 1));
        Row hilite = popup("appearance.highlight", L"Цвет выделенного текста", hl, [c] { return c.cfg->user("theme.highlightColor").str("auto"); },
                           [c](const std::string& v) {
                               // Цвет выделения Windows (классические программы): SetSysColors + реестр
                               Color col{0.0f, 0.47f, 0.84f, 1};
                               for (const Accent& a : kAccents)
                                   if (v == a.key) col = a.c;
                               const int elem = COLOR_HIGHLIGHT;
                               const COLORREF rgb = RGB((int)(col.r * 255), (int)(col.g * 255), (int)(col.b * 255));
                               SetSysColors(1, &elem, &rgb);
                               wchar_t buf[32];
                               swprintf_s(buf, L"%d %d %d", (int)(col.r * 255), (int)(col.g * 255), (int)(col.b * 255));
                               win::setRegString(HKEY_CURRENT_USER, L"Control Panel\\Colors", L"Hilight", buf);
                               c.setUser("theme.highlightColor", Json(v));
                           });
        p.groups.push_back(group({sw, hilite}, L"Тема"));

        // «Оформление значков и виджетов» и «Цвет папок» [M] s8 кадры 13590, 15180 — отдельная группа без заголовка
        std::vector<Row> iconRows;
        if (appleicons::available()) {
            // Плитки — значки Apple из выгрузки с Mac (без неё строки нет: рисовать значки Apple сами не берёмся); стиля,
            // которого в выгрузке ещё нет, выбрать нельзя
            Row st;
            st.kind = Kind::Tiles;
            st.wide = true;
            st.id = "appearance.icons";
            st.title = L"Оформление значков и виджетов";
            st.options = {opt("default", L"По умолчанию"), opt("dark", L"Темное"), opt("clear", L"Прозрачное"), opt("tinted", L"Однотонное")};
            for (Option& o : st.options) o.enabled = appleicons::hasStyle(appleicons::styleFrom(o.key, false));
            st.choice = [c] { return c.theme().iconAppearance; };
            st.choose = [c](const std::string& v) { c.setUser("theme.iconAppearance", Json(v)); };
            st.draw = [](DrawCtx& d) { drawIconStyleTile(d); };
            st.keywords = {"значки", "иконки", "виджеты", "темные значки", "прозрачные значки", "icons"};
            iconRows.push_back(st);
        }
        {
            // Меню [M] s8 кадр 15180: «Автоматически» (цветом акцента), черта, красный … графит в этом порядке. «Выбрать
            // цвет…» у Mac есть, у нас нет: папки Apple красятся только готовыми цветами
            std::vector<Option> fc{colorOpt("auto", L"Автоматически", autoHl)};
            const char* order[] = {"red", "orange", "yellow", "green", "blue", "purple", "pink", "graphite"};
            for (size_t i = 0; i < std::size(order); ++i)
                for (const Accent& a : kAccents)
                    if (std::string(a.key) == order[i]) fc.push_back(colorOpt(a.key, a.title, a.c, i == 0));
            iconRows.push_back(popup("appearance.folders", L"Цвет папок", fc, [c] { return c.theme().folderColor; },
                                     [c](const std::string& v) { c.setUser("theme.folderColor", Json(v)); }));
        }
        p.groups.push_back(group(iconRows));
        p.groups.push_back(group(macIconRows(c)));
        p.groups.push_back(group(appStoreRows(c)));

        p.groups.push_back(group({popup("appearance.sidebarIcons", L"Размер значков в боковом меню",
                                        {opt("16", L"Мелкий"), opt("20", L"Средний"), opt("24", L"Крупный")},
                                        [c] { return std::to_string((int)c.theme().prefs.itemIcon); },
                                        [c](const std::string& v) {
                                            const int s = std::stoi(v);
                                            c.setUser("theme.prefs.itemIcon", Json(s));
                                            c.setUser("theme.prefs.itemHeight", Json(s == 16 ? 28 : s == 24 ? 38 : 32));
                                        }),
                                  toggle("appearance.tint", L"Оттенять фон окон цветом обоев", [c] { return c.theme().prefs.windowTintOn > 0.5f; },
                                         [c](bool on) { c.setUser("theme.prefs.windowTintOn", Json(on ? 1 : 0)); })},
                                 L"Окна"));
        const wchar_t* acc = L"Control Panel\\Accessibility";
        p.groups.push_back(group({radio("appearance.scrollbars", L"Показывать полосы прокрутки",
                                        {opt("auto", L"Автоматически, в зависимости от мыши или трекпада"), opt("scrolling", L"При прокручивании"),
                                         opt("always", L"Всегда")},
                                        [c, acc] {
                                            const std::string mine = c.cfg->user("theme.prefs.scrollbars").str("");
                                            if (!mine.empty()) return mine;
                                            return std::string(win::regDword(HKEY_CURRENT_USER, acc, L"DynamicScrollbars", 1) == 0 ? "always" : "auto");
                                        },
                                        [c, acc](const std::string& v) {
                                            // Windows: «Всегда показывать полосы прокрутки» (Специальные возможности → Визуальные эффекты)
                                            win::setRegDword(HKEY_CURRENT_USER, acc, L"DynamicScrollbars", v == "always" ? 0 : 1);
                                            win::broadcastSetting(L"Accessibility");
                                            c.setUser("theme.prefs.scrollbars", Json(v));
                                        }),
                                  radio("appearance.scrollclick", L"При нажатии полосы прокрутки выполнять",
                                        {opt("page", L"Пролистывание страниц"), opt("jump", L"Переход к месту нажатия")},
                                        [c] { return c.cfg->user("theme.prefs.scrollClick").str("page"); },
                                        [c](const std::string& v) { c.setUser("theme.prefs.scrollClick", Json(v)); })}));
        {
            std::vector<Option> scales{opt("1", L"Как на Mac"), opt("1.1", L"110 %"), opt("1.25", L"125 %"), opt("1.5", L"150 %")};
            p.groups.push_back(group({popup("appearance.uiScale", L"Размер интерфейса TahoeShell", scales,
                                            [&th] {
                                                char buf[16];
                                                snprintf(buf, sizeof(buf), "%g", std::round(th.uiScale * 100) / 100);
                                                return std::string(buf);
                                            },
                                            [c](const std::string& v) { c.setUser("theme.uiScale", jsonValue(v)); },
                                            L"Множитель к масштабу Windows. «Как на Mac» — 1 pt на пиксель, как Mac на том же мониторе."),
                                      info("appearance.font", L"Шрифт интерфейса", pickFontFamily(c.win->device()->dwrite.Get(), th.typography.textFamilies))},
                                     L"TahoeShell"));
        }
        return p;
    });

    // ───────────── Звук [M] s6, s7 ─────────────
    r.page("sound", [](const Ctx& c) {
        Page p;
        p.title = L"Звук";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:sound";
        // Звуковые эффекты
        {
            wchar_t windir[MAX_PATH];
            GetWindowsDirectoryW(windir, MAX_PATH);
            std::vector<Option> sounds;
            WIN32_FIND_DATAW fd;
            HANDLE f = FindFirstFileW((std::wstring(windir) + L"\\Media\\*.wav").c_str(), &fd);
            if (f != INVALID_HANDLE_VALUE) {
                do {
                    std::wstring n = fd.cFileName;
                    sounds.push_back(opt(narrow(toLower(std::wstring(windir) + L"\\Media\\" + n)), n.substr(0, n.size() - 4)));
                } while (FindNextFileW(f, &fd) && sounds.size() < 80);
                FindClose(f);
            }
            const wchar_t* key = L"AppEvents\\Schemes\\Apps\\.Default\\.Default\\.Current";
            std::wstring cur = win::regString(HKEY_CURRENT_USER, key, nullptr);
            wchar_t expanded[MAX_PATH] = {};
            ExpandEnvironmentStringsW(cur.c_str(), expanded, MAX_PATH);
            const std::string curKey = narrow(toLower(expanded));
            Row alert = popup("sound.alert", L"Звук предупреждения", sounds, [curKey] { return curKey; }, [key](const std::string& v) {
                win::setRegString(HKEY_CURRENT_USER, key, nullptr, widen(v));
                PlaySoundW(widen(v).c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
            });
            // [M] s6: «▶» — кружок справа от кнопки выбора: прослушать выбранный звук
            alert.accessory = "play.circle";
            alert.infoAction = [curKey] { PlaySoundW(widen(curKey).c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT); };
            Row vol = slider("sound.alertVolume", L"Громкость уведомлений", 0, 1,
                             [] {
                                 float v = 1;
                                 if (auto s = systemSoundsVolume()) s->GetMasterVolume(&v);
                                 return (double)v;
                             },
                             [](double v, bool) {
                                 if (auto s = systemSoundsVolume()) s->SetMasterVolume((float)v, nullptr);
                             });
            vol.minIcon = "speaker.fill";
            vol.maxIcon = "speaker.wave.3.fill";
            vol.ticks = 7;
            const wchar_t* boot = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Authentication\\LogonUI\\BootAnimation";
            Row startup = toggle("sound.startup", L"Воспроизводить звук при запуске",
                                 [boot] { return win::regDword(HKEY_LOCAL_MACHINE, boot, L"DisableStartupSound", 1) == 0; }, [c](bool on) {
                                     if (!win::runElevated(on ? L"startupsound on" : L"startupsound off"))
                                         c.alert(L"Не удалось изменить", L"Для этого нужны права администратора.", {{L"OK", {}, true, true}});
                                     c.refresh();
                                 });
            // [M] s8 (кадр 22320): «Воспроизведение звуковых эффектов — Выбранное выходное устройство». У Windows системные
            // звуки идут на устройство вывода по умолчанию; своё устройство для них выбирается в микшере громкости Windows
            Row through = popup("sound.effectsDevice", L"Воспроизведение звуковых эффектов",
                                {opt("default", L"Выбранное выходное устройство"), opt("mixer", L"Микшер громкости Windows…")},
                                [] { return std::string("default"); },
                                [c](const std::string& v) {
                                    if (v == "mixer") c.openWindows(L"ms-settings:apps-volume");
                                });
            // [M] s8: «Звуковые эффекты интерфейса» — у TahoeShell хлопок, когда значок убран из Dock, и звук очищенной
            // Корзины; у Проводника — его звуки интерфейса (выключение запоминает их в user.json, включение возвращает)
            Row uiSounds = toggle("sound.ui", L"Звуковые эффекты интерфейса", [c] { return c.theme().uiSounds; }, [c](bool on) {
                static const wchar_t* kEvents[] = {L"ActivatingDocument", L"BlockedPopup", L"EmptyRecycleBin", L"FeedDiscovered",
                                                   L"MoveMenuItem", L"Navigating", L"SecurityBand"};
                for (const wchar_t* e : kEvents) {
                    const std::wstring key = std::wstring(L"AppEvents\\Schemes\\Apps\\Explorer\\") + e + L"\\.Current";
                    const std::string saved = "theme.uiSoundsSaved." + narrow(e);
                    if (!on) {
                        const std::wstring cur = win::regString(HKEY_CURRENT_USER, key.c_str(), nullptr);
                        if (!cur.empty()) {
                            c.setUser(saved, Json(narrow(cur)));
                            win::setRegString(HKEY_CURRENT_USER, key.c_str(), nullptr, L"");
                        }
                    } else {
                        const std::string back = c.cfg->user(saved).str("");
                        if (!back.empty()) win::setRegString(HKEY_CURRENT_USER, key.c_str(), nullptr, widen(back));
                    }
                }
                c.setUser("theme.uiSounds", Json(on));
            });
            Row feedback = toggle("sound.feedback", L"Подавать звуковой сигнал при изменении громкости",
                                  [c] { return c.theme().volumeFeedback; },
                                  [c](bool on) { c.setUser("theme.volumeFeedback", Json(on)); });
            p.groups.push_back(group({alert, through, vol, startup, uiSounds, feedback}, L"Звуковые эффекты"));
        }
        // Выход и вход [M] s6: сегменты, таблица устройств «Имя | Тип», громкость, баланс
        {
            const bool out = g_soundTab == L"out";
            Row tabs = segmented("sound.tab", L"", {opt("out", L"Выход"), opt("in", L"Вход")}, [out] { return std::string(out ? "out" : "in"); },
                                 [c](const std::string& v) {
                                     g_soundTab = widen(v);
                                     c.refresh();
                                 },
                                 true);
            std::vector<Endpoint> devs = endpoints(out ? eRender : eCapture, true);
            // Включённые — сверху, выключенные (серые) — под ними
            std::stable_partition(devs.begin(), devs.end(), [](const Endpoint& e) { return !e.disabled; });
            Row list;
            list.kind = Kind::List;
            list.id = out ? "sound.outputs" : "sound.inputs";
            list.wide = true;
            list.title = L"Имя";
            list.title2 = L"Тип";
            std::string def;
            for (const Endpoint& e : devs) {
                Option o = opt(narrow(e.id), e.name);
                o.detail = e.type;
                o.enabled = !e.disabled; // выключенное — серым, устройством по умолчанию не сделать
                list.options.push_back(o);
                if (e.isDefault) def = narrow(e.id);
            }
            list.choice = [def] { return def; };
            list.choose = [c](const std::string& id) {
                setDefaultEndpoint(widen(id));
                c.refresh();
            };
            // Не из macOS: правый щелчок по устройству — выключить или включить (у Mac устройства не выключаются)
            list.optionMenu = [devs](const std::string& key) {
                std::vector<Option> menu;
                for (const Endpoint& e : devs) {
                    if (narrow(e.id) != key) continue;
                    if (e.disabled) {
                        menu.push_back(opt("enable", L"Включить устройство"));
                    } else {
                        Option d = opt("default", L"Сделать устройством по умолчанию");
                        d.enabled = !e.isDefault;
                        menu.push_back(d);
                        menu.push_back(opt("disable", L"Выключить устройство", true));
                    }
                }
                return menu;
            };
            list.optionMenuChoose = [c](const std::string& key, const std::string& cmd) {
                if (cmd == "default") setDefaultAudioEndpoint(widen(key));
                else setEndpointEnabled(widen(key), cmd == "enable");
                c.refresh();
            };
            p.groups.push_back(group({tabs, list}, L"Выход и вход", L"Правый щелчок по устройству — выключить или включить его."));
            if (out) {
                AudioService& au = c.audio();
                Row v = slider("sound.volume", L"Громкость на выходе", 0, 1, [&au] { return (double)au.volume(); }, [&au](double x, bool) { au.setVolume((float)x); });
                v.minIcon = "speaker.fill";
                v.maxIcon = "speaker.wave.3.fill";
                v.ticks = 7;
                // [M] s6: «Выключить звук» — флажок под ползунком громкости, справа
                v.checkTitle = L"Выключить звук";
                v.checkGet = [&au] { return au.muted(); };
                v.checkSet = [&au](bool on) { au.setMuted(on); };
                Row bal = slider("sound.balance", L"Баланс", -1, 1,
                                 [] {
                                     auto ev = endpointVolume(eRender);
                                     UINT n = 0;
                                     if (!ev || FAILED(ev->GetChannelCount(&n)) || n < 2) return 0.0;
                                     float l = 0, r0 = 0;
                                     ev->GetChannelVolumeLevelScalar(0, &l);
                                     ev->GetChannelVolumeLevelScalar(1, &r0);
                                     const float m = std::max(l, r0);
                                     return m <= 0 ? 0.0 : (double)(r0 - l) / m;
                                 },
                                 [](double b, bool) {
                                     auto ev = endpointVolume(eRender);
                                     UINT n = 0;
                                     if (!ev || FAILED(ev->GetChannelCount(&n)) || n < 2) return;
                                     float master = 0;
                                     ev->GetMasterVolumeLevelScalar(&master);
                                     const float l = master * (float)std::min(1.0, 1.0 - b), r0 = master * (float)std::min(1.0, 1.0 + b);
                                     ev->SetChannelVolumeLevelScalar(0, l, nullptr);
                                     ev->SetChannelVolumeLevelScalar(1, r0, nullptr);
                                 });
                bal.minLabel = L"Левый";
                bal.maxLabel = L"Правый";
                bal.ticks = 3;
                bal.fill = false; // [M] s6: у «Баланса» дорожка без заливки
                bal.detent = 0;   // [M] середина притягивает ручку — в ноль легко попасть обратно
                p.groups.push_back(group({v, bal}));
            } else {
                Row v = slider("sound.inVolume", L"Громкость на входе", 0, 1,
                               [] {
                                   float x = 0;
                                   if (auto ev = endpointVolume(eCapture)) ev->GetMasterVolumeLevelScalar(&x);
                                   return (double)x;
                               },
                               [](double x, bool) {
                                   if (auto ev = endpointVolume(eCapture)) ev->SetMasterVolumeLevelScalar((float)x, nullptr);
                               });
                v.minIcon = "mic.fill";
                v.maxIcon = "mic.fill";
                // Уровень входного сигнала — живой индикатор (пока страница видна)
                Row meter;
                meter.kind = Kind::Custom;
                meter.id = "sound.meter";
                meter.title = L"Уровень входного сигнала";
                const float s = c.win->scale();
                meter.height = [s](float) { return 36 * s; };
                auto m = std::make_shared<ComPtr<IAudioMeterInformation>>(inputMeter());
                meter.draw = [m](DrawCtx& d) {
                    PrefsWindow& w = *d.win;
                    const float s = d.scale;
                    design().drawText(d.d2d, w.font(13), L"Уровень входного сигнала", D2D1::RectF(d.rect.x + 10 * s, d.rect.y, d.rect.cx(), d.rect.bottom()),
                                      w.brush(w.C().label));
                    float peak = 0;
                    if (*m) (*m)->GetPeakValue(&peak);
                    const int n = 16;
                    const float x0 = d.rect.right() - 10 * s - 240 * s, cell = 240 * s / n;
                    for (int i = 0; i < n; ++i) {
                        const bool lit = (float)i / n < peak;
                        w.fillRound(d.d2d, RectF{x0 + i * cell + 1 * s, d.rect.cy() - 5 * s, cell - 3 * s, 10 * s}, 2 * s,
                                    lit ? w.C().switchOn : w.C().sliderTrack);
                    }
                    w.invalidate(); // живой индикатор: следующий кадр
                };
                p.groups.push_back(group({v, meter}));
            }
        }
        p.buttons.push_back(footer(L"Микшер громкости…", [c] { c.openWindows(L"ms-settings:apps-volume"); }));
        return p;
    });
}

std::vector<AudioEndpoint> audioEndpoints(bool capture) {
    std::vector<AudioEndpoint> out;
    for (const Endpoint& e : endpoints(capture ? eCapture : eRender)) out.push_back({e.id, e.name, e.type, e.isDefault});
    return out;
}

void setDefaultAudioEndpoint(const std::wstring& id) {
    if (!win::sandboxBlocks(L"звук: устройство по умолчанию " + id)) setDefaultEndpoint(id);
}

} // namespace tahoe::prefs
