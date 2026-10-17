#include "ui/ControlCenter.h"
#include "core/Log.h"
#include "design/Design.h"
#include "platform/Launcher.h"
#include "render/Draw2D.h"
#include "ui/MenuActions.h"

namespace tahoe {

namespace {

bool systemDark() {
    DWORD v = 1, size = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme",
                 RRF_RT_REG_DWORD, nullptr, &v, &size);
    return v == 0;
}

void setSystemDark(bool dark) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, KEY_SET_VALUE, &key) !=
        ERROR_SUCCESS)
        return;
    DWORD light = dark ? 0 : 1;
    RegSetValueExW(key, L"SystemUsesLightTheme", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&light), sizeof(light));
    RegSetValueExW(key, L"AppsUseLightTheme", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&light), sizeof(light));
    RegCloseKey(key);
    // Приложения и сам TahoeShell перечитывают оформление по этому сообщению
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"), SMTO_ABORTIFHUNG, 200, nullptr);
}

D2D1_COLOR_F withAlpha(Color c, float a) { return D2D1::ColorF(c.r, c.g, c.b, c.a * a); }

} // namespace

SIZE ControlCenter::sizePt() const {
    const auto& c = env_.cfg->theme().controlCenter;
    float w = c.columns * c.cell + (c.columns - 1) * c.gap;
    float h = 6 * (c.cell + c.gap) + 24;
    return SIZE{(LONG)std::ceil(w), (LONG)std::ceil(h)};
}

void ControlCenter::buildLayout() {
    const auto& c = env_.cfg->theme().controlCenter;
    const float C = pt(c.cell), G = pt(c.gap);
    auto cell = [&](int col, int row, int w, int h) {
        return RectF{col * (C + G), row * (C + G), w * C + (w - 1) * G, h * C + (h - 1) * G};
    };
    // Раскладка Пункта управления Tahoe по умолчанию (руководство Apple, macOS 26):
    // Wi-Fi | Now Playing 2×2 / Bluetooth / AirDrop, Stage Manager, Повтор экрана /
    // 2 круглые кнопки, Фокус / Дисплей / Звук. Где у Windows нет аналога — ближайшее полезное.
    modules_.clear();
    modules_.push_back({Id::WiFi, Kind::Tile, cell(0, 0, 2, 1)});
    modules_.push_back({Id::NowPlaying, Kind::Square, cell(2, 0, 2, 2)});
    modules_.push_back({Id::Bluetooth, Kind::Tile, cell(0, 1, 2, 1)});
    modules_.push_back({Id::Appearance, Kind::Tile, cell(0, 2, 2, 1)});
    modules_.push_back({Id::Overview, Kind::Circle, cell(2, 2, 1, 1)});
    modules_.push_back({Id::Project, Kind::Circle, cell(3, 2, 1, 1)});
    modules_.push_back({Id::Calculator, Kind::Circle, cell(0, 3, 1, 1)});
    modules_.push_back({Id::Screenshot, Kind::Circle, cell(1, 3, 1, 1)});
    modules_.push_back({Id::Focus, Kind::Tile, cell(2, 3, 2, 1)});
    modules_.push_back({Id::Display, Kind::Slider, cell(0, 4, 4, 1)});
    modules_.push_back({Id::Sound, Kind::Slider, cell(0, 5, 4, 1)});
    // «Изменить пункты…» — капсула по центру под сеткой
    float bw = pt(118), bh = pt(24);
    float total = 4 * C + 3 * G;
    modules_.push_back({Id::Edit, Kind::Button, RectF{(total - bw) / 2, 6 * (C + G), bw, bh}});
    width_ = total;
    height_ = 6 * (C + G) + bh;
}

void ControlCenter::open(POINT anchorRightTop, const MonitorInfo& monitor, Backdrop* backdrop) {
    // Масштаб нужен до раскладки — show() ставит его, поэтому считаем размер в pt
    SIZE s = sizePt();
    const float scale = env_.cfg->scaleFor(monitor.scale, monitor.rect);
    int w = (int)std::ceil(s.cx * scale), h = (int)std::ceil(s.cy * scale);
    int right = std::min<int>(anchorRightTop.x, monitor.work.right - (int)std::round(8 * scale));
    RECT content{right - w, anchorRightTop.y, right, anchorRightTop.y + h};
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
    // Модули «вытекают» из значка в строке меню: масштаб от правого верхнего угла
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    float s = k + (1.0f - k) * a;
    float ax = width_, ay = 0;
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

void ControlCenter::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    if (modules_.empty()) buildLayout();
    const GlassStyle& gs = env_.cfg->controlGlass();
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    float s = k + (1.0f - k) * a;
    for (auto& m : modules_) glassShape(rtv, w, h, bg, gs, animated(m.rect, a), radiusOf(m) * s, a, a);
}

