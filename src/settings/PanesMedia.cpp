// «Дисплеи», «Обои» (и заставка), «Оформление», «Звук» — по Mac пользователя [M] s4, s6, s7
#include "core/Log.h"
#include "core/Paths.h"
#include "design/Design.h"
#include "platform/Monitors.h"
#include "render/Draw2D.h"
#include "settings/PrefsBuild.h"
#include "settings/WinSettings.h"

#include <endpointvolume.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <mmsystem.h>
#include <shellscalingapi.h>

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

// Сменить режим монитора с подтверждением: через 15 с без ответа — назад (как в Windows; у Mac — без вопроса)
void applyMode(const Ctx& c, const std::wstring& dev, DEVMODEW next) {
    DEVMODEW old = currentMode(dev);
    next.dmSize = sizeof(next);
    if (ChangeDisplaySettingsExW(dev.c_str(), &next, nullptr, CDS_TEST, nullptr) != DISP_CHANGE_SUCCESSFUL) {
        c.alert(L"Этот режим недоступен", L"Монитор или видеокарта не поддерживают его.", {{L"OK", {}, true, true}});
        return;
    }
    if (ChangeDisplaySettingsExW(dev.c_str(), &next, nullptr, CDS_UPDATEREGISTRY, nullptr) != DISP_CHANGE_SUCCESSFUL) return;
    auto left = std::make_shared<double>(c.motion().prefs.displayRevert);
    auto revert = [dev, old]() mutable { ChangeDisplaySettingsExW(dev.c_str(), &old, nullptr, CDS_UPDATEREGISTRY, nullptr); };
    Sheet s;
    s.alert = true;
    s.title = L"Сохранить эти параметры дисплея?";
    s.message = L"Если не ответить, через 15 с вернутся прежние.";
    s.icon = icon("display", tint::blue, 0.6f);
    s.buttons = {{L"Сохранить", {}, true, false}, {L"Вернуть", revert, false, true}};
    PrefsWindow* w = c.win;
    s.tick = [left, revert, w](double dt) mutable {
        const int before = (int)std::ceil(*left);
        *left -= dt;
        if (*left <= 0) {
            revert();
            w->closeSheet();
            *left = 1e9;
            return true;
        }
        return (int)std::ceil(*left) != before;
    };
    c.sheet(std::move(s));
}

// ───────────────────────────── обои ─────────────────────────────

std::wstring currentWallpaper() {
    ComPtr<IDesktopWallpaper> dw;
    if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw)))) {
        LPWSTR path = nullptr;
        if (SUCCEEDED(dw->GetWallpaper(nullptr, &path)) && path) {
            std::wstring s = path;
            CoTaskMemFree(path);
            if (!s.empty()) return s;
        }
    }
    return win::regString(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallPaper");
}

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

