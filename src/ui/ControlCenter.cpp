#include "ui/ControlCenter.h"
#include <cmath>
#include "core/Log.h"
#include "design/Design.h"
#include "platform/Launcher.h"
#include "render/Draw2D.h"
#include "ui/MenuActions.h"

#include <thread>

namespace tahoe {

namespace {

const wchar_t kPersonalize[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
const wchar_t kPush[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\PushNotifications";

DWORD regDword(const wchar_t* key, const wchar_t* name, DWORD def) {
    DWORD v = def, size = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &v, &size) != ERROR_SUCCESS) return def;
    return v;
}

void setRegDword(const wchar_t* key, const wchar_t* name, DWORD v) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    RegSetValueExW(k, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
    RegCloseKey(k);
}

// Рассылка WM_SETTINGCHANGE ждёт каждое окно системы — не в потоке интерфейса
void broadcastSettingChange(const wchar_t* area) {
    std::wstring a = area;
    std::thread([a] {
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(a.c_str()), SMTO_ABORTIFHUNG, 200, nullptr);
    }).detach();
}

bool systemDark() { return regDword(kPersonalize, L"SystemUsesLightTheme", 1) == 0; }

void setSystemDark(bool dark) {
    setRegDword(kPersonalize, L"SystemUsesLightTheme", dark ? 0 : 1);
    setRegDword(kPersonalize, L"AppsUseLightTheme", dark ? 0 : 1);
    broadcastSettingChange(L"ImmersiveColorSet");
}

// «Не беспокоить» Windows: общий выключатель всплывающих уведомлений
bool doNotDisturb() { return regDword(kPush, L"ToastEnabled", 1) == 0; }
void setDoNotDisturb(bool on) { setRegDword(kPush, L"ToastEnabled", on ? 0 : 1); }

D2D1_COLOR_F withAlpha(Color c, float a) { return D2D1::ColorF(c.r, c.g, c.b, c.a * a); }
float lerpf(float a, float b, float t) { return a + (b - a) * t; }
RectF lerpRect(const RectF& a, const RectF& b, float t) {
    return RectF{lerpf(a.x, b.x, t), lerpf(a.y, b.y, t), lerpf(a.w, b.w, t), lerpf(a.h, b.h, t)};
}

} // namespace

// ───────────────────────────── раскладка ─────────────────────────────

// Модули по порядку из настроек — в первое свободное место сетки слева направо, сверху вниз. Порядок по
// умолчанию даёт раскладку Tahoe: Wi-Fi | Now Playing 2×2 / Bluetooth / Тема, 2 круглые / 2 круглые, Фокус /
// Дисплей / Звук. Выключенный модуль просто не занимает места — остальные сдвигаются без дыр
std::vector<ControlCenter::Placement> ControlCenter::placeModules(int* rowsOut) const {
    const auto& c = env_.cfg->theme().controlCenter;
    const int cols = std::max(4, c.columns);
    struct Def {
        const char* name;
        Id id;
        Kind kind;
        int w, h;
    };
    static const Def defs[] = {
        {"wifi", Id::WiFi, Kind::Tile, 2, 1},           {"nowPlaying", Id::NowPlaying, Kind::Square, 2, 2},
        {"bluetooth", Id::Bluetooth, Kind::Tile, 2, 1}, {"appearance", Id::Appearance, Kind::Tile, 2, 1},
        {"overview", Id::Overview, Kind::Circle, 1, 1}, {"project", Id::Project, Kind::Circle, 1, 1},
        {"calculator", Id::Calculator, Kind::Circle, 1, 1}, {"screenshot", Id::Screenshot, Kind::Circle, 1, 1},
        {"focus", Id::Focus, Kind::Tile, 2, 1},         {"display", Id::Display, Kind::Slider, 4, 1},
        {"sound", Id::Sound, Kind::Slider, 4, 1},
    };
    std::vector<std::vector<bool>> used;
    auto fits = [&](int col, int row, int w, int h) {
        if (col + w > cols) return false;
        for (int y = row; y < row + h; ++y)
            for (int x = col; x < col + w; ++x)
                if (y < (int)used.size() && used[y][x]) return false;
        return true;
    };
    std::vector<Placement> out;
    std::vector<Id> seen;
    int rows = 0;
    for (const std::string& name : testModules_ ? *testModules_ : c.modules) {
        const Def* d = nullptr;
        for (const Def& k : defs)
            if (name == k.name) d = &k;
        if (!d || std::find(seen.begin(), seen.end(), d->id) != seen.end()) continue;
        seen.push_back(d->id);
        const int w = std::min(d->w, cols);
        for (int row = 0;; ++row) {
            int col = 0;
            for (; col + w <= cols; ++col)
                if (fits(col, row, w, d->h)) break;
            if (col + w > cols) continue;
            while ((int)used.size() < row + d->h) used.push_back(std::vector<bool>(cols, false));
            for (int y = row; y < row + d->h; ++y)
                for (int x = col; x < col + w; ++x) used[y][x] = true;
            out.push_back({d->id, d->kind, col, row, w, d->h});
            rows = std::max(rows, row + d->h);
            break;
        }
    }
    if (rowsOut) *rowsOut = rows;
    return out;
}

SIZE ControlCenter::sizePt() const {
    const auto& c = env_.cfg->theme().controlCenter;
    int rows = 0;
    placeModules(&rows);
    float w = c.columns * c.cell + (c.columns - 1) * c.gap;
    float grid = rows > 0 ? rows * (c.cell + c.gap) - c.gap : 0;
    float h = grid + (rows > 0 ? c.editGap : 0) + c.editHeight;
    return SIZE{(LONG)std::ceil(w), (LONG)std::ceil(h)};
}

void ControlCenter::buildLayout() {
    const auto& c = env_.cfg->theme().controlCenter;
    hover_ = -1; // модули строятся заново — свечение начинается с нуля
    const float C = pt(c.cell), G = pt(c.gap);
    auto cell = [&](int col, int row, int w, int h) {
        return RectF{col * (C + G), row * (C + G), w * C + (w - 1) * G, h * C + (h - 1) * G};
    };
    // Раскладка Пункта управления Tahoe по умолчанию (руководство Apple, macOS 26):
    // Wi-Fi | Now Playing 2×2 / Bluetooth / AirDrop, Stage Manager, Повтор экрана /
    // 2 круглые кнопки, Фокус / Дисплей / Звук. Где у Windows нет аналога — ближайшее полезное.
    modules_.clear();
    auto add = [&](Id id, Kind k, RectF r) {
        Module m{id, k, r};
        m.press.setEpsilon(0.002);
        m.on.setEpsilon(0.002);
        m.knobGlass.setEpsilon(0.002);
        m.endScale.setEpsilon(0.002);
        modules_.push_back(m);
    };
    int rows = 0;
    for (const Placement& p : placeModules(&rows)) add(p.id, p.kind, cell(p.col, p.row, p.w, p.h));
    // «Изменить настройки» — капсула по центру под сеткой, шириной по тексту [M]
    Font f = design().font(c.editTextSize, scale(), DWRITE_FONT_WEIGHT_MEDIUM);
    const float bw = design().measure(f, L"Изменить настройки") + pt(c.editPadH) * 2, bh = pt(c.editHeight);
    const float total = c.columns * C + (c.columns - 1) * G;
    const float gridBottom = rows > 0 ? rows * (C + G) - G + pt(c.editGap) : 0;
    add(Id::Edit, Kind::Button, RectF{(total - bw) / 2, gridBottom, bw, bh});
    width_ = total;
    height_ = gridBottom + bh;
    syncOn(true);
}

void ControlCenter::open(POINT anchorCenterTop, const MonitorInfo& monitor, Backdrop* backdrop) {
    // Масштаб нужен до раскладки — show() ставит его, поэтому считаем размер в pt
    SIZE s = sizePt();
    const float scale = env_.cfg->scaleFor(monitor.scale);
    int w = (int)std::ceil(s.cx * scale), h = (int)std::ceil(s.cy * scale);
    const auto& c = env_.cfg->theme().controlCenter;
    const int margin = (int)std::round(c.screenMargin * scale);
    int left = std::clamp<int>(anchorCenterTop.x - w / 2, monitor.rect.left + margin, monitor.rect.right - margin - w);
    RECT content{left, anchorCenterTop.y, left + w, anchorCenterTop.y + h};
    detail_ = detailShown_ = Id::None;
    detailT_.snap(0);
    detailClock_ = 0;
    detailT_.setEpsilon(0.002);
    show(content, monitor, backdrop);
    buildLayout();
    updateHitRegion();
    if (svc_.net) svc_.net->refresh();
    pressed_ = -1;
    dragging_ = false;
    // Текст белый над тёмным фоном и чёрный над светлым — по средней яркости под панелью
    float lum = backdropLuminance();
    lightText_ = lum < 0 || lum < 0.62f;
    invalidate();
}