void ControlCenter::symbol(ID2D1DeviceContext* d2d, const char* name, float cx, float cy, float sizePx, D2D1_COLOR_F c,
                           DWRITE_FONT_WEIGHT w) {
    brush_->SetColor(c);
    design().drawSymbol(d2d, name, D2D1::Point2F(cx, cy), sizePx, brush_.Get(), w);
}

void ControlCenter::bluetoothRune(ID2D1DeviceContext* d2d, float cx, float cy, float sizePx, D2D1_COLOR_F c) {
    // В SF Symbols нет публичного значка Bluetooth — руна Bluetooth линиями той же толщины, что у символов
    const float h = sizePx * 0.92f, w = h * 0.5f, sw = sizePx * 0.105f;
    const float t = cy - h / 2, b = cy + h / 2, l = cx - w / 2, r = cx + w / 2;
    ComPtr<ID2D1PathGeometry> geo;
    env_.dev->d2dFactory->CreatePathGeometry(&geo);
    ComPtr<ID2D1GeometrySink> sink;
    geo->Open(&sink);
    sink->BeginFigure(D2D1::Point2F(l, t + h * 0.25f), D2D1_FIGURE_BEGIN_HOLLOW);
    D2D1_POINT_2F pts[] = {{r, b - h * 0.25f}, {cx, b}, {cx, t}, {r, t + h * 0.25f}, {l, b - h * 0.25f}};
    sink->AddLines(pts, (UINT32)std::size(pts));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    ComPtr<ID2D1StrokeStyle> style;
    env_.dev->d2dFactory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                                        D2D1_LINE_JOIN_ROUND),
                                            nullptr, 0, &style);
    brush_->SetColor(c);
    d2d->DrawGeometry(geo.Get(), brush_.Get(), sw, style.Get());
}

void ControlCenter::textAt(ID2D1DeviceContext* d2d, const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, float x, float baseline,
                           float maxW, D2D1_COLOR_F c, float animScale) {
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
    d2d->DrawTextLayout(D2D1::Point2F(x, baseline - (tm.top + lm.baseline)), lay.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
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
    default: return false;
    }
}

