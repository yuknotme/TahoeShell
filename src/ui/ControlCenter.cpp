#include "ui/ControlCenter.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "render/Draw2D.h"
#include "ui/MenuActions.h"

namespace tahoe {

namespace {

// Значки Segoe Fluent Icons (ближайшие к SF Symbols в Пункте управления Tahoe)
constexpr wchar_t kWifi[] = L"", kEthernet[] = L"", kBluetooth[] = L"", kProject[] = L"",
                  kMoon[] = L"", kScreenshot[] = L"", kOverview[] = L"", kSunSmall[] = L"",
                  kSunBig[] = L"", kSpeaker[] = L"", kSpeakerLoud[] = L"", kContrast[] = L"",
                  kCalculator[] = L"", kTimer[] = L"", kSettings[] = L"", kPrev[] = L"",
                  kPlay[] = L"", kPause[] = L"", kNext[] = L"";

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
    modules_.clear();
    modules_.push_back({Id::WiFi, Kind::Tile, cell(0, 0, 2, 1)});
    modules_.push_back({Id::NowPlaying, Kind::Square, cell(2, 0, 2, 2)});
    modules_.push_back({Id::Bluetooth, Kind::Circle, cell(0, 1, 1, 1)});
    modules_.push_back({Id::Project, Kind::Circle, cell(1, 1, 1, 1)});
    modules_.push_back({Id::Focus, Kind::Tile, cell(0, 2, 2, 1)});
    modules_.push_back({Id::Screenshot, Kind::Circle, cell(2, 2, 1, 1)});
    modules_.push_back({Id::Overview, Kind::Circle, cell(3, 2, 1, 1)});
    modules_.push_back({Id::Display, Kind::Slider, cell(0, 3, 4, 1)});
    modules_.push_back({Id::Sound, Kind::Slider, cell(0, 4, 4, 1)});
    modules_.push_back({Id::Dark, Kind::Circle, cell(0, 5, 1, 1)});
    modules_.push_back({Id::Calculator, Kind::Circle, cell(1, 5, 1, 1)});
    modules_.push_back({Id::Timer, Kind::Circle, cell(2, 5, 1, 1)});
    modules_.push_back({Id::Settings, Kind::Circle, cell(3, 5, 1, 1)});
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
    const float scale = monitor.scale * env_.cfg->theme().uiScale;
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
    float s = 0.88f + 0.12f * a;
    float ax = width_, ay = 0;
    return RectF{ax + (r.x - ax) * s, ay + (r.y - ay) * s, r.w * s, r.h * s};
}

float ControlCenter::radiusOf(const Module& m) const {
    switch (m.kind) {
    case Kind::Circle: return m.rect.w * 0.5f;
    case Kind::Tile:
    case Kind::Button: return m.rect.h * 0.5f;
    default: return pt(env_.cfg->theme().controlCenter.cell * env_.cfg->theme().controlCenter.moduleRadius);
    }
}

void ControlCenter::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    if (modules_.empty()) buildLayout();
    const GlassStyle& gs = env_.cfg->controlGlass();
    const float s = 0.88f + 0.12f * a;
    for (auto& m : modules_) glassShape(rtv, w, h, bg, gs, animated(m.rect, a), radiusOf(m) * s, a, a);
}