void ControlCenter::mediaChanged() {
    decodeArtwork();
    invalidate();
}

void ControlCenter::devicesChanged() {
    if (detail_ != Id::None) buildRows();
    syncOn(false);
    invalidate();
}

void ControlCenter::decodeArtwork() {
    if (!svc_.media) return;
    MediaState m = svc_.media->state();
    if (m.artworkSerial == artworkSerial_) return;
    artworkSerial_ = m.artworkSerial;
    artwork_.Reset();
    if (m.artwork.empty() || !env_.dev->wic) return;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    auto* wic = env_.dev->wic.Get();
    if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(m.artwork.data(), (DWORD)m.artwork.size()))) return;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec))) return;
    if (FAILED(dec->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&conv))) return;
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return;
    env_.dev->d2d->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &artwork_);
}

RectF ControlCenter::animated(const RectF& r, float a) const {
    // Появление — лёгкое «вырастание» от точки под значком (середина верхнего края)
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    float s = k + (1.0f - k) * a;
    float ax = width_ * 0.5f, ay = 0;
    return RectF{ax + (r.x - ax) * s, ay + (r.y - ay) * s, r.w * s, r.h * s};
}

float ControlCenter::radiusOf(const Module& m) const {
    const auto& c = env_.cfg->theme().controlCenter;
    switch (m.kind) {
    case Kind::Circle: return m.rect.w * 0.5f;
    case Kind::Tile:
    case Kind::Button: return m.rect.h * 0.5f; // капсула
    case Kind::Slider: return pt(c.cell * c.sliderRadius);
    default: return pt(c.cell * c.moduleRadius);
    }
}

bool ControlCenter::isOn(Id id) const {
    switch (id) {
    case Id::WiFi: {
        if (!svc_.net) return false;
        auto s = svc_.net->state();
        return s.hasWifi ? s.wifiOn : s.online; // нет Wi-Fi-модуля — плитка «Сеть» горит при наличии интернета
    }
    case Id::Bluetooth: return svc_.net && svc_.net->state().bluetoothOn;
    case Id::Appearance: return systemDark();
    case Id::Focus: return doNotDisturb();
    default: return false;
    }
}

void ControlCenter::syncOn(bool snap) {
    const auto& toggle = env_.cfg->motion().controlCenter.toggle;
    for (auto& m : modules_) {
        double target = isOn(m.id) ? 1.0 : 0.0;
        if (snap) m.on.snap(target);
        else if (m.on.target() != target) m.on.setTarget(target, toggle);
    }
}

bool ControlCenter::tickContent(double dt) {
    // Переход панель ↔ сетка по линейному времени и измеренной кривой [M]
    bool anim = false;
    {
        const auto& mo = env_.cfg->motion().controlCenter;
        const double goal = detail_ != Id::None ? 1.0 : 0.0;
        if (detailClock_ != goal) {
            const double step = dt / std::max(0.05, mo.detailDuration);
            detailClock_ = goal > detailClock_ ? std::min(goal, detailClock_ + step) : std::max(goal, detailClock_ - step);
            const double p = detailProgress();
            const double f = detailCurve(p);
            detailT_.snap(detailOpening() ? f : 1.0 - f);
            anim = true;
        }
    }
    anim |= detailKnobGlass_.step(dt);
    anim |= endBounceTick(detailEndScale_, detailEndPhase_, dt);
    for (auto& m : modules_) {
        anim |= m.press.step(dt);
        anim |= m.on.step(dt);
        anim |= m.knobGlass.step(dt);
        anim |= endBounceTick(m.endScale, m.endPhase, dt);
        if (m.hoverWait > 0) {
            m.hoverWait -= dt;
            if (m.hoverWait <= 0) {
                const auto& mo = env_.cfg->motion().controlCenter;
                m.hover.setTarget(m.hoverGoal ? 1.0 : 0.0, m.hoverGoal ? mo.hoverIn : mo.hoverOut);
            }
            anim = true;
        }
        anim |= m.hover.step(dt);
    }
    // Панель закрылась до конца — больше её не рисуем
    if (detail_ == Id::None && detailShown_ != Id::None && detailT_.value() < 0.002 && detailT_.resting()) {
        detailShown_ = Id::None;
        updateHitRegion();
        anim = true;
    }
    return anim;
}

// ───────────────────────────── стекло ─────────────────────────────

void ControlCenter::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    if (modules_.empty()) buildLayout();
    const GlassStyle& gs = env_.cfg->controlGlass();
    const auto& mo = env_.cfg->motion().controlCenter;
    const float k = (float)mo.appearScale;
    const float s = k + (1.0f - k) * a;
    const float t = detailShown_ != Id::None ? (float)std::clamp(detailT_.value(), 0.0, 1.2) : 0.0f;
    const float gridA = detailShown_ != Id::None ? gridAlpha(t) : 1.0f;
    for (auto& m : modules_) {
        // Модуль, из которого растёт подробная панель, рисуется самой панелью
        if (detailShown_ != Id::None && m.id == detailShown_) continue;
        if (gridA <= 0.002f) continue;
        RectF r = animated(m.rect, a);
        // Нажатие: Liquid Glass чуть «вдавливается» к центру модуля
        const float ps = 1.0f - (1.0f - (float)mo.pressScale) * (float)m.press.value();
        r = RectF{r.cx() - r.w * ps * 0.5f, r.cy() - r.h * ps * 0.5f, r.w * ps, r.h * ps};
        const GlassGlow glow = glowFor(m);
        glassShape(rtv, w, h, bg, gs, r, radiusOf(m) * s * ps, a * gridA, a, &glow);
    }
    if (detailShown_ != Id::None) {
        RectF r = animated(detailShape(std::min(t, 1.0f)), a);
        const float rad = pt(env_.cfg->theme().controlCenter.cell * env_.cfg->theme().controlCenter.sliderRadius) * s;
        float from = 0;
        for (auto& m : modules_)
            if (m.id == detailShown_) from = radiusOf(m) * s;
        glassShape(rtv, w, h, bg, gs, r, lerpf(from, rad, std::clamp(t, 0.0f, 1.0f)), a, a);
    }
}

// Свечение изнутри [A] WWDC25 «Meet Liquid Glass», [M] Mac пользователя: под курсором модуль ровно светлеет
// по всей площади (пятна у курсора нет), при нажатии — сильнее
GlassGlow ControlCenter::glowFor(const Module& m) const {
    const auto& c = env_.cfg->theme().controlCenter;
    const float hv = (float)std::clamp(m.hover.value(), 0.0, 1.0), pr = (float)std::clamp(m.press.value(), 0.0, 1.0);
    GlassGlow g;
    g.amount = c.hoverGlow * hv + (c.pressGlow - c.hoverGlow * hv) * pr;
    return g;
}

void ControlCenter::setHover(int idx, POINT) {
    // Ручка ползунка — сразу (hover_), свечение и «›» — через hoverDelay (как в Tahoe)
    if (idx == hover_) return;
    hover_ = idx;
    const double delay = env_.cfg->motion().controlCenter.hoverDelay;
    for (size_t i = 0; i < modules_.size(); ++i) {
        Module& m = modules_[i];
        const bool goal = (int)i == idx;
        if (goal == m.hoverGoal) continue;
        m.hoverGoal = goal;
        m.hoverWait = delay;
    }
    invalidate();
}

// ───────────────────────────── отрисовка ─────────────────────────────

void ControlCenter::symbol(ID2D1DeviceContext* d2d, const char* name, float cx, float cy, float sizePx, D2D1_COLOR_F c,
                           DWRITE_FONT_WEIGHT w, bool add) {
    brush_->SetColor(c);
    if (add) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    design().drawSymbol(d2d, name, D2D1::Point2F(cx, cy + pt(env_.cfg->theme().controlCenter.symbolDY)), sizePx, brush_.Get(), w);
    if (add) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
}

void ControlCenter::bluetoothRune(ID2D1DeviceContext* d2d, float cx, float cy, float sizePx, D2D1_COLOR_F c) {
    brush_->SetColor(c);
    drawBluetoothRune(d2d, env_.dev->d2dFactory.Get(), brush_.Get(), cx, cy + pt(env_.cfg->theme().controlCenter.symbolDY), sizePx);
}