void ControlCenter::drawContent(ID2D1DeviceContext* d2d, float a) {
    if (modules_.empty()) buildLayout();
    if (artworkSerial_ == 0 && svc_.media) decodeArtwork();
    const auto& c = env_.cfg->theme().controlCenter;
    const Palette& pal = env_.cfg->palette();
    const Palette& light = env_.cfg->theme().light; // символ в белом круге — цвета светлого оформления
    const auto SEMI = DWRITE_FONT_WEIGHT_SEMI_BOLD;
    D2D1_COLOR_F text = lightText_ ? D2D1::ColorF(1, 1, 1, a) : D2D1::ColorF(0, 0, 0, 0.85f * a);
    D2D1_COLOR_F sub = lightText_ ? D2D1::ColorF(1, 1, 1, 0.9f * a) : D2D1::ColorF(0, 0, 0, 0.6f * a);
    D2D1_COLOR_F dim = lightText_ ? D2D1::ColorF(1, 1, 1, 0.45f * a) : D2D1::ColorF(0, 0, 0, 0.3f * a);
    D2D1_COLOR_F white = D2D1::ColorF(1, 1, 1, a);
    D2D1_COLOR_F offFill = lightText_ ? D2D1::ColorF(1, 1, 1, 0.18f * a) : D2D1::ColorF(0, 0, 0, 0.08f * a);
    ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};

    for (size_t i = 0; i < modules_.size(); ++i) {
        const Module& m = modules_[i];
        RectF r = animated(m.rect, a);
        const float s = r.w / std::max(1.0f, m.rect.w); // масштаб анимации
        auto P = [&](float v) { return pt(v) * s; };
        bool on = isOn(m.id);
        if ((int)i == pressed_) {
            brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.12f * a));
            float rad = radiusOf(m) * s;
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(r), rad, rad), brush_.Get());
        }
        switch (m.kind) {
        case Kind::Circle: {
            const char* g = m.id == Id::Overview ? "rectangle.3.group"
                          : m.id == Id::Project ? "rectangle.on.rectangle"
                          : m.id == Id::Calculator ? "plus.forwardslash.minus"
                          : "camera.viewfinder";
            symbol(d2d, g, r.cx(), r.cy(), P(c.glyph) * 1.0f, text, DWRITE_FONT_WEIGHT_REGULAR);
            break;
        }
        case Kind::Tile: {
            // Круг со значком: включено — белый круг и цветной символ, выключено — полупрозрачный круг
            float ic = P(c.iconCircle);
            float pad = (r.h - ic) * 0.5f;
            float cx = r.x + pad + ic / 2, cy = r.cy();
            brush_->SetColor(on ? white : offFill);
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), ic / 2, ic / 2), brush_.Get());
            D2D1_COLOR_F accent = withAlpha(m.id == Id::Focus ? light.indigo : light.blue, a);
            D2D1_COLOR_F gc = on ? accent : text;
            std::wstring t1, t2;
            switch (m.id) {
            case Id::WiFi:
                symbol(d2d, net.hasWifi || !net.online ? "wifi" : "network", cx, cy, P(c.tileSymbol), gc);
                if (net.hasWifi) {
                    t1 = L"Wi-Fi";
                    t2 = !net.wifiOn ? L"Выкл." : !net.ssid.empty() ? net.ssid : L"Не подключено";
                } else {
                    t1 = L"Сеть";
                    t2 = net.online ? L"Подключено" : L"Нет подключения";
                }
                break;
            case Id::Bluetooth:
                bluetoothRune(d2d, cx, cy, P(c.tileSymbol), net.hasBluetooth ? gc : dim);
                t1 = L"Bluetooth";
                t2 = !net.hasBluetooth ? L"Недоступно" : on ? L"Вкл." : L"Выкл.";
                break;
            case Id::Appearance:
                symbol(d2d, "circle.lefthalf.filled", cx, cy, P(c.tileSymbol), on ? withAlpha(light.label, a) : text);
                t1 = L"Тема";
                t2 = on ? L"Тёмная" : L"Светлая";
                break;
            default:
                symbol(d2d, "moon.fill", cx, cy, P(c.tileSymbol), gc);
                t1 = L"Фокус";
                t2 = L"Уведомления";
                break;
            }
            float tx = r.x + P(c.tileTextX);
            float tw = r.right() - tx - P(10);
            textAt(d2d, t1, c.titleSize, SEMI, tx, r.y + P(c.titleBaseline), tw, text, s);
            textAt(d2d, t2, c.subtitleSize, SEMI, tx, r.y + P(c.subtitleBaseline), tw, sub, s);
            break;
        }
        case Kind::Square: {
            MediaState md = svc_.media ? svc_.media->state() : MediaState{};
            float pad = P(c.npPad), art = P(c.npArt);
            RectF ar{r.x + pad, r.y + pad, art, art};
            float artR = P(8);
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
                brush_->SetColor(offFill);
                d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(ar), artR, artR), brush_.Get());
            }
            float tw = r.w - pad * 2;
            float base = r.y + P(c.npTitleBaseline);
            textAt(d2d, md.has && !md.title.empty() ? md.title : L"Не играет", c.titleSize, SEMI, r.x + pad, base, tw, text, s);
            if (md.has) textAt(d2d, md.artist, c.subtitleSize, SEMI, r.x + pad, base + P(15), tw, sub, s);
            // Кнопки: назад, играть/пауза, вперёд
            float cy = r.y + P(c.npControlsY), cx = r.cx();
            D2D1_COLOR_F gc = md.has ? text : dim;
            symbol(d2d, "backward.fill", cx - P(c.npSkipDX), cy, P(c.npSkip), gc);
            symbol(d2d, md.playing ? "pause.fill" : "play.fill", cx, cy, P(c.npPlay), md.has ? text : sub);
            symbol(d2d, "forward.fill", cx + P(c.npSkipDX), cy, P(c.npSkip), gc);
            break;
        }
        case Kind::Slider: {
            bool display = m.id == Id::Display;
            float v = display ? (svc_.brightness ? svc_.brightness->brightness() : 0.5f)
                              : (svc_.audio ? (svc_.audio->muted() ? 0.0f : svc_.audio->volume()) : 0.5f);
            bool enabled = display ? (svc_.brightness && svc_.brightness->supported()) : (svc_.audio != nullptr);
            D2D1_COLOR_F tc = enabled ? text : dim;
            textAt(d2d, display ? L"Дисплей" : L"Звук", c.titleSize, SEMI, r.x + P(c.sliderTitleX), r.y + P(c.sliderTitleBaseline),
                   r.w - P(c.sliderTitleX) * 2, tc, s);
            float ty = r.y + P(c.trackY);
            float tx0 = r.x + P(c.trackStart), tx1 = r.right() - P(c.trackEndInset);
            float th = P(c.trackHeight);
            if (display) {
                symbol(d2d, "sun.min.fill", r.x + P(c.sliderIconX), ty, P(c.sliderIconSmall), tc);
                symbol(d2d, "sun.max.fill", r.right() - P(c.sliderIconRightX), ty, P(c.sliderIconBig), tc);
            } else {
                symbol(d2d, svc_.audio && svc_.audio->muted() ? "speaker.slash.fill" : "speaker.fill", r.x + P(c.sliderIconX), ty,
                       P(c.speakerSmall), tc);
                symbol(d2d, "speaker.wave.3.fill", r.right() - P(c.sliderIconRightX), ty, P(c.speakerBig), tc);
            }
            brush_->SetColor(lightText_ ? D2D1::ColorF(0, 0, 0, 0.12f * a) : D2D1::ColorF(0, 0, 0, 0.10f * a));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tx0, ty - th / 2, tx1, ty + th / 2), th / 2, th / 2), brush_.Get());
            if (enabled) {
                brush_->SetColor(white);
                float fx = tx0 + (tx1 - tx0) * std::clamp(v, 0.0f, 1.0f);
                d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tx0, ty - th / 2, std::max(fx, tx0 + th), ty + th / 2), th / 2, th / 2),
                                          brush_.Get());
            }
            break;
        }
        case Kind::Button: {
            Font f = design().font(12, scale() * s, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
            brush_->SetColor(text);
            design().drawText(d2d, f, L"Изменить пункты…", toD2D(r), brush_.Get());
            break;
        }
        }
    }
    (void)pal;
}