void ControlCenter::ensureFormats() {
    if (formatScale_ == scale() && title_) return;
    formatScale_ = scale();
    const auto& c = env_.cfg->theme().controlCenter;
    auto* dw = env_.dev->dwrite.Get();
    const auto& fam = env_.cfg->theme().fontFamilies;
    title_ = makeTextFormat(dw, fam, pt(c.titleSize), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    subtitle_ = makeTextFormat(dw, fam, pt(c.subtitleSize));
    button_ = makeTextFormat(dw, fam, pt(12), DWRITE_FONT_WEIGHT_MEDIUM);
    glyph_ = makeTextFormat(dw, {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}, pt(c.glyph));
    glyphSmall_ = makeTextFormat(dw, {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}, pt(14));
    for (auto* f : {glyph_.Get(), glyphSmall_.Get(), button_.Get()})
        if (f) f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    // Не влезает — многоточие, как в macOS
    ComPtr<IDWriteInlineObject> ellipsis;
    for (auto* f : {title_.Get(), subtitle_.Get()}) {
        if (!f) continue;
        if (!ellipsis) dw->CreateEllipsisTrimmingSign(f, &ellipsis);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        f->SetTrimming(&trim, ellipsis.Get());
    }
}

void ControlCenter::drawGlyph(ID2D1DeviceContext* d2d, const wchar_t* g, RectF r, float sizePt, D2D1_COLOR_F c) {
    brush_->SetColor(c);
    IDWriteTextFormat* f = sizePt > 16 ? glyph_.Get() : glyphSmall_.Get();
    d2d->DrawTextW(g, (UINT32)wcslen(g), f, toD2D(r), brush_.Get());
}

void ControlCenter::drawText(ID2D1DeviceContext* d2d, const std::wstring& s, IDWriteTextFormat* f, RectF r, D2D1_COLOR_F c) {
    brush_->SetColor(c);
    d2d->DrawTextW(s.c_str(), (UINT32)s.size(), f, toD2D(r), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

bool ControlCenter::isOn(Id id) const {
    switch (id) {
    case Id::WiFi: {
        if (!svc_.net) return false;
        auto s = svc_.net->state();
        return s.hasWifi ? s.wifiOn : s.online; // нет Wi-Fi-модуля — плитка «Сеть» горит при наличии интернета
    }
    case Id::Bluetooth: return svc_.net && svc_.net->state().bluetoothOn;
    case Id::Dark: return systemDark();
    default: return false;
    }
}

void ControlCenter::drawContent(ID2D1DeviceContext* d2d, float a) {
    if (modules_.empty()) buildLayout();
    ensureFormats();
    if (artworkSerial_ == 0 && svc_.media) decodeArtwork();
    const auto& c = env_.cfg->theme().controlCenter;
    const Palette& pal = env_.cfg->palette();
    D2D1_COLOR_F text = lightText_ ? D2D1::ColorF(1, 1, 1, 0.96f * a) : D2D1::ColorF(0, 0, 0, 0.86f * a);
    D2D1_COLOR_F sub = lightText_ ? D2D1::ColorF(1, 1, 1, 0.62f * a) : D2D1::ColorF(0, 0, 0, 0.5f * a);
    D2D1_COLOR_F accent = D2D1::ColorF(pal.accent.r, pal.accent.g, pal.accent.b, a);
    D2D1_COLOR_F white = D2D1::ColorF(1, 1, 1, a);
    D2D1_COLOR_F offFill = lightText_ ? D2D1::ColorF(1, 1, 1, 0.16f * a) : D2D1::ColorF(0, 0, 0, 0.08f * a);
    ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};

    for (size_t i = 0; i < modules_.size(); ++i) {
        const Module& m = modules_[i];
        RectF r = animated(m.rect, a);
        const float s = r.w / std::max(1.0f, m.rect.w); // масштаб анимации
        bool on = isOn(m.id);
        if ((int)i == pressed_) {
            brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.12f * a));
            float rad = radiusOf(m) * s;
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(r), rad, rad), brush_.Get());
        }
        switch (m.kind) {
        case Kind::Circle: {
            const wchar_t* g = m.id == Id::Bluetooth ? kBluetooth
                             : m.id == Id::Project ? kProject
                             : m.id == Id::Screenshot ? kScreenshot
                             : m.id == Id::Overview ? kOverview
                             : m.id == Id::Dark ? kContrast
                             : m.id == Id::Calculator ? kCalculator
                             : m.id == Id::Timer ? kTimer
                             : kSettings;
            if (on) {
                // Включённая кнопка — белый круг с синим значком (как в Tahoe)
                brush_->SetColor(white);
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.cx(), r.cy()), r.w * 0.5f, r.h * 0.5f), brush_.Get());
            }
            bool disabled = m.id == Id::Bluetooth && !net.hasBluetooth;
            D2D1_COLOR_F gc = on ? accent : text;
            if (disabled) gc.a *= 0.4f;
            float gh = pt(c.glyph) * 1.3f * s;
            drawGlyph(d2d, g, RectF{r.x, r.cy() - gh / 2, r.w, gh}, c.glyph, gc);
            break;
        }
        case Kind::Tile: {
            float ic = pt(c.iconCircle) * s;
            float pad = (r.h - ic) * 0.5f;
            D2D1_POINT_2F cc = D2D1::Point2F(r.x + pad + ic / 2, r.cy());
            brush_->SetColor(on ? white : offFill);
            d2d->FillEllipse(D2D1::Ellipse(cc, ic / 2, ic / 2), brush_.Get());
            const wchar_t* g = m.id == Id::Focus ? kMoon : (net.hasWifi || !net.online ? kWifi : kEthernet);
            float gh = pt(17) * 1.3f * s;
            drawGlyph(d2d, g, RectF{cc.x - ic / 2, cc.y - gh / 2, ic, gh}, 14, on ? accent : text);
            std::wstring t1, t2;
            if (m.id == Id::WiFi) {
                if (net.hasWifi) {
                    t1 = L"Wi-Fi";
                    t2 = !net.wifiOn ? L"Выкл." : !net.ssid.empty() ? net.ssid : L"Не подключено";
                } else {
                    t1 = L"Сеть";
                    t2 = net.online ? L"Подключено" : L"Нет подключения";
                }
            } else {
                t1 = L"Фокус";
                t2 = L"Не беспокоить";
            }
            float tx = r.x + pad + ic + pt(9) * s;
            float tw = r.right() - tx - pt(8) * s;
            drawText(d2d, t1, title_.Get(), RectF{tx, r.cy() - pt(17) * s, tw, pt(17) * s}, text);
            drawText(d2d, t2, subtitle_.Get(), RectF{tx, r.cy() + pt(1) * s, tw, pt(15) * s}, sub);
            break;
        }
        case Kind::Square: {
            MediaState md = svc_.media ? svc_.media->state() : MediaState{};
            float pad = pt(14) * s, art = pt(40) * s;
            RectF ar{r.x + pad, r.y + pad, art, art};
            if (artwork_ && md.has) {
                ComPtr<ID2D1RoundedRectangleGeometry> clip;
                env_.dev->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(ar), pt(8) * s, pt(8) * s), &clip);
                ComPtr<ID2D1Layer> layer;
                d2d->CreateLayer(&layer);
                d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                     D2D1::IdentityMatrix(), a),
                               layer.Get());
                d2d->DrawBitmap(artwork_.Get(), toD2D(ar), 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                d2d->PopLayer();
            } else {
                brush_->SetColor(offFill);
                d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(ar), pt(8) * s, pt(8) * s), brush_.Get());
                drawGlyph(d2d, L"", RectF{ar.x, ar.cy() - pt(10) * s, ar.w, pt(20) * s}, 14, sub);
            }
            float ty = ar.bottom() + pt(10) * s;
            float tw = r.w - pad * 2;
            drawText(d2d, md.has && !md.title.empty() ? md.title : L"Не играет", title_.Get(), RectF{r.x + pad, ty, tw, pt(17) * s}, text);
            if (md.has) drawText(d2d, md.artist, subtitle_.Get(), RectF{r.x + pad, ty + pt(17) * s, tw, pt(15) * s}, sub);
            // Кнопки: назад, играть/пауза, вперёд
            float by = r.bottom() - pad - pt(22) * s;
            float bw = r.w / 3;
            const wchar_t* gl[3] = {kPrev, md.playing ? kPause : kPlay, kNext};
            for (int k = 0; k < 3; ++k) {
                D2D1_COLOR_F gc = md.has ? text : sub;
                drawGlyph(d2d, gl[k], RectF{r.x + bw * k, by, bw, pt(24) * s}, k == 1 ? 22 : 14, gc);
            }
            break;
        }
        case Kind::Slider: {
            bool display = m.id == Id::Display;
            float v = display ? (svc_.brightness ? svc_.brightness->brightness() : 0.5f)
                              : (svc_.audio ? (svc_.audio->muted() ? 0.0f : svc_.audio->volume()) : 0.5f);
            bool enabled = display ? (svc_.brightness && svc_.brightness->supported()) : (svc_.audio != nullptr);
            float pad = pt(16) * s;
            drawText(d2d, display ? L"Дисплей" : L"Звук", title_.Get(), RectF{r.x + pad, r.y + pt(10) * s, r.w - pad * 2, pt(18) * s},
                     enabled ? text : sub);
            float ty = r.y + r.h * 0.66f;
            float icon = pt(18) * s;
            float tx0 = r.x + pad + icon + pt(6) * s, tx1 = r.right() - pad - icon - pt(6) * s;
            float th = pt(c.trackHeight) * s;
            drawGlyph(d2d, display ? kSunSmall : kSpeaker, RectF{r.x + pad, ty - icon * 0.65f, icon, icon * 1.3f}, 12, enabled ? text : sub);
            drawGlyph(d2d, display ? kSunBig : kSpeakerLoud, RectF{tx1 + pt(6) * s, ty - icon * 0.65f, icon, icon * 1.3f}, 14,
                      enabled ? text : sub);
            brush_->SetColor(lightText_ ? D2D1::ColorF(1, 1, 1, 0.22f * a) : D2D1::ColorF(0, 0, 0, 0.12f * a));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tx0, ty - th / 2, tx1, ty + th / 2), th / 2, th / 2), brush_.Get());
            if (enabled) {
                brush_->SetColor(white);
                float fx = tx0 + (tx1 - tx0) * std::clamp(v, 0.0f, 1.0f);
                d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tx0, ty - th / 2, std::max(fx, tx0 + th), ty + th / 2), th / 2, th / 2),
                                          brush_.Get());
            }
            break;
        }
        case Kind::Button:
            drawText(d2d, L"Изменить пункты…", button_.Get(), RectF{r.x, r.y + (r.h - pt(16) * s) / 2, r.w, pt(16) * s}, text);
            break;
        }
    }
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
    for (auto& m : modules_) {
        if (m.id != id) continue;
        float pad = pt(16), icon = pt(18);
        float tx0 = m.rect.x + pad + icon + pt(6), tx1 = m.rect.right() - pad - icon - pt(6);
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
    case Id::Dark:
        setSystemDark(!systemDark());
        break;
    case Id::Calculator:
        hide();
        launchApp(L"calc.exe");
        break;
    case Id::Timer:
        hide();
        openShellPath(L"ms-clock:");
        break;
    case Id::Settings:
        hide();
        openShellPath(L"ms-settings:");
        break;
    case Id::NowPlaying: {
        if (!svc_.media) break;
        for (auto& m : modules_) {
            if (m.id != Id::NowPlaying) continue;
            if (p.y < m.rect.bottom() - pt(46)) break; // клик по обложке/названию — ничего
            int k = (int)((p.x - m.rect.x) / (m.rect.w / 3));
            if (k <= 0) svc_.media->previous();
            else if (k == 1) svc_.media->playPause();
            else svc_.media->next();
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