void ControlCenter::textAt(ID2D1DeviceContext* d2d, const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, float x, float baseline,
                           float maxW, D2D1_COLOR_F c, float animScale, bool add) {
    if (s.empty()) return;
    Font f = design().font(sizePt, scale() * animScale, w);
    auto lay = design().layout(f, s, std::max(1.0f, maxW), f.lineHeight * 2);
    if (!lay) return;
    ComPtr<IDWriteInlineObject> dots;
    env_.dev->dwrite->CreateEllipsisTrimmingSign(f.format.Get(), &dots);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    lay->SetTrimming(&trim, dots.Get());
    DWRITE_LINE_METRICS lm{};
    UINT32 lines = 0;
    lay->GetLineMetrics(&lm, 1, &lines);
    DWRITE_TEXT_METRICS tm{};
    lay->GetMetrics(&tm);
    brush_->SetColor(c);
    // «Светится» поверх стекла: цвет прибавляется к стеклу (plus-lighter) — на оранжевом текст тёплый, на синем холодный
    if (add) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    d2d->DrawTextLayout(D2D1::Point2F(x, baseline - (tm.top + lm.baseline)), lay.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    if (add) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
}

void ControlCenter::drawSliderTrack(ID2D1DeviceContext* d2d, float x0, float x1, float y, float th, float v, bool enabled, float a,
                                    float knob, float knobW, float knobH, float glass) {
    const VibrantColors& V = env_.cfg->vibrant(lightText_);
    brush_->SetColor(withAlpha(V.track, a));
    d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y - th / 2, x1, y + th / 2), th / 2, th / 2), brush_.Get());
    if (!enabled) return;
    brush_->SetColor(withAlpha(V.trackFill, a));
    const float t = std::clamp(v, 0.0f, 1.0f);
    float fx = x0 + (x1 - x0) * t;
    d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y - th / 2, std::max(fx, x0 + th), y + th / 2), th / 2, th / 2), brush_.Get());
    if (knob <= 0.001f || knobW <= 0) return;
    // [M] Ручка под курсором — белая «таблетка» у конца заливки: на 100 % её правый край совпадает с концом полосы
    const float kx = x0 + knobW / 2 + (x1 - x0 - knobW) * t;
    const float g = std::clamp(glass, 0.0f, 1.0f);
    // [M] Зажатый ползунок: таблетка вырастает в стеклянный скруглённый прямоугольник (центр тот же) — ровно светлее
    // плитки, с подсветкой боков; белая заливка полосы под ним приглушена (стекло «впитывает» её).
    // Размеры и силы — theme.controlCenter.knobPress*. Переход — плавный рост формы и перекрёстное растворение
    const auto& c = env_.cfg->theme().controlCenter;
    const float gw = knobW + (pt(c.knobPressWidth) - knobW) * g, gh = knobH + (pt(c.knobPressHeight) - knobH) * g;
    const float gr = knobH / 2 + (pt(c.knobPressRadius) - knobH / 2) * g;
    const D2D1_ROUNDED_RECT shape = D2D1::RoundedRect(D2D1::RectF(kx - gw / 2, y - gh / 2, kx + gw / 2, y + gh / 2), gr, gr);
    if (g > 0.001f) {
        // Белая заливка полосы под стеклом чуть приглушается (250 → 238)
        d2d->PushAxisAlignedClip(D2D1::RectF(kx - gw / 2, y - th / 2, kx + gw / 2, y + th / 2), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        brush_->SetColor(withAlpha(V.track, a * g * c.knobPressDim));
        d2d->FillRoundedRectangle(shape, brush_.Get());
        d2d->PopAxisAlignedClip();
        // Само стекло: одна заливка горизонтальным градиентом — яркие бока, мягко гаснущие внутрь, ровная середина;
        // сверху и снизу подсветки нет (как у Mac: свет ловят только левая и правая грани)
        ComPtr<ID2D1GradientStopCollection> stops;
        const float fill = a * g * c.knobPressFill, edgeA = a * g * c.knobPressEdge;
        const float fade = std::clamp(pt(3.0f) / std::max(gw, 1.0f), 0.05f, 0.45f); // ширина спада ~3 pt
        const D2D1_GRADIENT_STOP gs[4] = {{0.0f, D2D1::ColorF(1, 1, 1, edgeA)}, {fade, D2D1::ColorF(1, 1, 1, fill)},
                                           {1.0f - fade, D2D1::ColorF(1, 1, 1, fill)}, {1.0f, D2D1::ColorF(1, 1, 1, edgeA)}};
        d2d->CreateGradientStopCollection(gs, 4, &stops);
        ComPtr<ID2D1LinearGradientBrush> glassBrush;
        d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(kx - gw / 2, y), D2D1::Point2F(kx + gw / 2, y)),
                                       stops.Get(), &glassBrush);
        if (glassBrush) d2d->FillRoundedRectangle(shape, glassBrush.Get());
        else {
            brush_->SetColor(withAlpha(Color{1, 1, 1, 1}, fill));
            d2d->FillRoundedRectangle(shape, brush_.Get());
        }
    }
    if (g < 0.999f) {
        brush_->SetColor(withAlpha(V.knob, a * knob * (1.0f - g)));
        d2d->FillRoundedRectangle(shape, brush_.Get());
    }
}

void ControlCenter::drawContent(ID2D1DeviceContext* d2d, float a) {
    if (modules_.empty()) buildLayout();
    if (artworkSerial_ == 0 && svc_.media) decodeArtwork();
    const float t = detailShown_ != Id::None ? (float)std::clamp(detailT_.value(), 0.0, 1.0) : 0.0f;
    const float gridA = detailShown_ != Id::None ? gridAlpha(t) : 1.0f;
    const float srcA = detailShown_ != Id::None ? sourceAlpha(t) : 1.0f;
    if (gridA > 0.002f || srcA > 0.002f) drawModules(d2d, a, gridA);
    if (detailShown_ != Id::None) drawDetail(d2d, a, t);
}