std::vector<RECT> ControlCenter::hitRects() {
    if (modules_.empty()) buildLayout();
    std::vector<RECT> out;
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
        float tx0 = m.rect.x + pt(c.trackStart), tx1 = m.rect.right() - pt(c.trackEndInset);
        float v = std::clamp((p.x - tx0) / std::max(1.0f, tx1 - tx0), 0.0f, 1.0f);
        if (id == Id::Display && svc_.brightness && svc_.brightness->supported()) svc_.brightness->setBrightness(v);
        if (id == Id::Sound && svc_.audio) svc_.audio->setVolume(v);
    }
    invalidate();
}

void ControlCenter::onMouse(UINT msg, POINT p) {
    int idx = moduleAt(p);
    switch (msg) {
    case WM_LBUTTONDOWN:
        pressed_ = idx;
        if (idx >= 0 && modules_[idx].kind == Kind::Slider) {
            dragging_ = true;
            dragSlider_ = modules_[idx].id;
            pressed_ = -1;
            setSlider(dragSlider_, p);
        }
        invalidate();
        break;
    case WM_MOUSEMOVE:
        if (dragging_) setSlider(dragSlider_, p);
        break;
    case WM_LBUTTONUP:
        if (dragging_) {
            dragging_ = false;
        } else if (idx >= 0 && idx == pressed_) {
            activate(modules_[idx].id, p);
        }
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

void ControlCenter::activate(Id id, POINT p) {
    const auto& c = env_.cfg->theme().controlCenter;
    ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};
    switch (id) {
    case Id::WiFi:
        if (net.hasWifi && svc_.net) svc_.net->setWifi(!net.wifiOn);
        else {
            hide();
            openShellPath(L"ms-settings:network");
        }
        break;
    case Id::Bluetooth:
        if (net.hasBluetooth && svc_.net) svc_.net->setBluetooth(!net.bluetoothOn);
        else {
            hide();
            openShellPath(L"ms-settings:bluetooth");
        }
        break;
    case Id::Focus:
        hide();
        openShellPath(L"ms-settings:notifications");
        break;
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
    case Id::Appearance:
        setSystemDark(!systemDark());
        break;
    case Id::Calculator:
        hide();
        launchApp(L"calc.exe");
        break;
    case Id::NowPlaying: {
        if (!svc_.media) break;
        for (auto& m : modules_) {
            if (m.id != Id::NowPlaying) continue;
            // Кнопки — полоса вокруг ряда управления; клик по обложке/названию — ничего
            float cy = m.rect.y + pt(c.npControlsY);
            if (std::abs(p.y - cy) > pt(c.npPlay)) break;
            float dx = p.x - m.rect.cx();
            if (dx < -pt(c.npSkipDX) * 0.5f) svc_.media->previous();
            else if (dx > pt(c.npSkipDX) * 0.5f) svc_.media->next();
            else svc_.media->playPause();
        }
        break;
    }
    case Id::Edit:
        hide();
        if (onEditControls) onEditControls();
        break;
    default:
        break;
    }
    invalidate();
}

} // namespace tahoe