// Лента превью обоев: своя строка (картинки 112 × 70 с подписью, клик — поставить обои)
Row wallpaperStrip(const Ctx& c, std::string id, std::vector<std::wstring> files, std::vector<std::wstring> labels,
                   std::function<void(size_t)> pick, std::function<void(DrawCtx&, size_t, RectF)> custom = {}) {
    Row r;
    r.kind = Kind::Custom;
    r.id = id;
    r.keywords = {"обои"};
    const size_t n = custom ? labels.size() : files.size();
    auto cell = [](float s) { return std::make_pair(112.0f * s, 70.0f * s); };
    auto perRow = [cell](float width, float s) { return std::max(1, (int)((width + 10 * s) / (cell(s).first + 10 * s))); };
    const bool expanded = g_expanded[id];
    r.height = [n, perRow, cell, expanded, s = c.win->scale()](float width) {
        const int pr = perRow(width - 20 * s, s);
        const size_t shown = expanded ? n : std::min<size_t>(n, (size_t)pr);
        const int rows = std::max(1, (int)((shown + pr - 1) / pr));
        return 10 * s + rows * (cell(s).second + 26 * s);
    };
    auto layout = [n, perRow, cell, expanded](float width, float s, std::vector<RectF>& out) {
        const int pr = perRow(width - 20 * s, s);
        const size_t shown = expanded ? n : std::min<size_t>(n, (size_t)pr);
        for (size_t i = 0; i < shown; ++i) {
            const float x = 10 * s + (float)(i % pr) * (cell(s).first + 10 * s);
            const float y = 10 * s + (float)(i / pr) * (cell(s).second + 26 * s);
            out.push_back(RectF{x, y, cell(s).first, cell(s).second});
        }
    };
    const std::wstring current = toLower(currentWallpaper());
    r.draw = [files, labels, layout, current, custom](DrawCtx& d) {
        std::vector<RectF> cells;
        layout(d.rect.w, d.scale, cells);
        PrefsWindow& w = *d.win;
        for (size_t i = 0; i < cells.size(); ++i) {
            RectF cr{d.rect.x + cells[i].x, d.rect.y + cells[i].y, cells[i].w, cells[i].h};
            if (custom) {
                custom(d, i, cr);
            } else {
                ID2D1Bitmap* bmp = w.imageFor(files[i]);
                if (!bmp) w.requestImage(files[i]);
                ComPtr<ID2D1RoundedRectangleGeometry> clip;
                w.device()->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(cr), 7 * d.scale, 7 * d.scale), &clip);
                ComPtr<ID2D1Layer> layer;
                d.d2d->CreateLayer(&layer);
                d.d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), layer.Get());
                d.d2d->FillRectangle(toD2D(cr), w.brush(w.C().segmentFill));
                if (bmp) {
                    // Заполнение без искажений: обрезаем лишнее
                    const D2D1_SIZE_F bs = bmp->GetSize();
                    const float k = std::max(cr.w / std::max(1.0f, bs.width), cr.h / std::max(1.0f, bs.height));
                    const float bw = bs.width * k, bh = bs.height * k;
                    d.d2d->DrawBitmap(bmp, D2D1::RectF(cr.cx() - bw / 2, cr.cy() - bh / 2, cr.cx() + bw / 2, cr.cy() + bh / 2), 1,
                                      D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
                d.d2d->PopLayer();
                if (toLower(files[i]) == current) {
                    const float e = 2.5f * d.scale;
                    const RectF ring{cr.x - e * 0.5f, cr.y - e * 0.5f, cr.w + e, cr.h + e};
                    d.d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(ring), 7 * d.scale + e * 0.5f, 7 * d.scale + e * 0.5f), w.brush(w.C().checkOn), e);
                }
            }
            if (i < labels.size() && !labels[i].empty())
                design().drawText(d.d2d, w.font(11, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center), labels[i],
                                  D2D1::RectF(cr.x - 4 * d.scale, cr.bottom() + 3 * d.scale, cr.right() + 4 * d.scale, cr.bottom() + 18 * d.scale),
                                  w.brush(w.C().label));
        }
    };
    PrefsWindow* win = c.win;
    r.mouse = [layout, pick, win](UINT msg, float x, float y) {
        if (msg != WM_LBUTTONUP) return false;
        // Ширина строки — у окна (строка не знает своей ширины в обработчике): берём из раскладки страницы
        RectF row;
        (void)row;
        std::vector<RectF> cells;
        const float s = win->scale();
        layout(win->T().windowWidth * s - win->T().contentLeft * s - win->T().contentRight * s, s, cells);
        for (size_t i = 0; i < cells.size(); ++i)
            if (cells[i].contains(x, y)) {
                pick(i);
                return true;
            }
        return false;
    };
    return r;
}

Group stripGroup(const Ctx& c, std::string id, std::wstring title, std::vector<std::wstring> files, std::vector<std::wstring> labels,
                 std::function<void(size_t)> pick, std::function<void(DrawCtx&, size_t, RectF)> custom = {}) {
    const size_t n = custom ? labels.size() : files.size();
    Group g = group({wallpaperStrip(c, id, std::move(files), std::move(labels), std::move(pick), std::move(custom))}, title);
    g.plain = true;
    g.id = id;
    // «Показать все (N)» — справа от заголовка [M] s4
    if (n > 4) {
        Row more;
        more.kind = Kind::Text;
        more.id = id + ".more";
        more.link = g_expanded[id] ? L"Показать меньше" : L"Показать все (" + std::to_wstring(n) + L")";
        more.linkAction = [c, id] {
            g_expanded[id] = !g_expanded[id];
            c.refresh();
        };
        g.rows.push_back(more);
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
};

std::vector<Endpoint> endpoints(EDataFlow flow) {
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
    if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &col)) || FAILED(col->GetCount(&n))) return out;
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
        out.push_back(e);
    }
    return out;
}