void ControlCenter::drawModules(ID2D1DeviceContext* d2d, float a0, float gridA) {
    const auto& c = env_.cfg->theme().controlCenter;
    const auto& mo = env_.cfg->motion().controlCenter;
    const Palette& light = env_.cfg->theme().light; // символ в белом круге — цвета светлого оформления
    const auto SEMI = DWRITE_FONT_WEIGHT_SEMI_BOLD, MEDIUM = DWRITE_FONT_WEIGHT_MEDIUM;
    ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};

    // [M] Содержимое плитки-источника включается лишь на последней десятой пути, когда панель уже встала на её место:
    // до этого роль содержимого играет содержимое самой панели, которое едет вместе с формой (у ползунков это те же
    // заголовок и полоса). Плитка далеко внизу («Дисплей», «Звук») иначе показывала свой текст, пока панель ещё ехала
    const float tDetail = detailShown_ != Id::None ? (float)std::clamp(detailT_.value(), 0.0, 1.0) : 0.0f;
    const float srcA = detailShown_ != Id::None ? sourceAlpha(tDetail) : 1.0f;
    for (size_t i = 0; i < modules_.size(); ++i) {
        const Module& m = modules_[i];
        const bool source = detailShown_ != Id::None && m.id == detailShown_;
        if (source && srcA <= 0.002f) continue;
        const float a = a0 * (source ? srcA : gridA);
        const VibrantColors& V = env_.cfg->vibrant(lightText_);
        D2D1_COLOR_F text = withAlpha(V.label, a), sub = withAlpha(V.tileSubtitle, a), dim = withAlpha(V.tertiary, a);
        D2D1_COLOR_F glyph = withAlpha(V.glyph, a);
        const bool add = V.plusLighter;
        const float hv = (float)std::clamp(m.hover.value(), 0.0, 1.0);
        RectF r = animated(m.rect, a0);
        // Нажатие «вдавливает» и содержимое — вместе со стеклом
        const float ps = 1.0f - (1.0f - (float)mo.pressScale) * (float)m.press.value();
        r = RectF{r.cx() - r.w * ps * 0.5f, r.cy() - r.h * ps * 0.5f, r.w * ps, r.h * ps};
        const float s = r.w / std::max(1.0f, m.rect.w); // общий масштаб анимаций
        auto P = [&](float v) { return pt(v) * s; };
        const float onT = (float)std::clamp(m.on.value(), 0.0, 1.0);
        switch (m.kind) {
        case Kind::Circle: {
            const char* g = m.id == Id::Overview ? "rectangle.3.group"
                          : m.id == Id::Project ? "rectangle.on.rectangle"
                          : m.id == Id::Calculator ? "plus.forwardslash.minus"
                          : "camera.viewfinder";
            if (m.id == Id::Screenshot) {
                // [M] Tahoe рисует camera.viewfinder «иерархически»: уголки — вторичным слоем (тусклее), камера — основным.
                // В шрифте символ один, поэтому весь — тусклым, а середину (камеру, без уголков) — поверх обычным цветом
                symbol(d2d, g, r.cx(), r.cy(), P(c.glyph), withAlpha(V.glyphSecondary, a), MEDIUM);
                const D2D1_SIZE_F ink = design().symbolSize(g, P(c.glyph), MEDIUM);
                const float dy = pt(c.symbolDY);
                d2d->PushAxisAlignedClip(D2D1::RectF(r.cx() - ink.width * 0.34f, r.cy() + dy - ink.height * 0.34f, r.cx() + ink.width * 0.34f,
                                                     r.cy() + dy + ink.height * 0.34f),
                                         D2D1_ANTIALIAS_MODE_ALIASED);
                symbol(d2d, g, r.cx(), r.cy(), P(c.glyph), glyph, MEDIUM);
                d2d->PopAxisAlignedClip();
            } else {
                symbol(d2d, g, r.cx(), r.cy(), P(c.glyph), glyph, MEDIUM);
            }
            break;
        }
        case Kind::Tile: {
            // Круг со значком: включено — белый круг и цветной символ, выключено — полупрозрачный круг.
            // Переход плавный: круг «наливается» белым, символ перекрашивается
            const float ic = P(c.iconCircle);
            const float pad = (r.h - ic) * 0.5f;
            const float cx = r.x + pad + ic / 2, cy = r.cy();
            D2D1_COLOR_F offFill = withAlpha(V.fill, a);
            D2D1_COLOR_F fill{lerpf(offFill.r, 1, onT), lerpf(offFill.g, 1, onT), lerpf(offFill.b, 1, onT), lerpf(offFill.a, a, onT)};
            brush_->SetColor(fill);
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), ic / 2, ic / 2), brush_.Get());
            Color accentC = m.id == Id::Focus ? light.indigo : m.id == Id::Appearance ? light.label : light.blue;
            D2D1_COLOR_F accent = withAlpha(accentC, a);
            D2D1_COLOR_F gc{lerpf(glyph.r, accent.r, onT), lerpf(glyph.g, accent.g, onT), lerpf(glyph.b, accent.b, onT), lerpf(glyph.a, accent.a, onT)};
            std::wstring t1, t2;
            switch (m.id) {
            case Id::WiFi:
                symbol(d2d, net.hasWifi || !net.online ? "wifi" : "network", cx, cy, P(c.tileSymbol), gc);
                if (net.hasWifi) {
                    t1 = L"Wi-Fi";
                    t2 = !net.wifiOn ? L"Выкл." : !net.ssid.empty() ? net.ssid : L"Нет сети";
                } else {
                    t1 = L"Сеть";
                    t2 = net.online ? L"Подключено" : L"Нет подключения";
                }
                break;
            case Id::Bluetooth:
                bluetoothRune(d2d, cx, cy, P(c.tileSymbol), net.hasBluetooth ? gc : dim);
                t1 = L"Bluetooth";
                t2 = !net.hasBluetooth ? L"Недоступно" : isOn(Id::Bluetooth) ? L"Вкл." : L"Выкл.";
                break;
            case Id::Appearance:
                symbol(d2d, "circle.lefthalf.filled", cx, cy, P(c.tileSymbol), gc);
                t1 = L"Тема";
                t2 = isOn(Id::Appearance) ? L"Тёмная" : L"Светлая";
                break;
            default:
                symbol(d2d, "moon.fill", cx, cy, P(c.tileSymbol), gc);
                // Как в Tahoe: без режима — просто «Фокус», с режимом — его название и «Вкл.»
                t1 = isOn(Id::Focus) ? L"Не беспокоить" : L"Фокус";
                t2 = isOn(Id::Focus) ? L"Вкл." : L"";
                break;
            }
            float tx = r.x + P(c.tileTextX);
            float tw = r.right() - tx - P(6.6f);
            // Длинный заголовок — на две строки, а всё вместе — по центру плитки (как «Do Not / Disturb / On» в Tahoe)
            Font tf = design().font(c.titleSize, scale() * s, SEMI);
            std::wstring line1 = t1, line2;
            if (design().measure(tf, t1) > tw) {
                size_t sp = t1.rfind(L' ');
                while (sp != std::wstring::npos && sp > 0 && design().measure(tf, t1.substr(0, sp)) > tw) sp = t1.rfind(L' ', sp - 1);
                if (sp != std::wstring::npos && sp > 0) {
                    line1 = t1.substr(0, sp);
                    line2 = t1.substr(sp + 1);
                }
            }
            if (t2.empty() && line2.empty()) {
                // Одна строка — по центру плитки (по высоте заглавных)
                textAt(d2d, t1, c.titleSize, SEMI, tx, r.cy() + P(c.titleSize * 0.35f), tw, text, s, add);
            } else if (line2.empty()) {
                textAt(d2d, t1, c.titleSize, SEMI, tx, r.y + P(c.titleBaseline), tw, text, s, add);
                textAt(d2d, t2, c.subtitleSize, MEDIUM, tx, r.y + P(c.subtitleBaseline), tw, sub, s, add);
            } else {
                const float lh = P(c.titleSize * 1.18f);
                const float shift = lh * 0.5f; // три строки вместо двух — поднимаем на половину строки
                textAt(d2d, line1, c.titleSize, SEMI, tx, r.y + P(c.titleBaseline) - shift, tw, text, s, add);
                textAt(d2d, line2, c.titleSize, SEMI, tx, r.y + P(c.titleBaseline) - shift + lh, tw, text, s, add);
                textAt(d2d, t2, c.subtitleSize, MEDIUM, tx, r.y + P(c.subtitleBaseline) + lh - shift, tw, sub, s, add);
            }
            // [M] Под курсором у плиток с подробной панелью проявляется «›» — по центру по высоте, у правого края
            if (hv > 0.002f && m.id != Id::Appearance)
                symbol(d2d, "chevron.right", r.right() - P(c.chevronRightX), r.cy(), P(c.chevronSize), withAlpha(V.chevron, a * hv),
                       DWRITE_FONT_WEIGHT_MEDIUM, add);
            break;
        }
        case Kind::Square: {
            MediaState md = svc_.media ? svc_.media->state() : MediaState{};
            float pad = P(c.npPad), art = P(c.npArt);
            RectF ar{r.x + pad, r.y + pad, art, art};
            float artR = P(7.7f);
            if (artwork_ && md.has) {
                ComPtr<ID2D1RoundedRectangleGeometry> clip;
                env_.dev->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(ar), artR, artR), &clip);
                ComPtr<ID2D1Layer> layer;
                d2d->CreateLayer(&layer);
                d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                     D2D1::IdentityMatrix(), a),
                               layer.Get());
                d2d->DrawBitmap(artwork_.Get(), toD2D(ar), 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                d2d->PopLayer();
            } else {
                brush_->SetColor(withAlpha(V.placeholder, a));
                d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(ar), artR, artR), brush_.Get());
            }
            float tw = r.w - pad * 2;
            float base = r.y + P(c.npTitleBaseline);
            // [A] русская macOS: без музыки — «Не исполняется»
            textAt(d2d, md.has && !md.title.empty() ? md.title : L"Не исполняется", c.titleSize, SEMI, r.x + pad, base, tw, text, s, add);
            if (md.has) textAt(d2d, md.artist, c.subtitleSize, MEDIUM, r.x + pad, base + P(14.3f), tw, sub, s, add);
            float cy = r.y + P(c.npControlsY), cx = r.cx();
            // Без музыки кнопки «светятся» слабо (как в Tahoe), с музыкой — белые
            D2D1_COLOR_F gc = md.has ? glyph : dim;
            symbol(d2d, "backward.fill", cx - P(c.npSkipDX), cy, P(c.npSkip), gc, DWRITE_FONT_WEIGHT_SEMI_BOLD, !md.has && add);
            symbol(d2d, md.playing ? "pause.fill" : "play.fill", cx, cy, P(c.npPlay), md.has ? glyph : sub, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                   !md.has && add);
            symbol(d2d, "forward.fill", cx + P(c.npSkipDX), cy, P(c.npSkip), gc, DWRITE_FONT_WEIGHT_SEMI_BOLD, !md.has && add);
            break;
        }
        case Kind::Slider: {
            bool display = m.id == Id::Display;
            float v = display ? (svc_.brightness ? svc_.brightness->brightness() : 0.5f)
                              : (svc_.audio ? (svc_.audio->muted() ? 0.0f : svc_.audio->volume()) : 0.5f);
            bool enabled = display ? (svc_.brightness && svc_.brightness->supported()) : (svc_.audio != nullptr);
            D2D1_COLOR_F tc = enabled ? text : dim;
            D2D1_COLOR_F ic = enabled ? glyph : dim;
            // [M] подскок значка на том конце, до которого довели ручку
            const float endK = (float)std::clamp(m.endScale.value(), -0.5, 1.0);
            const float endL = 1.0f + (m.endSide < 0 ? endK : 0.0f), endR = 1.0f + (m.endSide > 0 ? endK : 0.0f);
            textAt(d2d, display ? L"Дисплей" : L"Звук", c.titleSize, SEMI, r.x + P(c.sliderTitleX), r.y + P(c.sliderTitleBaseline),
                   r.w - P(c.sliderTitleX) * 2, tc, s, add);
            // «›» — на высоте заголовка (по середине заглавных)
            if (hv > 0.002f)
                symbol(d2d, "chevron.right", r.right() - P(c.chevronRightX), r.y + P(c.sliderTitleBaseline - c.titleSize * 0.36f),
                       P(c.chevronSize), withAlpha(V.chevron, a * hv), DWRITE_FONT_WEIGHT_MEDIUM, add);
            float ty = r.y + P(c.trackY);
            float tx0 = r.x + P(display ? c.trackStart : c.soundTrackStart);
            float tx1 = r.right() - P(display ? c.trackEndInset : c.soundTrackEndInset);
            if (display) {
                symbol(d2d, "sun.min.fill", r.x + P(c.sliderIconX), ty, P(c.sliderIconSmall) * endL, ic);
                symbol(d2d, "sun.max.fill", r.right() - P(c.sliderIconRightX), ty, P(c.sliderIconBig) * endR, ic);
            } else {
                symbol(d2d, svc_.audio && svc_.audio->muted() ? "speaker.slash.fill" : "speaker.fill", r.x + P(c.speakerIconX), ty,
                       P(c.speakerSmall) * endL, ic);
                symbol(d2d, "speaker.wave.3.fill", r.right() - P(c.soundIconRightX), ty, P(c.speakerBig) * endR, ic);
                // Кнопка выхода звука справа (как в Tahoe) — открывает список устройств
                const float bx = r.right() - P(c.outputButtonX), bd = P(c.outputButtonSize);
                brush_->SetColor(withAlpha(V.button, a));
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, ty), bd / 2, bd / 2), brush_.Get());
                symbol(d2d, "airplayaudio", bx, ty, P(c.outputButtonGlyph), ic, DWRITE_FONT_WEIGHT_MEDIUM);
            }
            // Ручка — сразу, пока курсор над модулем или тянут ползунок; зажатая — стеклянный кружок (пружина press)
            const bool knob = (int)i == hover_ || (dragging_ && dragSlider_ == m.id);
            drawSliderTrack(d2d, tx0, tx1, ty, P(c.trackHeight), v, enabled, a, knob ? 1.0f : 0.0f, P(c.knobWidth), P(c.knobHeight),
                            (float)std::clamp(m.knobGlass.value(), 0.0, 1.0));
            break;
        }
        case Kind::Button: {
            // [A] русская macOS: «Изменить настройки» («Edit Controls»); текст «светится» поверх стекла
            Font f = design().font(c.editTextSize, scale() * s, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
            brush_->SetColor(sub);
            if (add) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
            design().drawText(d2d, f, L"Изменить настройки", toD2D(r), brush_.Get());
            if (add) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
            break;
        }
        }
    }
}

// ───────────────────────────── подробные панели ─────────────────────────────

void ControlCenter::openDetail(Id id) {
    for (auto& m : modules_)
        if (m.id == id) detailFrom_ = m.rect;
    detail_ = detailShown_ = id;
    if (svc_.devices) {
        if (id == Id::WiFi) svc_.devices->request(DeviceLists::WiFi);
        if (id == Id::Bluetooth) svc_.devices->request(DeviceLists::Bluetooth);
        if (id == Id::Sound) svc_.devices->request(DeviceLists::Audio);
    }
    buildRows();
    if (detailClock_ >= 1.0) detailClock_ = 0.0; // с нуля (повторное раскрытие); с середины — продолжаем
    updateHitRegion();
    invalidate();
}

void ControlCenter::closeDetail() {
    if (detail_ == Id::None) return;
    detail_ = Id::None;
    // возврат идёт по часам от текущего положения
    rowPressed_ = -1;
    rowHover_ = -1;
    detailSliderHover_ = -1;
    detailSliderDrag_ = false;
    detailKnobGlass_.snap(0);
    invalidate();
}

bool ControlCenter::navigateBack() {
    if (detail_ == Id::None) return false;
    closeDetail();
    return true;
}

// Подскок значка на конце ползунка [M]: срабатывает, когда ручку дотянули до края (значение пришло к 0 или 1
// не с края). Фаза 1 — рост к amplitude, фаза 2 — возврат к 0 с просадкой; одиночный, пока ручку не увели и не вернули
void ControlCenter::endBounceOnValue(Spring& scale, int& phase, int& side, float& lastV, float v, bool dragging) {
    const auto& mo = env_.cfg->motion().controlCenter;
    const bool atEnd = v >= 0.999f || v <= 0.001f;
    const bool wasAtEnd = lastV >= 0.999f || lastV <= 0.001f;
    if (dragging && atEnd && !wasAtEnd && lastV >= 0.0f && mo.endBounceAmplitude > 0.0) {
        side = v >= 0.5f ? 1 : -1;
        scale.snap(0.0);
        scale.setTarget(mo.endBounceAmplitude, mo.endBounceUp);
        phase = 1;
        invalidate();
    }
    lastV = v;
}

bool ControlCenter::endBounceTick(Spring& scale, int& phase, double dt) {
    if (phase == 0) return false;
    const auto& mo = env_.cfg->motion().controlCenter;
    bool anim = scale.step(dt);
    if (phase == 1 && scale.value() >= mo.endBounceAmplitude * 0.9) {
        scale.setTarget(0.0, mo.endBounceDown);
        phase = 2;
        anim = true;
    }
    if (phase == 2 && scale.resting()) phase = 0;
    return anim;
}

void ControlCenter::testOpenDetail(Id id) {
    if (id == Id::None) closeDetail();
    else openDetail(id);
}

void ControlCenter::testDetailSlider(UINT msg, float t) {
    const auto& d = env_.cfg->theme().controlCenter.detail;
    const RectF r = detailRect();
    for (auto& row : rows_) {
        if (row.type != Row::Type::Slider) continue;
        const float x0 = r.x + pt(d.padX) + pt(18), x1 = r.right() - pt(d.padX) - pt(22);
        POINT p{(LONG)std::round(x0 + (x1 - x0) * t), (LONG)std::round(r.y + pt(row.y + row.h * 0.5f))};
        testMode_ = true;
        onMouse(msg, p);
        return;
    }
}