void setDefaultEndpoint(const std::wstring& id) {
    ComPtr<IPolicyConfigPrefs> policy;
    if (SUCCEEDED(CoCreateInstance(kPolicyConfig, nullptr, CLSCTX_ALL, __uuidof(IPolicyConfigPrefs), (void**)&policy)))
        for (ERole role : {eConsole, eMultimedia, eCommunications}) policy->SetDefaultEndpoint(id.c_str(), role);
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
// [M] s4: «Многоцветный» и 8 цветов Tahoe (синий, лиловый, розовый, красный, оранжевый, жёлтый, зелёный, графит)
// [M] s5: цвета кружков «Цвет» на Mac пользователя — 16/110/248, 140/70/140, 247/84/149, 219/53/55, 247/121/59,
// 254/194/59, 87/178/61, 142/142/142 («Многоцветный» — системный синий)
const Accent kAccents[] = {
    {"multicolor", L"Многоцветный", {0.0f, 0.48f, 1.0f, 1}},      {"blue", L"Синий", {0.063f, 0.431f, 0.973f, 1}},
    {"purple", L"Лиловый", {0.549f, 0.275f, 0.549f, 1}},          {"pink", L"Розовый", {0.969f, 0.329f, 0.584f, 1}},
    {"red", L"Красный", {0.859f, 0.208f, 0.216f, 1}},             {"orange", L"Оранжевый", {0.969f, 0.475f, 0.231f, 1}},
    {"yellow", L"Желтый", {0.996f, 0.761f, 0.231f, 1}},           {"green", L"Зеленый", {0.341f, 0.698f, 0.239f, 1}},
    {"graphite", L"Графит", {0.557f, 0.557f, 0.557f, 1}},
};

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
void drawAppearanceTile(DrawCtx& d, int mode) {
    PrefsWindow& w = *d.win;
    const RectF r = d.rect;
    const float s = d.scale;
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

// «Liquid Glass»: прозрачное / однотонное — капсула на обоях
void drawGlassTile(DrawCtx& d, bool tinted) {
    PrefsWindow& w = *d.win;
    const RectF r = d.rect;
    const float s = d.scale;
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
            band.height = [](float) { return 0.0f; };
            const float s = c.win->scale();
            band.height = [s](float) { return 160 * s; };
            band.draw = [mons, sel, wall](DrawCtx& d) {
                PrefsWindow& w = *d.win;
                const float s = d.scale;
                d.d2d->FillRectangle(toD2D(d.rect), w.brush(w.C().groupBackground, 1.4f));
                d.d2d->FillRectangle(D2D1::RectF(d.rect.x, d.rect.bottom() - std::max(1.0f, s), d.rect.right(), d.rect.bottom()), w.brush(w.C().groupSeparator, 1.5f));
                if (mons.empty()) return;
                RECT all = mons.front().rect;
                for (const MonitorInfo& m : mons) UnionRect(&all, &all, &m.rect);
                const float aw = (float)(all.right - all.left), ah = (float)(all.bottom - all.top);
                const float k = std::min((d.rect.w - 80 * s) / aw, (110 * s) / ah) * (mons.size() == 1 ? 0.62f : 1.0f);
                const float ox = d.rect.cx() - aw * k / 2, oy = d.rect.y + 22 * s + (110 * s - ah * k) / 2;
                ID2D1Bitmap* bmp = w.imageFor(wall);
                if (!bmp && !wall.empty()) w.requestImage(wall);
                for (const MonitorInfo& m : mons) {
                    const RectF mr{ox + (m.rect.left - all.left) * k, oy + (m.rect.top - all.top) * k, (m.rect.right - m.rect.left) * k,
                                   (m.rect.bottom - m.rect.top) * k};
                    // Рамка монитора, экран — обои
                    w.fillRound(d.d2d, RectF{mr.x - 3 * s, mr.y - 3 * s, mr.w + 6 * s, mr.h + 6 * s}, 5 * s, Color{0.12f, 0.12f, 0.13f, 1});
                    if (bmp) d.d2d->DrawBitmap(bmp, toD2D(mr), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    else d.d2d->FillRectangle(toD2D(mr), w.brush(Color{0.3f, 0.45f, 0.75f, 1}));
                    if (m.device == sel.device && mons.size() > 1)
                        d.d2d->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(mr.x - 5 * s, mr.y - 5 * s, mr.right() + 5 * s, mr.bottom() + 5 * s), 7 * s, 7 * s),
                                                    w.brush(w.C().checkOn), 2.5f * s);
                    w.fillRound(d.d2d, RectF{mr.cx() - mr.w * 0.12f, mr.bottom() + 3 * s, mr.w * 0.24f, 4 * s}, 2 * s, Color{0.55f, 0.55f, 0.57f, 1});
                    design().drawText(d.d2d, w.font(13, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center), displayName(m),
                                      D2D1::RectF(mr.x - 60 * s, mr.bottom() + 12 * s, mr.right() + 60 * s, mr.bottom() + 30 * s), w.brush(w.C().label));
                }
            };
            PrefsWindow* win = c.win;
            band.mouse = [mons, win, c](UINT msg, float x, float y) {
                if (msg != WM_LBUTTONUP || mons.size() < 2) return false;
                (void)y;
                // Ближайший по горизонтали монитор
                RECT all = mons.front().rect;
                for (const MonitorInfo& m : mons) UnionRect(&all, &all, &m.rect);
                const float frac = std::clamp(x / std::max(1.0f, win->T().windowWidth * win->scale() - win->T().contentLeft * win->scale()), 0.0f, 1.0f);
                const LONG sx = all.left + (LONG)(frac * (all.right - all.left));
                for (const MonitorInfo& m : mons)
                    if (sx >= m.rect.left && sx < m.rect.right) g_display = m.device;
                c.refresh();
                return true;
            };
            Group g = group({band});
            g.plain = true;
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
                           std::to_wstring(m.w) + L" × " + std::to_wstring(m.h) + (m.w == maxW && m.h == maxH ? L" (по умолчанию)" : L""));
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
        list.choose = [c, dev, cur](const std::string& key) {
            DEVMODEW next = cur;
            next.dmPelsWidth = (DWORD)std::stoul(key.substr(0, key.find('x')));
            next.dmPelsHeight = (DWORD)std::stoul(key.substr(key.find('x') + 1));
            next.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
            if (next.dmPelsWidth != cur.dmPelsWidth || next.dmPelsHeight != cur.dmPelsHeight) applyMode(c, dev, next);
        };
        p.groups.push_back(group({list, toggle("displays.all", L"Показать все разрешения", [] { return g_allModes; }, [c](bool on) {
                                      g_allModes = on;
                                      c.refresh();
                                  })}));
        // Частота обновления текущего разрешения
        {
            std::vector<Option> rates;
            std::set<DWORD> hz;
            for (const Mode& m : modes)
                if (m.w == cur.dmPelsWidth && m.h == cur.dmPelsHeight && hz.insert(m.hz).second) rates.push_back(opt(std::to_string(m.hz), std::to_wstring(m.hz) + L" Гц"));
            std::sort(rates.begin(), rates.end(), [](const Option& a, const Option& b) { return std::stoul(a.key) > std::stoul(b.key); });
            p.groups.push_back(group({popup("displays.refresh", L"Частота обновления", rates, [cur] { return std::to_string(cur.dmDisplayFrequency); },
                                            [c, dev, cur](const std::string& v) {
                                                DEVMODEW next = cur;
                                                next.dmDisplayFrequency = (DWORD)std::stoul(v);
                                                next.dmFields = DM_DISPLAYFREQUENCY;
                                                if (next.dmDisplayFrequency != cur.dmDisplayFrequency) applyMode(c, dev, next);
                                            })}));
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
                p.groups.push_back(group({b0}));
            }
        }
        // Ориентация и масштаб
        {
            const DWORD orient = cur.dmDisplayOrientation;
            UINT dx = 96, dy = 96;
            GetDpiForMonitor(sel.handle, MDT_EFFECTIVE_DPI, &dx, &dy);
            Row scale = info("displays.scale", L"Масштаб", std::to_wstring(dx * 100 / 96) + L" %");
            scale.info = true;
            scale.infoAction = [c] {
                c.alert(L"Масштаб", L"У Windows нет открытого способа менять масштаб из других программ — это делается в «Параметрах Windows».",
                        {{L"Открыть в Параметрах Windows…", [c] { c.openWindows(L"ms-settings:display"); }}, {L"OK", {}, true, true}});
            };
            p.groups.push_back(group({popup("displays.rotation", L"Поворот",
                                            {opt("0", L"Стандартный"), opt("1", L"90°"), opt("2", L"180°"), opt("3", L"270°")},
                                            [orient] { return std::to_string(orient); },
                                            [c, dev, cur](const std::string& v) {
                                                DEVMODEW next = cur;
                                                const DWORD o = (DWORD)std::stoul(v);
                                                if (((o & 1) != (cur.dmDisplayOrientation & 1))) std::swap(next.dmPelsWidth, next.dmPelsHeight);
                                                next.dmDisplayOrientation = o;
                                                next.dmFields = DM_DISPLAYORIENTATION | DM_PELSWIDTH | DM_PELSHEIGHT;
                                                if (o != cur.dmDisplayOrientation) applyMode(c, dev, next);
                                            }),
                                      scale}));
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
        const std::wstring cur = currentWallpaper();
        // Превью текущих обоев и размещение
        {
            Row prev;
            prev.kind = Kind::Custom;
            prev.id = "wallpaper.preview";
            const float s = c.win->scale();
            prev.height = [s](float) { return 104 * s; };
            prev.draw = [cur](DrawCtx& d) {
                PrefsWindow& w = *d.win;
                const float s = d.scale;
                const RectF pr{d.rect.x, d.rect.y + 2 * s, 160 * s, 100 * s};
                ID2D1Bitmap* bmp = w.imageFor(cur);
                if (!bmp && !cur.empty()) w.requestImage(cur);
                ComPtr<ID2D1RoundedRectangleGeometry> clip;
                w.device()->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(pr), 9 * s, 9 * s), &clip);
                ComPtr<ID2D1Layer> layer;
                d.d2d->CreateLayer(&layer);
                d.d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), layer.Get());
                d.d2d->FillRectangle(toD2D(pr), w.brush(w.C().segmentFill));
                if (bmp) {
                    const D2D1_SIZE_F bs = bmp->GetSize();
                    const float k = std::max(pr.w / std::max(1.0f, bs.width), pr.h / std::max(1.0f, bs.height));
                    d.d2d->DrawBitmap(bmp, D2D1::RectF(pr.cx() - bs.width * k / 2, pr.cy() - bs.height * k / 2, pr.cx() + bs.width * k / 2,
                                                       pr.cy() + bs.height * k / 2),
                                      1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
                d.d2d->PopLayer();
                std::wstring name = cur.empty() ? L"Сплошной цвет" : cur.substr(cur.find_last_of(L"\\/") + 1);
                if (const size_t dot = name.find_last_of(L'.'); dot != std::wstring::npos && dot > 0) name.resize(dot);
                design().drawText(d.d2d, w.font(13, DWRITE_FONT_WEIGHT_SEMI_BOLD), name, D2D1::RectF(pr.right() + 16 * s, pr.y + 8 * s, d.rect.right(), pr.y + 26 * s),
                                  w.brush(w.C().label));
                design().drawText(d.d2d, w.font(11), cur, D2D1::RectF(pr.right() + 16 * s, pr.y + 28 * s, d.rect.right(), pr.y + 44 * s),
                                  w.brush(w.C().secondaryLabel));
            };
            Group g = group({prev});
            g.plain = true;
            p.groups.push_back(g);
        }
        p.groups.push_back(group({popup("wallpaper.fit", L"Размещение",
                                        {opt("4", L"Заполнение"), opt("3", L"По размеру"), opt("2", L"Растянуть"), opt("1", L"Замостить"),
                                         opt("0", L"По центру"), opt("5", L"Расширение")},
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
                                        })}));
        // Разделы с превью [M] s4: обои Windows, «Ваши фото», «Изображения», «Цвета»
        auto pickFile = [c](std::vector<std::wstring> files) {
            return [c, files](size_t i) {
                if (i < files.size()) setWallpaper(files[i]);
                c.refresh();
            };
        };
        {
            wchar_t windir[MAX_PATH];
            GetWindowsDirectoryW(windir, MAX_PATH);
            std::vector<std::wstring> files = imagesIn(std::wstring(windir) + L"\\Web\\Wallpaper", true, 40);
            std::vector<std::wstring> labels;
            for (const std::wstring& f : files) {
                std::wstring folder = f.substr(0, f.find_last_of(L'\\'));
                labels.push_back(folder.substr(folder.find_last_of(L'\\') + 1));
            }
            if (!files.empty()) p.groups.push_back(stripGroup(c, "wall.windows", L"Обои Windows", files, labels, pickFile(files)));
        }
        {
            std::vector<std::wstring> files;
            for (int i = 0; i < 5; ++i) {
                const std::wstring h = win::regString(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Wallpapers",
                                                      (L"BackgroundHistoryPath" + std::to_wstring(i)).c_str());
                if (!h.empty() && GetFileAttributesW(h.c_str()) != INVALID_FILE_ATTRIBUTES) files.push_back(h);
            }
            std::vector<std::wstring> labels(files.size());
            // «Добавить фото…» — первая плитка [M] s4
            files.insert(files.begin(), L"");
            labels.insert(labels.begin(), L"Добавить фото…");
            auto pick = [c, files](size_t i) {
                if (i == 0) {
                    ComPtr<IFileOpenDialog> dlg;
                    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg)))) {
                        COMDLG_FILTERSPEC spec[] = {{L"Изображения", L"*.jpg;*.jpeg;*.png;*.bmp;*.webp"}};
                        dlg->SetFileTypes(1, spec);
                        dlg->SetTitle(L"Выберите фото для обоев");
                        if (SUCCEEDED(dlg->Show(c.win->hwnd()))) {
                            ComPtr<IShellItem> item;
                            LPWSTR path = nullptr;
                            if (SUCCEEDED(dlg->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                                setWallpaper(path);
                                CoTaskMemFree(path);
                            }
                        }
                    }
                } else if (i < files.size()) {
                    setWallpaper(files[i]);
                }
                c.refresh();
            };
            auto custom = [files](DrawCtx& d, size_t i, RectF cr) {
                PrefsWindow& w = *d.win;
                if (i == 0) {
                    w.fillRound(d.d2d, cr, 7 * d.scale, w.C().segmentFill);
                    design().drawSymbol(d.d2d, "plus", D2D1::Point2F(cr.cx(), cr.cy()), 22 * d.scale, w.brush(w.C().secondaryLabel));
                    return;
                }
                ID2D1Bitmap* bmp = w.imageFor(files[i]);
                if (!bmp) w.requestImage(files[i]);
                ComPtr<ID2D1RoundedRectangleGeometry> clip;
                w.device()->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(cr), 7 * d.scale, 7 * d.scale), &clip);
                ComPtr<ID2D1Layer> layer;
                d.d2d->CreateLayer(&layer);
                d.d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), layer.Get());
                d.d2d->FillRectangle(toD2D(cr), w.brush(w.C().segmentFill));
                if (bmp) {
                    const D2D1_SIZE_F bs = bmp->GetSize();
                    const float k = std::max(cr.w / std::max(1.0f, bs.width), cr.h / std::max(1.0f, bs.height));
                    d.d2d->DrawBitmap(bmp, D2D1::RectF(cr.cx() - bs.width * k / 2, cr.cy() - bs.height * k / 2, cr.cx() + bs.width * k / 2,
                                                       cr.cy() + bs.height * k / 2),
                                      1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
                d.d2d->PopLayer();
            };
            p.groups.push_back(stripGroup(c, "wall.recent", L"Ваши фото", files, labels, pick, custom));
        }
        {
            wchar_t pics[MAX_PATH];
            if (SHGetFolderPathW(nullptr, CSIDL_MYPICTURES, nullptr, 0, pics) == S_OK) {
                std::vector<std::wstring> files = imagesIn(pics, false, 30);
                std::vector<std::wstring> labels;
                for (const std::wstring& f : files) {
                    std::wstring n = f.substr(f.find_last_of(L'\\') + 1);
                    if (const size_t dot = n.find_last_of(L'.'); dot != std::wstring::npos && dot > 0) n.resize(dot);
                    labels.push_back(n);
                }
                if (!files.empty()) p.groups.push_back(stripGroup(c, "wall.pictures", L"Изображения", files, labels, pickFile(files)));
            }
        }
        {
            // Цвета [M] s4 — сплошной цвет рабочего стола
            static const COLORREF colors[] = {RGB(0, 0, 0), RGB(98, 95, 158), RGB(22, 158, 199), RGB(219, 92, 104), RGB(64, 92, 213),
                                              RGB(246, 207, 193), RGB(240, 218, 191), RGB(196, 142, 72), RGB(70, 70, 72), RGB(28, 120, 70)};
            std::vector<std::wstring> labels(std::size(colors));
            auto pick = [c](size_t i) {
                if (i < std::size(colors)) setSolidColor(colors[i]);
                c.refresh();
            };
            auto custom = [](DrawCtx& d, size_t i, RectF cr) {
                const COLORREF col = colors[i];
                const float rr = std::min(cr.w, cr.h) * 0.42f;
                d.d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cr.cx(), cr.cy()), rr, rr),
                                   d.win->brush(Color{GetRValue(col) / 255.0f, GetGValue(col) / 255.0f, GetBValue(col) / 255.0f, 1}));
            };
            p.groups.push_back(stripGroup(c, "wall.colors", L"Цвета", {}, labels, pick, custom));
        }
        p.buttons.push_back(footer(L"Заставка…", [c] { c.navigate("wallpaper/saver"); }));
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
        if (!cur.empty()) {
            p.buttons.push_back(footer(L"Параметры…", [c, cur] { c.open(cur, L"/c"); }));
            p.buttons.push_back(footer(L"Просмотр", [c, cur] { c.open(cur, L"/s"); }));
        }
        return p;
    }, "wallpaper");

    // ───────────── Оформление [M] s4, s5 ─────────────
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
        mode.choice = [&th] { return th.appearance; };
        mode.choose = [c](const std::string& v) {
            // Светлое/тёмное — и TahoeShell, и Windows; «Автоматически» — TahoeShell следует за Windows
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

        Row sw;
        sw.kind = Kind::Swatches;
        sw.id = "appearance.accent";
        sw.title = L"Цвет";
        for (const Accent& a : kAccents) {
            Option o = opt(a.key, a.title);
            o.color = a.c;
            sw.options.push_back(o);
        }
        sw.choice = [c] { return c.cfg->user("theme.accent").str("multicolor"); };
        sw.choose = [c](const std::string& v) {
            for (const Accent& a : kAccents)
                if (v == a.key) setWindowsAccent(a);
            c.setUser("theme.accent", Json(v));
        };
        sw.keywords = {"акцент", "accent", "цвет выделения"};
        std::vector<Option> hl{colorOpt("auto", L"Автоматически", Color{0.0f, 0.47f, 0.84f, 1})};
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
            Row feedback = toggle("sound.feedback", L"Подавать звуковой сигнал при изменении громкости",
                                  [c] { return c.cfg->user("theme.volumeFeedback").boolean(false); },
                                  [c](bool on) { c.setUser("theme.volumeFeedback", Json(on)); });
            p.groups.push_back(group({alert, vol, startup, feedback}, L"Звуковые эффекты"));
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
            std::vector<Endpoint> devs = endpoints(out ? eRender : eCapture);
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
                list.options.push_back(o);
                if (e.isDefault) def = narrow(e.id);
            }
            list.choice = [def] { return def; };
            list.choose = [c](const std::string& id) {
                setDefaultEndpoint(widen(id));
                c.refresh();
            };
            p.groups.push_back(group({tabs, list}, L"Выход и вход"));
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

} // namespace tahoe::prefs