void ControlCenter::buildRows() {
    const auto& d = env_.cfg->theme().controlCenter.detail;
    rows_.clear();
    auto add = [&](Row r) {
        switch (r.type) {
        case Row::Type::Header: r.h = d.headerHeight; break;
        case Row::Type::Section: r.h = d.sectionHeight; break;
        case Row::Type::Item: r.h = d.itemHeight; break;
        case Row::Type::Separator: r.h = d.separatorHeight; break;
        case Row::Type::Footer: r.h = d.footerHeight; break;
        case Row::Type::Slider: r.h = d.sliderHeight; break;
        }
        rows_.push_back(std::move(r));
    };
    auto item = [&](std::wstring title, std::string sym, bool on, std::function<void()> act, bool lock = false) {
        Row r{Row::Type::Item, std::move(title), std::move(sym), on};
        r.action = std::move(act);
        r.accessoryLock = lock;
        add(std::move(r));
    };
    auto footer = [&](std::wstring title, std::function<void()> act) {
        Row r{Row::Type::Footer, std::move(title)};
        r.action = std::move(act);
        add(std::move(r));
    };
    auto header = [&](std::wstring title, bool toggle, bool on, std::function<void()> act) {
        Row r{Row::Type::Header, std::move(title), "", on, toggle};
        r.action = std::move(act);
        add(std::move(r));
    };
    auto section = [&](std::wstring title) { add(Row{Row::Type::Section, std::move(title)}); };
    auto sep = [&] { add(Row{Row::Type::Separator}); };
    auto openSettings = [this](const wchar_t* uri) {
        return [this, u = std::wstring(uri)] {
            hide();
            openShellPath(u);
        };
    };
    ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};
    switch (detail_ == Id::None ? detailShown_ : detail_) {
    case Id::WiFi: {
        header(L"Wi-Fi", net.hasWifi, net.wifiOn, [this, net] {
            if (svc_.net) svc_.net->setWifi(!net.wifiOn);
        });
        if (net.hasWifi && net.wifiOn && svc_.devices) {
            auto list = svc_.devices->wifi();
            bool known = false, other = false;
            int n = 0;
            for (auto& w : list) {
                if (n >= d.maxItems) break;
                const bool isKnown = w.connected || !w.profile.empty();
                if (isKnown && !known) {
                    section(L"Известные сети");
                    known = true;
                }
                if (!isKnown && !other) {
                    section(L"Другие сети");
                    other = true;
                }
                item(w.ssid, "wifi", w.connected,
                     [this, w] {
                         if (w.connected) return;
                         if (!w.profile.empty() && svc_.devices) svc_.devices->connectWifi(w);
                         else {
                             // Новая сеть — пароль вводят в системном окне выбора сетей Windows
                             hide();
                             openShellPath(L"ms-availablenetworks:");
                         }
                     },
                     w.secured);
                ++n;
            }
            if (list.empty()) section(L"Поиск сетей…");
        }
        sep();
        footer(L"Другие сети…", openSettings(L"ms-availablenetworks:"));
        footer(L"Настройки Wi-Fi…", openSettings(L"ms-settings:network-wifi"));
        break;
    }
    case Id::Bluetooth: {
        header(L"Bluetooth", net.hasBluetooth, net.bluetoothOn, [this, net] {
            if (svc_.net) svc_.net->setBluetooth(!net.bluetoothOn);
        });
        if (net.bluetoothOn && svc_.devices) {
            auto list = svc_.devices->bluetooth();
            if (!list.empty()) section(L"Устройства");
            int n = 0;
            for (auto& b : list) {
                if (n++ >= d.maxItems) break;
                item(b.name, b.symbol, b.connected, openSettings(L"ms-settings:bluetooth"));
            }
        }
        sep();
        footer(L"Настройки Bluetooth…", openSettings(L"ms-settings:bluetooth"));
        break;
    }
    case Id::Sound: {
        header(L"Звук", false, false, nullptr);
        add(Row{Row::Type::Slider});
        if (svc_.devices) {
            auto list = svc_.devices->outputs();
            if (!list.empty()) section(L"Выход");
            int n = 0;
            for (auto& o : list) {
                if (n++ >= d.maxItems) break;
                item(o.name, "speaker.wave.2.fill", o.isDefault, [this, o] {
                    if (svc_.devices) svc_.devices->setDefaultOutput(o.id);
                    buildRows();
                    invalidate();
                });
            }
        }
        sep();
        footer(L"Настройки звука…", openSettings(L"ms-settings:sound"));
        break;
    }
    case Id::Display: {
        header(L"Дисплей", false, false, nullptr);
        if (svc_.brightness && svc_.brightness->supported()) add(Row{Row::Type::Slider});
        item(L"Тёмная тема", "circle.lefthalf.filled", systemDark(), [this] {
            setSystemDark(!systemDark());
            buildRows();
            syncOn(false);
            invalidate();
        });
        item(L"Ночной свет", "moon.fill", false, openSettings(L"ms-settings:nightlight"));
        sep();
        footer(L"Настройки дисплея…", openSettings(L"ms-settings:display"));
        break;
    }
    case Id::Focus: {
        header(L"Фокус", false, false, nullptr);
        item(L"Не беспокоить", "moon.fill", doNotDisturb(), [this] {
            setDoNotDisturb(!doNotDisturb());
            buildRows();
            syncOn(false);
            invalidate();
        });
        sep();
        footer(L"Настройки уведомлений…", openSettings(L"ms-settings:notifications"));
        break;
    }
    default: break;
    }
    // Панель не выше самого Пункта управления: лишние строки списка убираем с конца (весь список — «Другие сети…»
    // и «Настройки…»), раздел без строк — тоже. Иначе нижние строки рисовались за краем стекла
    if (height_ > 0) {
        const auto& c = env_.cfg->theme().controlCenter;
        const float maxPt = height_ / scale() - c.editGap - c.editHeight;
        auto total = [&] {
            float h = d.padTop + d.padBottom;
            for (auto& r : rows_) h += r.h;
            return h;
        };
        while (total() > maxPt) {
            auto last = std::find_if(rows_.rbegin(), rows_.rend(), [](const Row& r) { return r.type == Row::Type::Item; });
            if (last == rows_.rend()) break;
            rows_.erase(std::next(last).base());
            for (size_t i = 0; i < rows_.size(); ++i) {
                const bool empty = rows_[i].type == Row::Type::Section && rows_[i].title.find(L'…') == std::wstring::npos &&
                                   (i + 1 >= rows_.size() || rows_[i + 1].type != Row::Type::Item);
                if (empty) {
                    rows_.erase(rows_.begin() + i);
                    break;
                }
            }
        }
    }
    float y = d.padTop;
    for (auto& r : rows_) {
        r.y = y;
        y += r.h;
    }
}

float ControlCenter::detailHeightPt() const {
    const auto& d = env_.cfg->theme().controlCenter.detail;
    float h = d.padTop + d.padBottom;
    for (auto& r : rows_) h += r.h;
    return h;
}

RectF ControlCenter::detailRect() const {
    // Подробная панель — во всю ширину Пункта управления, сверху; не выше самой сетки
    const float maxH = height_ - pt(env_.cfg->theme().controlCenter.editGap) - pt(env_.cfg->theme().controlCenter.editHeight);
    return RectF{0, 0, width_, std::min(pt(detailHeightPt()), maxH)};
}

double ControlCenter::detailProgress() const { return detailOpening() ? detailClock_ : 1.0 - detailClock_; }

float ControlCenter::detailCurve(double p) const {
    const auto& mo = env_.cfg->motion().controlCenter;
    p = std::clamp(p, 0.0, 1.0);
    auto sig = [&](double x) { return 1.0 / (1.0 + std::exp(-mo.detailCurveSteep * (x - mo.detailCurveCentre))); };
    const double lin = std::clamp(mo.detailCurveLinear, 0.0, 1.0);
    const double raw = lin * p + (1.0 - lin) * (sig(p) - sig(0.0));
    const double full = lin + (1.0 - lin) * (sig(1.0) - sig(0.0));
    return (float)std::clamp(raw / std::max(full, 1e-6), 0.0, 1.0);
}

static float smooth01(double x) {
    const double c = std::clamp(x, 0.0, 1.0);
    return (float)(c * c * (3.0 - 2.0 * c));
}

RectF ControlCenter::detailShape(float t) const {
    // [M] Размер идёт по кривой (t), положение (верхний левый угол) переезжает между detailPosStart и detailPosEnd
    // доли времени — в обе стороны: при раскрытии панель сначала растёт на месте плитки, при возврате сжимается на месте
    const auto& mo = env_.cfg->motion().controlCenter;
    const RectF from = detailFrom_, to = detailRect();
    const float tc = std::clamp(t, 0.0f, 1.0f);
    const float pPos = smooth01((detailProgress() - mo.detailPosStart) / std::max(0.01, mo.detailPosEnd - mo.detailPosStart));
    const float tPos = detailOpening() ? pPos : 1.0f - pPos;
    return RectF{from.x + (to.x - from.x) * tPos, from.y + (to.y - from.y) * tPos, from.w + (to.w - from.w) * tc,
                 from.h + (to.h - from.h) * tc};
}

float ControlCenter::gridAlpha(float) const {
    const auto& mo = env_.cfg->motion().controlCenter;
    const double p = detailProgress();
    // Раскрытие: сетка гаснет за первую треть времени; возврат: проявляется вместе с приходом панели к плитке
    return detailOpening() ? 1.0f - smooth01(p / 0.35) : smooth01((p - mo.detailPosStart) / std::max(0.01, mo.detailPosEnd - mo.detailPosStart));
}

float ControlCenter::sourceAlpha(float t) const {
    // Плитка-источник: при раскрытии прячется сразу (панель растёт из неё), при возврате — вместе с сеткой
    return detailOpening() ? 1.0f - smooth01(detailProgress() / 0.2) : gridAlpha(t);
}

float ControlCenter::detailContentAlpha(float) const {
    const auto& mo = env_.cfg->motion().controlCenter;
    const double p = detailProgress();
    // Содержимое панели: при раскрытии появляется в первой половине; при возврате держится, пока панель на месте,
    // и гаснет, когда она начинает переезжать к плитке
    return detailOpening() ? smooth01((p - 0.15) / 0.35) : 1.0f - smooth01((p - mo.detailPosStart) / 0.25);
}

void ControlCenter::drawDetail(ID2D1DeviceContext* d2d, float a0, float t) {
    const auto& c = env_.cfg->theme().controlCenter;
    const auto& d = c.detail;
    const Palette& light = env_.cfg->theme().light;
    RectF shape = animated(detailShape(t), a0);
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    const float s = k + (1.0f - k) * a0; // масштаб появления — как у формы
    // [M] Содержимое панели видно почти весь переход (обрезается по форме): появляется, едва форма тронулась,
    // и при возврате держится до самого конца, гаснув лишь на последней десятой пути
    const float ca = a0 * detailContentAlpha(t);
    if (ca <= 0.002f) return;
    const VibrantColors& V = env_.cfg->vibrant(lightText_);
    D2D1_COLOR_F text = withAlpha(V.label, ca), sub = withAlpha(V.secondary, ca), faint = withAlpha(V.fill, ca);
    const D2D1_COLOR_F glyph = withAlpha(V.glyph, ca);
    const bool add = V.plusLighter;
    auto P = [&](float v) { return pt(v) * s; };
    d2d->PushAxisAlignedClip(toD2D(shape), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const float x0 = shape.x + P(d.padX), x1 = shape.right() - P(d.padX);
    // [M] Общий принцип перехода: пока форма едет между плиткой и панелью, содержимое, у которого есть двойник
    // в плитке (заголовок, полоса ползунка и её значки), едет с панельных отступов на отступы плитки, и при t = 0
    // совпадает с содержимым плитки пиксель в пиксель — ничего не «отделяется» в конце. k = t: тот же ход, что у формы
    const float kMorph = std::clamp(t, 0.0f, 1.0f);
    const Id src = detailShown_;
    const bool srcSlider = src == Id::Display || src == Id::Sound, srcSound = src == Id::Sound;
    auto mix = [&](float tileV, float panelV) { return tileV + (panelV - tileV) * kMorph; };
    bool sliderDone = false;
    for (size_t i = 0; i < rows_.size(); ++i) {
        const Row& r = rows_[i];
        const float y = shape.y + P(r.y), h = P(r.h);
        // Как в меню: строка подсвечивается уже при наведении, при нажатии — сильнее
        const bool pressedRow = (int)i == rowPressed_ && r.action, hoverRow = (int)i == rowHover_ && r.action && rowPressed_ < 0;
        if ((pressedRow || hoverRow) && r.type != Row::Type::Header) {
            brush_->SetColor(withAlpha(pressedRow ? V.press : V.hover, ca));
            const float rad = P(d.highlightRadius);
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(shape.x + P(d.highlightInset), y, shape.right() - P(d.highlightInset), y + h),
                                                        rad, rad),
                                      brush_.Get());
        }
        switch (r.type) {
        case Row::Type::Header: {
            float hx = x0, hy = y + P(d.headerBaseline);
            if (i == 0 && srcSlider) { // заголовок панели ↔ заголовок плитки-ползунка
                hx = mix(shape.x + P(c.sliderTitleX), x0);
                hy = mix(shape.y + P(c.sliderTitleBaseline), y + P(d.headerBaseline));
            }
            textAt(d2d, r.title, d.headerTitleSize, DWRITE_FONT_WEIGHT_BOLD, hx, hy, x1 - x0 - P(60), text, s, add);
            if (r.toggle) {
                // Переключатель как в macOS: синяя капсула и белый «кружок»
                const float sw = P(d.switchWidth), sh = P(d.switchHeight);
                const float sx = x1 - sw, sy = y + (h - sh) * 0.5f;
                brush_->SetColor(r.on ? withAlpha(light.blue, ca) : faint);
                d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sx, sy, sx + sw, sy + sh), sh / 2, sh / 2), brush_.Get());
                const float k = sh - P(3);
                const float kx = r.on ? sx + sw - P(1.5f) - k : sx + P(1.5f);
                brush_->SetColor(D2D1::ColorF(1, 1, 1, ca));
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx + k / 2, sy + sh / 2), k / 2, k / 2), brush_.Get());
            }
            break;
        }
        case Row::Type::Section:
            textAt(d2d, r.title, d.sectionTitleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, x0, y + P(d.sectionBaseline), x1 - x0, sub, s, add);
            break;
        case Row::Type::Separator:
            brush_->SetColor(withAlpha(V.separator, ca));
            d2d->FillRectangle(D2D1::RectF(x0, y + h * 0.5f - std::max(0.5f, scale() * 0.5f), x1, y + h * 0.5f + std::max(0.5f, scale() * 0.5f)),
                               brush_.Get());
            break;
        case Row::Type::Item: {
            const float cd = P(d.itemCircle);
            const float cx = x0 + cd * 0.5f, cy = y + h * 0.5f;
            brush_->SetColor(r.on ? withAlpha(light.blue, ca) : faint);
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), cd / 2, cd / 2), brush_.Get());
            symbol(d2d, r.symbol.c_str(), cx, cy, P(d.itemSymbol), r.on ? D2D1::ColorF(1, 1, 1, ca) : glyph, DWRITE_FONT_WEIGHT_MEDIUM);
            const float tx = x0 + P(d.itemTextX - d.padX);
            textAt(d2d, r.title, d.itemTextSize, DWRITE_FONT_WEIGHT_REGULAR, tx, y + P(d.itemBaseline), x1 - tx - P(18), text, s, add);
            if (r.accessoryLock) symbol(d2d, "lock.fill", x1 - P(5), cy, P(d.itemSymbol * 0.85f), sub, DWRITE_FONT_WEIGHT_MEDIUM, add);
            break;
        }
        case Row::Type::Footer:
            textAt(d2d, r.title, d.itemTextSize, DWRITE_FONT_WEIGHT_REGULAR, x0, y + P(d.footerBaseline), x1 - x0, text, s, add);
            break;
        case Row::Type::Slider: {
            const bool sound = detailShown_ == Id::Sound;
            const float v = sound ? (svc_.audio ? (svc_.audio->muted() ? 0.0f : svc_.audio->volume()) : 0.5f)
                                  : (svc_.brightness ? svc_.brightness->brightness() : 0.5f);
            float ty = y + h * 0.5f, sx0 = x0 + P(18), sx1 = x1 - P(22), ixL = x0 + P(5), ixR = x1 - P(7);
            if (!sliderDone && srcSlider) { // полоса панели ↔ полоса плитки (у «Звука» справа ещё кнопка выхода)
                sliderDone = true;
                ty = mix(shape.y + P(c.trackY), ty);
                sx0 = mix(shape.x + P(srcSound ? c.soundTrackStart : c.trackStart), sx0);
                sx1 = mix(shape.right() - P(srcSound ? c.soundTrackEndInset : c.trackEndInset), sx1);
                ixL = mix(shape.x + P(srcSound ? c.speakerIconX : c.sliderIconX), ixL);
                ixR = mix(shape.right() - P(srcSound ? c.soundIconRightX : c.sliderIconRightX), ixR);
            }
            const float endK = (float)std::clamp(detailEndScale_.value(), -0.5, 1.0);
            const float endL = 1.0f + (detailEndSide_ < 0 ? endK : 0.0f), endR = 1.0f + (detailEndSide_ > 0 ? endK : 0.0f);
            symbol(d2d, sound ? "speaker.fill" : "sun.min.fill", ixL, ty, P(sound ? c.speakerSmall : c.sliderIconSmall) * endL, glyph);
            symbol(d2d, sound ? "speaker.wave.3.fill" : "sun.max.fill", ixR, ty, P(sound ? c.speakerBig : c.sliderIconBig) * endR, glyph);
            // [M] как у ползунков сетки: таблетка под курсором, стеклянный прямоугольник пока зажат
            const bool knob = detailSliderHover_ == i || detailSliderDrag_;
            drawSliderTrack(d2d, sx0, sx1, ty, P(c.trackHeight), v, true, ca, knob ? 1.0f : 0.0f, P(c.knobWidth), P(c.knobHeight),
                            (float)std::clamp(detailKnobGlass_.value(), 0.0, 1.0));
            break;
        }
        }
    }
    d2d->PopAxisAlignedClip();
}

// ───────────────────────────── ввод ─────────────────────────────

std::vector<RECT> ControlCenter::hitRects() {
    if (modules_.empty()) buildLayout();
    std::vector<RECT> out;
    if (detailShown_ != Id::None) {
        // С подробной панелью ловим всю область Пункта управления: клик мимо панели — назад к сетке
        out.push_back(RECT{0, 0, (LONG)std::ceil(width_), (LONG)std::ceil(height_)});
        return out;
    }
    for (auto& m : modules_)
        out.push_back(RECT{(LONG)m.rect.x, (LONG)m.rect.y, (LONG)std::ceil(m.rect.right()), (LONG)std::ceil(m.rect.bottom())});
    return out;
}

int ControlCenter::moduleAt(POINT p) const {
    for (size_t i = 0; i < modules_.size(); ++i)
        if (modules_[i].rect.contains((float)p.x, (float)p.y)) return (int)i;
    return -1;
}

void ControlCenter::setSlider(Id id, POINT p) {
    const auto& c = env_.cfg->theme().controlCenter;
    for (auto& m : modules_) {
        if (m.id != id) continue;
        float tx0 = m.rect.x + pt(id == Id::Display ? c.trackStart : c.soundTrackStart);
        float tx1 = m.rect.right() - pt(id == Id::Display ? c.trackEndInset : c.soundTrackEndInset);
        // [M] Ручка идёт ровно под курсором: таблетка стоит с отступом в полширины от концов полосы, поэтому значение
        // считается от её центра, а не от края полосы (иначе ручка совпадает с курсором только в середине)
        const float kw = pt(c.knobWidth);
        float v = std::clamp((p.x - tx0 - kw / 2) / std::max(1.0f, tx1 - tx0 - kw), 0.0f, 1.0f);
        endBounceOnValue(m.endScale, m.endPhase, m.endSide, m.lastV, v, dragging_);
        if (testMode()) continue; // самопроверка: яркость и громкость системы не трогаем
        if (id == Id::Display && svc_.brightness && svc_.brightness->supported()) svc_.brightness->setBrightness(v);
        if (id == Id::Sound && svc_.audio) svc_.audio->setVolume(v);
    }
    invalidate();
}

void ControlCenter::detailMouse(UINT msg, POINT p) {
    const auto& d = env_.cfg->theme().controlCenter.detail;
    RectF r = detailRect();
    auto rowAt = [&]() -> int {
        if (!r.contains((float)p.x, (float)p.y)) return -1;
        for (size_t i = 0; i < rows_.size(); ++i)
            if (p.y >= r.y + pt(rows_[i].y) && p.y < r.y + pt(rows_[i].y + rows_[i].h)) return (int)i;
        return -2; // внутри панели, но не на строке
    };
    auto sliderValue = [&](float x) {
        const float x0 = r.x + pt(d.padX) + pt(18), x1 = r.right() - pt(d.padX) - pt(22);
        const float kw = pt(env_.cfg->theme().controlCenter.knobWidth);
        float v = std::clamp((x - x0 - kw / 2) / std::max(1.0f, x1 - x0 - kw), 0.0f, 1.0f); // [M] ручка ровно под курсором
        endBounceOnValue(detailEndScale_, detailEndPhase_, detailEndSide_, detailLastV_, v, detailSliderDrag_);
        if (testMode()) { invalidate(); return; }
        if (detail_ == Id::Sound && svc_.audio) svc_.audio->setVolume(v);
        if (detail_ == Id::Display && svc_.brightness && svc_.brightness->supported()) svc_.brightness->setBrightness(v);
        invalidate();
    };
    switch (msg) {
    case WM_LBUTTONDOWN: {
        int i = rowAt();
        if (i == -1) {
            closeDetail(); // мимо панели — назад к сетке
            return;
        }
        if (i >= 0 && rows_[i].type == Row::Type::Slider) {
            detailSliderDrag_ = true;
            detailKnobGlass_.setTarget(1.0, env_.cfg->motion().controlCenter.press); // [M] ручка становится стеклянной
            sliderValue((float)p.x);
            return;
        }
        rowPressed_ = i >= 0 && rows_[i].action ? i : -1;
        invalidate();
        break;
    }
    case WM_MOUSEMOVE: {
        if (detailSliderDrag_) {
            sliderValue((float)p.x);
            break;
        }
        const int i = rowAt();
        const int h = i >= 0 && rows_[i].action ? i : -1;
        const int sh = i >= 0 && rows_[i].type == Row::Type::Slider ? i : -1;
        if (h != rowHover_ || sh != detailSliderHover_) {
            rowHover_ = h;
            detailSliderHover_ = sh;
            invalidate();
        }
        break;
    }
    case WM_LBUTTONUP: {
        if (detailSliderDrag_) {
            detailSliderDrag_ = false;
            detailKnobGlass_.setTarget(0.0, env_.cfg->motion().controlCenter.press);
            invalidate();
            return;
        }
        int i = rowAt();
        if (i >= 0 && i == rowPressed_) {
            if (rows_[i].type == Row::Type::Header) {
                if (rows_[i].toggle && rows_[i].action) rows_[i].action();
                else closeDetail();
            } else if (rows_[i].action) {
                rows_[i].action();
            }
        } else if (i >= 0 && rows_[i].type == Row::Type::Header && !rows_[i].toggle) {
            closeDetail(); // клик по заголовку — назад
        }
        rowPressed_ = -1;
        invalidate();
        break;
    }
    }
}

void ControlCenter::onMouse(UINT msg, POINT p) {
    const auto& mo = env_.cfg->motion().controlCenter;
    if (msg == WM_MOUSELEAVE) {
        if (rowHover_ >= 0) {
            rowHover_ = -1;
            invalidate();
        }
        if (hover_ >= 0 && !dragging_) setHover(-1, p);
        return;
    }
    if (detail_ != Id::None) {
        if (hover_ >= 0) setHover(-1, p);
        detailMouse(msg, p);
        return;
    }
    if (detailShown_ != Id::None) return; // панель ещё закрывается
    int idx = moduleAt(p);
    if (msg == WM_MOUSEMOVE && !dragging_) setHover(idx, p);
    switch (msg) {
    case WM_LBUTTONDOWN:
        pressed_ = idx;
        if (idx >= 0 && modules_[idx].kind == Kind::Slider) {
            // Заголовок слайдера и кнопка выхода звука открывают панель, полоса — меняет значение
            const auto& c = env_.cfg->theme().controlCenter;
            const Module& m = modules_[idx];
            const bool onTitle = p.y < m.rect.y + pt(c.trackY - 9);
            const bool onOutput = m.id == Id::Sound && p.x > m.rect.right() - pt(c.outputButtonX + c.outputButtonSize * 0.7f);
            if (!onTitle && !onOutput) {
                dragging_ = true;
                dragSlider_ = modules_[idx].id;
                pressed_ = -1;
                modules_[idx].knobGlass.setTarget(1.0, mo.press); // [M] ручка становится стеклянной, плитка — нет
                setSlider(dragSlider_, p);
            }
        }
        if (pressed_ >= 0 && modules_[pressed_].kind != Kind::Slider) modules_[pressed_].press.setTarget(1.0, mo.press);
        invalidate();
        break;
    case WM_MOUSEMOVE:
        if (dragging_) setSlider(dragSlider_, p);
        break;
    case WM_LBUTTONUP:
        if (dragging_) {
            dragging_ = false;
            for (auto& m : modules_)
                if (m.id == dragSlider_) m.knobGlass.setTarget(0.0, mo.press);
        } else if (idx >= 0 && idx == pressed_) {
            activate(modules_[idx], p);
        }
        if (pressed_ >= 0 && pressed_ < (int)modules_.size()) modules_[pressed_].press.setTarget(0.0, mo.press);
        pressed_ = -1;
        invalidate();
        break;
    case WM_MOUSEWHEEL: {
        // Колесо над Пунктом управления — громкость (дельта приходит в x)
        if (svc_.audio) svc_.audio->setVolume(svc_.audio->volume() + (p.x > 0 ? 0.04f : -0.04f));
        invalidate();
        break;
    }
    }
}

void ControlCenter::activate(Module& m, POINT p) {
    const auto& c = env_.cfg->theme().controlCenter;
    ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};
    // Плитка: круг со значком — включить/выключить, подпись — подробная панель (как в Tahoe)
    const bool onIcon = m.kind == Kind::Tile && p.x < m.rect.x + pt(c.tileTextX) - pt(4);
    switch (m.id) {
    case Id::WiFi:
        if (!net.hasWifi) {
            hide();
            openShellPath(L"ms-settings:network");
        } else if (onIcon && svc_.net) {
            svc_.net->setWifi(!net.wifiOn);
        } else {
            openDetail(Id::WiFi);
        }
        break;
    case Id::Bluetooth:
        if (!net.hasBluetooth) {
            hide();
            openShellPath(L"ms-settings:bluetooth");
        } else if (onIcon && svc_.net) {
            svc_.net->setBluetooth(!net.bluetoothOn);
        } else {
            openDetail(Id::Bluetooth);
        }
        break;
    case Id::Focus:
        if (onIcon) setDoNotDisturb(!doNotDisturb());
        else openDetail(Id::Focus);
        break;
    case Id::Appearance: setSystemDark(!systemDark()); break;
    case Id::Display: openDetail(Id::Display); break;
    case Id::Sound: openDetail(Id::Sound); break;
    case Id::Project:
        hide();
        sendKeys(parseKeys(L"Win+P"));
        break;
    case Id::Screenshot:
        hide();
        sendKeys(parseKeys(L"Win+Shift+S"));
        break;
    case Id::Overview:
        hide();
        sendKeys(parseKeys(L"Win+Tab"));
        break;
    case Id::Calculator:
        hide();
        launchApp(L"calc.exe");
        break;
    case Id::NowPlaying: {
        if (!svc_.media) break;
        // Кнопки — полоса вокруг ряда управления; клик по обложке/названию — ничего
        float cy = m.rect.y + pt(c.npControlsY);
        if (std::abs(p.y - cy) > pt(c.npPlay)) break;
        float dx = p.x - m.rect.cx();
        if (dx < -pt(c.npSkipDX) * 0.5f) svc_.media->previous();
        else if (dx > pt(c.npSkipDX) * 0.5f) svc_.media->next();
        else svc_.media->playPause();
        break;
    }
    case Id::Edit:
        hide();
        if (onEditControls) onEditControls();
        break;
    default:
        break;
    }
    syncOn(false);
    invalidate();
}

} // namespace tahoe
