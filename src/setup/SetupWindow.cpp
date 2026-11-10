#include "setup/SetupWindow.h"
#include "core/Lang.h"
#include "platform/AppleIcons.h"
#include "platform/Launcher.h"
#include "render/Draw2D.h"

#include <cmath>

namespace tahoe::setup {

namespace {
const float kPif = (float)kPi;

Color lerpC(const Color& a, const Color& b, float t) {
    return Color{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}
float smooth(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3 - 2 * x);
}
RectF inset(RectF r, float dx, float dy) { return RectF{r.x + dx, r.y + dy, r.w - 2 * dx, r.h - 2 * dy}; }

// Приветствие на разных языках, как у «Ассистента настройки» Mac; первое — на языке Windows
const wchar_t* kHello[] = {L"Привет", L"Hello", L"Bonjour", L"Hola", L"Hallo", L"Ciao", L"Olá", L"こんにちは", L"你好", L"안녕하세요",
                           L"Merhaba", L"Cześć", L"Hej", L"Γειά σου"};
// Значок шага над заголовком — значок раздела «Системных настроек» Mac (из выгрузки значков Apple; нет — без значка)
const wchar_t* kPageIcon[SetupWindow::PageCount] = {nullptr,
                                                    L"Localization.appex",                    // «Язык и регион»
                                                    L"Appearance.appex",                      // «Оформление»
                                                    L"DesktopSettings.appex",                 // «Рабочий стол и Dock»
                                                    L"ControlCenterSettings.appex",           // «Пункт управления» — переключатели
                                                    L"SoftwareUpdateSettingsExtension.appex", // «Обновление ПО» — настройка
                                                    nullptr};
// Названия цветов акцента — как в «Оформлении» «Системных настроек» (подпись под выбранным кружком)
const struct {
    const char* key;
    const wchar_t* title;
} kAccentNames[] = {{"multicolor", L"Многоцветный"}, {"blue", L"Синий"},     {"purple", L"Лиловый"}, {"pink", L"Розовый"}, {"red", L"Красный"},
                    {"orange", L"Оранжевый"},        {"yellow", L"Желтый"}, {"green", L"Зеленый"},  {"graphite", L"Графит"}};
} // namespace

// ───────────────────────────── настройки ─────────────────────────────

float SetupWindow::T(const char* key, float def) const { return (float)env_.cfg->setupTheme()[key].num(def); }

SpringParams SetupWindow::M(const char* key, SpringParams def) const {
    const Json& j = env_.cfg->setupMotion()[key];
    if (j.isObject()) def = SpringParams{j["response"].num(def.response), j["damping"].num(def.damping)};
    return def;
}

double SetupWindow::Mnum(const char* key, double def) const { return env_.cfg->setupMotion()[key].num(def); }

// ───────────────────────────── открытие ─────────────────────────────

void SetupWindow::open(const MonitorInfo& monitor, const Choices& initial, bool windowsDark, Backdrop* backdrop) {
    ch_ = initial;
    windowsDark_ = windowsDark;
    openSpring_ = M("open", {0.15, 1.0});
    closeSpring_ = M("close", {0.25, 1.0});
    openSpring = &openSpring_;
    closeSpring = &closeSpring_;
    page_ = Hello;
    pageT_.snap(Hello);
    const bool dark = ch_.appearance == "dark" || (ch_.appearance == "auto" && windowsDark_);
    dark_.snap(dark ? 1 : 0);
    for (const AccentSwatch& s : env_.cfg->theme().accents)
        if (s.key == ch_.accent) accentFrom_ = accentTo_ = s.color;
    accentT_.snap(1);
    helloTime_ = 0;
    // Окно — по центру рабочей области монитора
    const float s = env_.cfg->scaleFor(monitor.scale);
    const RECT& work = monitor.work;
    const int w = std::min((int)std::ceil(T("windowWidth", 680) * s), (int)(work.right - work.left));
    const int h = std::min((int)std::ceil(T("windowHeight", 520) * s), (int)(work.bottom - work.top));
    const int x = (work.left + work.right) / 2 - w / 2, y = (work.top + work.bottom) / 2 - h / 2;
    width_ = (float)w;
    height_ = (float)h;
    show(RECT{x, y, x + w, y + h}, monitor, backdrop);
}

void SetupWindow::setInstall(const InstallState& s) {
    inst_ = s;
    invalidate();
}

void SetupWindow::onHide() {
    // Закрыли, не дойдя до конца (красная кнопка, Alt+F4) — ничего не меняется. На последнем шаге всё уже установлено:
    // закрыть там — то же, что «Начать» (раньше не происходило ничего: процесс оставался без окна, оболочка не запускалась)
    if (page_ == Done) {
        if (onFinish) onFinish();
    } else if (onCancel) {
        onCancel();
    }
}

void SetupWindow::onActivated(bool active) {
    if (active_ == active) return;
    active_ = active;
    if (!active) trafficHover_ = false;
    invalidate();
}

void SetupWindow::testGo(int page) {
    page_ = std::clamp(page, 0, (int)PageCount - 1);
    pageT_.snap(page_);
    invalidate();
}

void SetupWindow::testSettle() {
    if (isOpen()) appear_.snap(1);
    pageT_.snap(pageT_.target());
    dark_.snap(dark_.target());
    accentT_.snap(accentT_.target());
    helloTime_ = std::max(helloTime_, Mnum("helloIn", 0.9) + 0.1);
    shownDone_ = inst_.done;
    for (auto& [k, s] : anims_) s.snap(s.target());
    settleFrames_ = 3; // цели элементов ставятся при рисовании — ещё несколько кадров без пружин
    invalidate();
}

void SetupWindow::testDark(bool dark) {
    dark_.snap(dark ? 1 : 0);
    invalidate();
}

bool SetupWindow::hasHit(const std::string& id) const {
    RectF r;
    return hitRect(id, r);
}

bool SetupWindow::hitRect(const std::string& id, RectF& out) const {
    for (const Hit& h : hits_)
        if (h.id == id) {
            out = h.r;
            return true;
        }
    return false;
}

// ───────────────────────────── переходы ─────────────────────────────

void SetupWindow::goTo(int page) {
    page = std::clamp(page, 0, (int)PageCount - 1);
    if (page == page_) return;
    page_ = page;
    pageT_.setTarget(page_, M("page", {0.40, 1.0}));
    press_.clear();
    if (page_ == Install) {
        shownDone_ = 0;
        stepTime_ = finishedTime_ = 0;
    }
    invalidate();
}

void SetupWindow::next() {
    switch (page_) {
    case Extras:
        goTo(Install);
        if (onInstall) onInstall(ch_);
        break;
    case Install:
        if (installFailed()) goTo(Done); // что-то не удалось — дальше по «Продолжить»; иначе — сам, когда всё отмечено
        break;
    case Done:
        if (onFinish) onFinish();
        break;
    default: goTo(page_ + 1);
    }
}

void SetupWindow::back() {
    if (hasBack(page_)) goTo(page_ - 1);
}

std::wstring SetupWindow::nextTitle(int page) const { return lang::tr(page == Done ? L"Начать" : L"Продолжить"); }

void SetupWindow::activate(const std::string& id) {
    if (id == "nav.next") return next();
    if (id == "nav.back") return back();
    if (id.rfind("lang.", 0) == 0) {
        if (ch_.lang != id.substr(5)) {
            ch_.lang = id.substr(5);
            lang::force(ch_.lang);
            // Текст шага проявляется заново — уже на новом языке
            Spring& f = anims_["langFade"];
            f.snap(0.15);
            f.setTarget(1.0, M("langFade", {0.30, 1.0}));
        }
    } else if (id.rfind("look.", 0) == 0) {
        ch_.appearance = id.substr(5);
        const bool dark = ch_.appearance == "dark" || (ch_.appearance == "auto" && windowsDark_);
        dark_.setTarget(dark ? 1 : 0, M("theme", {0.45, 1.0}));
    } else if (id.rfind("accent.", 0) == 0) {
        const std::string key = id.substr(7);
        for (const AccentSwatch& s : env_.cfg->theme().accents)
            if (s.key == key && key != ch_.accent) {
                accentFrom_ = lerpC(accentFrom_, accentTo_, (float)accentT_.value());
                accentTo_ = s.color;
                accentT_.snap(0);
                accentT_.setTarget(1, M("accent", {0.30, 1.0}));
                ch_.accent = key;
            }
    } else if (id.rfind("dock.edge.", 0) == 0) {
        ch_.dockEdge = id.substr(10);
    } else if (id == "dock.magnify") {
        ch_.magnify = !ch_.magnify;
    } else if (id.rfind("icons.", 0) == 0) {
        ch_.iconStyle = id.substr(6);
    } else if (id == "sw.autostart") {
        ch_.autostart = !ch_.autostart;
    } else if (id == "sw.clipboard") {
        ch_.clipboard = !ch_.clipboard;
    } else if (id == "sw.appstore") {
        ch_.appStore = !ch_.appStore;
    } else if (id == "sw.sounds") {
        ch_.sounds = !ch_.sounds;
    }
    invalidate();
}

// ───────────────────────────── ввод ─────────────────────────────

std::vector<RECT> SetupWindow::hitRects() { return {RECT{0, 0, (LONG)std::ceil(width_), (LONG)std::ceil(height_)}}; }

std::string SetupWindow::hitAt(float x, float y) const {
    for (auto it = hits_.rbegin(); it != hits_.rend(); ++it)
        if (it->r.contains(x, y)) return it->id;
    return {};
}

int SetupWindow::trafficAt(float x, float y) const {
    const float d = pt(P().trafficSize), x0 = pt(T("trafficX", 26)), cy = pt(T("trafficY", 26));
    for (int i = 0; i < 2; ++i) // зелёная («во весь экран») у ассистента недоступна
        if (std::hypot(x - (x0 + i * pt(P().trafficPitch)), y - cy) <= d / 2 + pt(2)) return i;
    return -1;
}

void SetupWindow::setDockSize(float t) {
    const auto& d = env_.cfg->theme().dock;
    ch_.dockSize = std::round(d.minIconSize + (d.maxIconSize - d.minIconSize) * std::clamp(t, 0.0f, 1.0f));
}

void SetupWindow::onMouse(UINT msg, POINT p) {
    if (testMode_ && !testEvent_) return; // самопроверка: настоящая мышь не вмешивается
    const float x = (float)p.x, y = (float)p.y;
    // Светофор показывает × и − при наведении на любую из кнопок [M] (как у окон Mac)
    const float d = pt(P().trafficSize), x0 = pt(T("trafficX", 26)), cy = pt(T("trafficY", 26));
    const RectF zone{x0 - d / 2 - pt(3), cy - d / 2 - pt(3), pt(P().trafficPitch) * 2 + d + pt(6), d + pt(6)};
    switch (msg) {
    case WM_MOUSEMOVE: {
        const bool th = zone.contains(x, y) || trafficPress_ >= 0;
        if (th != trafficHover_) {
            trafficHover_ = th;
            invalidate();
        }
        if (moving_) {
            POINT now;
            GetCursorPos(&now);
            moveBy(now.x - moveStart_.x, now.y - moveStart_.y);
            moveStart_ = now;
            return;
        }
        if (draggingSize_) {
            setDockSize(sizeDrag_.drag(sizeTrack_, x));
            invalidate();
            return;
        }
        // Увели курсор с нажатой кнопки — она уже не нажата (вернулся — снова нажата), как у Mac
        if (!press_.empty()) {
            const bool in = hitAt(x, y) == press_;
            if (in != pressInside_) {
                pressInside_ = in;
                invalidate();
            }
        }
        return;
    }
    case WM_MOUSELEAVE:
        if (trafficHover_ && trafficPress_ < 0) {
            trafficHover_ = false;
            invalidate();
        }
        return;
    case WM_LBUTTONDOWN: {
        if (int t = trafficAt(x, y); t >= 0) {
            trafficPress_ = t;
            invalidate();
            return;
        }
        const std::string h = hitAt(x, y);
        if (h.empty()) {
            // Пустое место — окно тянется за него, как за заголовок
            moving_ = true;
            GetCursorPos(&moveStart_);
            return;
        }
        press_ = h;
        pressInside_ = true;
        if (h.rfind("lang.", 0) == 0) {
            // Строка списка выбирается нажатием, как у таблиц Mac
            activate(h);
            press_.clear();
        } else if (h == "dock.size") {
            const auto& dk = env_.cfg->theme().dock;
            const float t0 = (ch_.dockSize - dk.minIconSize) / std::max(1.0f, dk.maxIconSize - dk.minIconSize);
            setDockSize(sizeDrag_.press(sizeTrack_, x, t0, pt(env_.cfg->theme().slider.grabSlop)));
            draggingSize_ = true;
        }
        invalidate();
        return;
    }
    case WM_LBUTTONUP: {
        if (trafficPress_ >= 0) {
            const int was = trafficPress_;
            trafficPress_ = -1;
            invalidate();
            if (trafficAt(x, y) == was) {
                if (was == 0) hide(true); // закрыть — ассистент без изменений (onHide → onCancel)
                else if (!testMode_) minimizeWindow(inputWindow());
            }
            return;
        }
        if (moving_) {
            moving_ = false;
            return;
        }
        const std::string was = press_;
        press_.clear();
        pressInside_ = false;
        if (draggingSize_) {
            draggingSize_ = false;
            sizeDrag_.release();
        } else if (!was.empty() && hitAt(x, y) == was) {
            activate(was);
        }
        invalidate();
        return;
    }
    }
}

bool SetupWindow::onKeyMsg(UINT msg, WPARAM wp) {
    if (msg != WM_KEYDOWN) return msg == WM_CHAR; // буквы — не наши; Alt+F4 — Windows
    auto cycle = [&](std::initializer_list<const char*> ids, const std::string& cur, int dir) {
        const std::vector<const char*> v(ids);
        int i = 0;
        for (int k = 0; k < (int)v.size(); ++k)
            if (cur == v[k]) i = k;
        activate(v[std::clamp(i + dir, 0, (int)v.size() - 1)]);
    };
    const int dir = wp == VK_LEFT || wp == VK_UP ? -1 : 1;
    switch (wp) {
    case VK_RETURN:
        // Enter — основная кнопка; она на миг «нажимается», как у Mac
        if (hasNext(page_)) {
            anims_["nav.next#p"].snap(1);
            next();
        }
        return true;
    case VK_ESCAPE:
        back(); // Esc — «Назад»; закрывает ассистент красная кнопка (или Ctrl+W)
        return true;
    case 'W':
        if (GetKeyState(VK_CONTROL) < 0) {
            hide(true);
            return true;
        }
        return false;
    case VK_LEFT:
    case VK_RIGHT:
    case VK_UP:
    case VK_DOWN:
        if (page_ == Language) cycle({"lang.ru", "lang.en"}, "lang." + ch_.lang, dir);
        else if (page_ == Appearance) cycle({"look.light", "look.dark", "look.auto"}, "look." + ch_.appearance, dir);
        else if (page_ == Dock) cycle({"dock.edge.left", "dock.edge.bottom", "dock.edge.right"}, "dock.edge." + ch_.dockEdge, dir);
        return true;
    }
    return false;
}

// ───────────────────────────── анимация ─────────────────────────────

float SetupWindow::anim(const std::string& id, double target, const SpringParams& p) {
    auto it = anims_.find(id);
    if (it == anims_.end()) it = anims_.emplace(id, Spring(target)).first;
    if (it->second.target() != target) {
        if (settleFrames_ > 0) it->second.snap(target); // снимок «после анимации»
        else it->second.setTarget(target, p);
        // Цель сменилась при рисовании — нужен следующий кадр: иначе часы останавливаются (в этом кадре ещё ничего не
        // двигалось), и кольцо выбора, «таблетка» переключателя замирают до следующего движения мыши
        invalidate();
    }
    return (float)it->second.value();
}

bool SetupWindow::tickContent(double dt) {
    bool moving = pageT_.step(dt);
    moving |= dark_.step(dt);
    moving |= accentT_.step(dt);
    for (auto& [k, s] : anims_) moving |= s.step(dt);
    if (settleFrames_ > 0) {
        --settleFrames_;
        moving = true;
    }
    clock_ += dt;
    // «Привет»: приветствия сменяют друг друга, пока шаг виден
    if (page_ == Hello || pageT_.value() < 0.999) {
        helloTime_ += dt;
        moving = true;
    }
    // Установка: шаги отмечаются по одному; всё отмечено — немного погодя «Готово»
    if (page_ == Install) {
        stepTime_ += dt;
        if (shownDone_ < inst_.done && stepTime_ >= Mnum("installStep", 0.55)) {
            ++shownDone_;
            stepTime_ = 0;
        }
        if (inst_.finished && shownDone_ >= inst_.done) {
            finishedTime_ += dt;
            if (finishedTime_ >= Mnum("installHold", 0.8) && !installFailed()) goTo(Done);
        }
        // Крутится индикатор ожидания; установка не удалась и ждёт «Продолжить» — стоит (кадры — только от пружин)
        if (!installFailed()) moving = true;
    }
    return moving;
}

// ───────────────────────────── раскладка ─────────────────────────────

void SetupWindow::layout() {
    // Кнопки внизу справа одной ширины — по самой длинной надписи [M] s2/s8 (листы «Системных настроек»); новая надпись
    // («Начать» на последнем шаге) — ширина перетекает пружиной
    const Font f = design().font(P().buttonTextSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    float wMax = design().measureRaw(f, nextTitle(page_));
    if (hasBack(page_)) wMax = std::max(wMax, design().measureRaw(f, lang::tr(L"Назад")));
    const float target = std::max(pt(T("buttonMinWidth", 90)), std::ceil(wMax + pt(T("buttonPadH", 13)) * 2));
    const float bw = std::round(anim("nav.width", target, M("buttonWidth", {0.25, 1.0})));
    const float bh = pt(T("buttonHeight", 28));
    const float right = width_ - pt(T("buttonRight", 20)), bottom = height_ - pt(T("buttonBottom", 20));
    nextBtn_ = RectF{std::round(right - bw), std::round(bottom - bh), bw, bh};
    backBtn_ = RectF{nextBtn_.x - std::round(pt(T("buttonGap", 12))) - bw, nextBtn_.y, bw, bh};
}

// ───────────────────────────── окно ─────────────────────────────

void SetupWindow::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) {
    layout();
    // Окно Mac — сплошной фон окна (как у «Системных настроек»: белый / тёмно-серый), «непрерывные» углы, мягкая тень;
    // тот же шейдер стекла с непрозрачным тинтом (как ui/TahoeWindow)
    const float d = (float)dark_.value();
    GlassStyle s = d > 0.5f ? env_.cfg->theme().controlGlassDark : env_.cfg->theme().controlGlassLight;
    Color bgc = C(&PrefsColors::windowGlass);
    bgc.a = 1;
    s.tint = bgc;
    s.refraction = 0;
    s.rim = s.specular = s.innerLine = s.innerGlow = 0;
    s.outline = Color{0, 0, 0, 0};
    s.labScale = 0;
    s.regionTint = 0;
    s.edgeSigma = 0;
    s.adaptAmount = s.adaptAmountDark = 0;
    s.shadowRadius = T("shadowRadius", 34);
    s.shadowOpacity = (T("shadowOpacity", 0.22f) + (T("shadowOpacityDark", 0.45f) - T("shadowOpacity", 0.22f)) * d) * (active_ ? 1.0f : T("shadowInactive", 0.7f));
    s.shadowOffsetY = T("shadowOffsetY", 10);
    glassShape(rtv, w, h, bg, s, RectF{0, 0, width_, height_}, pt(P().windowRadius), appear, 0);
}

void SetupWindow::drawContent(ID2D1DeviceContext* d2d, float appear) {
    hits_.clear();
    const float pos = (float)pageT_.value();
    const float slide = pt(T("slide", 36));
    for (int i = 0; i < PageCount; ++i) {
        const float off = (float)i - pos;
        if (std::fabs(off) >= 1.0f) continue;
        const float pa = smooth(1 - std::fabs(off) * T("pageFade", 1.4f));
        if (pa <= 0.002f) continue;
        drawPage(d2d, i, off * slide, appear * pa);
    }
    drawButtons(d2d, appear);
    drawChrome(d2d, appear);
}

void SetupWindow::drawChrome(ID2D1DeviceContext* d2d, float a) {
    ID2D1Factory1* f = env_.dev->d2dFactory.Get();
    const float n = env_.cfg->theme().cornerExponent, r = pt(P().windowRadius), d = (float)dark_.value();
    // Контур 1 px целиком снаружи окна [M] s3, s7, s8 (как у «Системных настроек»): в светлом — серый, в тёмном — чёрный
    const float px = std::max(1.0f, std::round(pt(1)));
    if (auto outer = makeContinuousRect(f, D2D1::RectF(-px / 2, -px / 2, width_ + px / 2, height_ + px / 2), r + px / 2, n))
        d2d->DrawGeometry(outer.Get(), brush(C(active_ ? &PrefsColors::windowOutline : &PrefsColors::windowOutlineInactive), a), px);
    // Кромка 1 px внутри: по верху светлее, к концу верхних углов сходит к боковой [M]
    if (auto rim = makeContinuousRect(f, D2D1::RectF(pt(0.5f), pt(0.5f), width_ - pt(0.5f), height_ - pt(0.5f)), r - pt(0.5f), n)) {
        auto sideOf = [](const PrefsColors& c) { return c.windowRimColor.r > 0.5f ? c.windowRimColor : c.windowRimTop; };
        Color top = C(&PrefsColors::windowRimTop), side = lerpC(sideOf(P().light), sideOf(P().dark), d);
        const float dim = active_ ? 1.0f : P().windowRimInactive;
        const D2D1_GRADIENT_STOP st[3] = {{0.0f, D2D1::ColorF(top.r, top.g, top.b, top.a * dim * a)},
                                          {std::min(0.5f, r / std::max(1.0f, height_)), D2D1::ColorF(side.r, side.g, side.b, side.a * dim * a)},
                                          {1.0f, D2D1::ColorF(side.r, side.g, side.b, side.a * dim * a)}};
        ComPtr<ID2D1GradientStopCollection> coll;
        ComPtr<ID2D1LinearGradientBrush> gb;
        if (SUCCEEDED(d2d->CreateGradientStopCollection(st, 3, &coll)) &&
            SUCCEEDED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, height_)), coll.Get(), &gb)))
            d2d->DrawGeometry(rim.Get(), gb.Get(), std::max(1.0f, pt(P().windowRim)));
    }
    // Светофор (как у «Системных настроек»): серый, пока окно не в фокусе; × − при наведении; «во весь экран» недоступна
    const auto& S = env_.cfg->theme().settings;
    const Color lights[3] = {S.trafficRed, S.trafficYellow, S.trafficGreen};
    const Color rims[3] = {S.trafficRedRim, S.trafficYellowRim, S.trafficGreenRim};
    const float dia = pt(P().trafficSize), x0 = pt(T("trafficX", 26)), cy = pt(T("trafficY", 26));
    for (int i = 0; i < 3; ++i) {
        const float cx = x0 + i * pt(P().trafficPitch);
        const bool lit = (active_ || trafficHover_) && i != 2;
        Color col = lit ? lights[i] : C(&PrefsColors::trafficInactive), rc = lit ? rims[i] : C(&PrefsColors::trafficInactiveRim);
        if (trafficPress_ == i) col = lerpC(col, Color{0, 0, 0, col.a}, 0.2f), rc = lerpC(rc, Color{0, 0, 0, rc.a}, 0.2f);
        // [M] кромка 1 px по самому краю — сплошная, середина на 1 px меньше замещением (полупрозрачная серая — в слое)
        const float rw = std::max(1.0f, pt(1.0f));
        const float la = std::max(col.a, rc.a) * a;
        ComPtr<ID2D1Layer> layer;
        const bool useLayer = la < 0.999f && SUCCEEDED(d2d->CreateLayer(&layer));
        if (useLayer)
            d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), la), layer.Get());
        const float ka = useLayer ? a / la : a;
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), dia / 2, dia / 2), brush(Color{rc.r, rc.g, rc.b, std::min(1.0f, rc.a * ka)}, 1));
        d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), dia / 2 - rw, dia / 2 - rw), brush(Color{col.r, col.g, col.b, std::min(1.0f, col.a * ka)}, 1));
        d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        if (useLayer) d2d->PopLayer();
        if (!trafficHover_ || i == 2) continue;
        ID2D1SolidColorBrush* g = brush(Color{0, 0, 0, 0.55f}, a);
        const float k = dia * 0.21f, sw = std::max(1.0f, pt(1.1f));
        if (i == 0) {
            d2d->DrawLine(D2D1::Point2F(cx - k, cy - k), D2D1::Point2F(cx + k, cy + k), g, sw);
            d2d->DrawLine(D2D1::Point2F(cx - k, cy + k), D2D1::Point2F(cx + k, cy - k), g, sw);
        } else {
            d2d->DrawLine(D2D1::Point2F(cx - k * 1.25f, cy), D2D1::Point2F(cx + k * 1.25f, cy), g, sw);
        }
    }
}

// ───────────────────────────── цвета и примитивы ─────────────────────────────

Color SetupWindow::C(Color PrefsColors::*f) const { return lerpC(P().light.*f, P().dark.*f, (float)dark_.value()); }

Color SetupWindow::pal(Color Palette::*f) const { return lerpC(env_.cfg->theme().light.*f, env_.cfg->theme().dark.*f, (float)dark_.value()); }

Color SetupWindow::accentColor() const { return lerpC(accentFrom_, accentTo_, (float)accentT_.value()); }

ID2D1SolidColorBrush* SetupWindow::brush(Color c, float a) {
    brush_->SetColor(D2D1::ColorF(c.r, c.g, c.b, c.a * a));
    return brush_.Get();
}

ID2D1StrokeStyle* SetupWindow::roundStroke() {
    if (!roundStroke_)
        env_.dev->d2dFactory->CreateStrokeStyle(
            D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0,
            &roundStroke_);
    return roundStroke_.Get();
}

void SetupWindow::fillRound(ID2D1DeviceContext* d2d, RectF r, float radius, Color c, float a) {
    if (c.a * a <= 0.002f || r.w <= 0 || r.h <= 0) return;
    if (radius <= 0.01f) {
        d2d->FillRectangle(toD2D(r), brush(c, a));
        return;
    }
    if (radius >= std::min(r.w, r.h) * 0.5f - 0.01f) {
        const float rr = std::min(r.w, r.h) * 0.5f;
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(r), rr, rr), brush(c, a));
        return;
    }
    if (auto geo = makeContinuousRect(env_.dev->d2dFactory.Get(), toD2D(r), radius, env_.cfg->theme().cornerExponent))
        d2d->FillGeometry(geo.Get(), brush(c, a));
}

void SetupWindow::text(ID2D1DeviceContext* d2d, const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, RectF box, Color c, float a,
                       TextAlign align, bool raw) {
    if (c.a * a <= 0.002f || s.empty()) return;
    const Font f = design().font(sizePt, scale(), w, align);
    if (raw) design().drawTextRaw(d2d, f, s, toD2D(box), brush(c, a));
    else design().drawText(d2d, f, s, toD2D(box), brush(c, a));
}

ID2D1Bitmap* SetupWindow::png(const std::wstring& path) {
    if (path.empty()) return nullptr;
    auto it = pngs_.find(path);
    if (it != pngs_.end()) return it->second.Get();
    ComPtr<ID2D1Bitmap> bmp;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    IWICImagingFactory* wic = env_.dev->wic.Get();
    if (wic && SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        env_.dev->d2d->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
    pngs_[path] = bmp;
    return bmp.Get();
}

void SetupWindow::drawCheckMark(ID2D1DeviceContext* d2d, D2D1_POINT_2F c, float size, float t, Color col, float a, float width) {
    t = std::clamp(t, 0.0f, 1.0f);
    if (t <= 0.001f || col.a * a <= 0.002f) return;
    // Галочка рисуется штрихом: короткое плечо, потом длинное
    const D2D1_POINT_2F p0{c.x - size * 0.30f, c.y + size * 0.02f}, p1{c.x - size * 0.08f, c.y + size * 0.24f}, p2{c.x + size * 0.32f, c.y - size * 0.22f};
    const float l1 = std::hypot(p1.x - p0.x, p1.y - p0.y), l2 = std::hypot(p2.x - p1.x, p2.y - p1.y);
    const float len = (l1 + l2) * t;
    if (len <= l1) {
        const float k = len / l1;
        d2d->DrawLine(p0, D2D1::Point2F(p0.x + (p1.x - p0.x) * k, p0.y + (p1.y - p0.y) * k), brush(col, a), width, roundStroke());
        return;
    }
    const float k = (len - l1) / l2;
    ComPtr<ID2D1PathGeometry> geo;
    env_.dev->d2dFactory->CreatePathGeometry(&geo);
    ComPtr<ID2D1GeometrySink> sink;
    if (geo && SUCCEEDED(geo->Open(&sink))) {
        sink->BeginFigure(p0, D2D1_FIGURE_BEGIN_HOLLOW);
        const D2D1_POINT_2F pts[2] = {p1, D2D1::Point2F(p1.x + (p2.x - p1.x) * k, p1.y + (p2.y - p1.y) * k)};
        sink->AddLines(pts, 2);
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->Close();
        d2d->DrawGeometry(geo.Get(), brush(col, a), width, roundStroke());
    }
}

void SetupWindow::drawCheckCircle(ID2D1DeviceContext* d2d, D2D1_POINT_2F c, float radius, float t, Color fill, float a, float stroke) {
    // Круг цвета акцента вырастает, в нём штрихом рисуется белая галочка (как «checkmark.circle.fill»)
    t = std::clamp(t, 0.0f, 1.2f);
    if (t <= 0.001f) return;
    const float rr = radius * (0.6f + 0.4f * std::min(1.0f, t));
    d2d->FillEllipse(D2D1::Ellipse(c, rr, rr), brush(fill, a * std::min(1.0f, t * 1.6f)));
    drawCheckMark(d2d, c, radius * 1.15f, (t - 0.25f) / 0.75f, Color{1, 1, 1, 1}, a, stroke);
}

void SetupWindow::drawSpinner(ID2D1DeviceContext* d2d, D2D1_POINT_2F c, float size, float a) {
    // Индикатор ожидания macOS (как у «Системных настроек»): 8 лепестков, яркость бежит по кругу
    const double phase = std::fmod(clock_ / std::max(0.1, Mnum("spinnerPeriod", 1.0)), 1.0);
    const int n = 8;
    for (int i = 0; i < n; ++i) {
        const float ang = (float)(2 * kPi * i / n - kPi / 2);
        const float r0 = size * 0.22f, r1 = size * 0.48f;
        const double lead = std::fmod(phase * n - i + n, (double)n) / n;
        const float alpha = 0.25f + 0.75f * (float)(1.0 - lead);
        d2d->DrawLine(D2D1::Point2F(c.x + std::cos(ang) * r0, c.y + std::sin(ang) * r0), D2D1::Point2F(c.x + std::cos(ang) * r1, c.y + std::sin(ang) * r1),
                      brush(C(&PrefsColors::secondaryLabel), a * alpha), std::max(1.0f, size * 0.12f), roundStroke());
    }
}

// ───────────────────────────── элементы «Системных настроек» ─────────────────────────────

void SetupWindow::drawGroup(ID2D1DeviceContext* d2d, RectF r, float a, std::initializer_list<float> separators) {
    // Группа строк: скруглённая плашка темнее фона окна, между строками — линия 1 px с полями 10 [M] s3
    fillRound(d2d, r, pt(P().groupRadius), C(&PrefsColors::groupBackground), a);
    const float hair = std::max(1.0f, std::round(pt(1)));
    for (float y : separators)
        d2d->FillRectangle(D2D1::RectF(r.x + pt(P().separatorInset), std::round(y) - hair, r.right() - pt(P().separatorInset), std::round(y)),
                           brush(C(&PrefsColors::groupSeparator), a));
}

void SetupWindow::drawButton(ID2D1DeviceContext* d2d, RectF r, const std::wstring& title, bool isDefault, const std::string& id, float a) {
    // Кнопка Mac [M] s8: «непрерывный» угол, серая заливка; основная — цвета акцента с белой надписью, но только в окне
    // в фокусе (у окна не в фокусе она как обычная). Нажатая — темнее; при наведении не меняется
    const float pk = anim(id + "#p", press_ == id && pressInside_ ? 1 : 0, M("press", {0.08, 1.0}));
    const float lit = anim(id + "#lit", isDefault && active_ ? 1 : 0, M("press", {0.08, 1.0}));
    const Color plain = lerpC(C(&PrefsColors::button), C(&PrefsColors::buttonPressed), pk);
    const Color acc = accentColor();
    const Color accPressed = lerpC(acc, Color{0, 0, 0, 1}, T("defaultPressedDarken", 0.18f));
    const Color def = lerpC(acc, accPressed, pk);
    fillRound(d2d, r, pt(T("buttonRadius", 8)), lerpC(plain, def, lit), a);
    const Color tc = lerpC(C(&PrefsColors::buttonText), C(&PrefsColors::buttonDefaultText), lit);
    text(d2d, title, P().buttonTextSize, DWRITE_FONT_WEIGHT_REGULAR, r, tc, a, TextAlign::Center, true);
    hit(r, id);
}

void SetupWindow::drawSwitch(ID2D1DeviceContext* d2d, RectF r, const std::string& id, bool on, float a) {
    // Переключатель «Системных настроек» [M] s5: дорожка 36 × 16, «таблетка» 21 × 13.5; дорожка — серая / цвета акцента.
    // Нажали — «таблетка» вспухает стеклом (ручка-стекло ползунков, ui/Slider.h), перебегает на другую сторону и снова
    // становится белой [≈ Liquid Glass macOS 26]
    const float t = anim(id + "#k", on ? 1 : 0, M("switchKnob", {0.24, 0.82}));
    const float tc = anim(id + "#c", on ? 1 : 0, M("switchColor", {0.12, 1.0}));
    const bool held = press_ == id && pressInside_;
    const bool travelling = std::fabs(t - (on ? 1.0f : 0.0f)) > 0.06f;
    const float g = anim(id + "#g", held || travelling ? 1 : 0, M("knobGlass", {0.12, 1.0}));
    fillRound(d2d, r, r.h / 2, lerpC(C(&PrefsColors::switchOff), accentColor(), tc), a);
    const float in = pt(P().switchKnobInset), kh = pt(P().switchKnobHeight);
    const float kw = pt(P().switchKnobWidth) * (1 + P().switchPressStretch * g);
    const float x = r.x + in + (r.w - in * 2 - kw) * std::clamp(t, -0.06f, 1.06f);
    fillRound(d2d, RectF{x, r.cy() - kh / 2 + pt(0.5f), kw, kh}, kh / 2, C(&PrefsColors::switchKnobShadow), a * (1 - g));
    const Palette& pl = dark_.value() > 0.5 ? env_.cfg->theme().dark : env_.cfg->theme().light;
    const float gw = kw + pt(T("switchGlassGrowW", 7)), gh = kh + pt(T("switchGlassGrowH", 6));
    const GlassKnobStyle st = sliderGlassStyle(pl, gw, gh, gh / 2, pt(P().knobGlowDy));
    drawGlassKnob(d2d, D2D1::Point2F(x + kw / 2, r.cy()), kw, kh, g, a, st, toD2D(C(&PrefsColors::switchKnob)), brush_.Get());
    hit(inset(r, -pt(4), -pt(4)), id); // нажимается сам переключатель, не подпись строки (как у Mac)
}

void SetupWindow::drawSegmented(ID2D1DeviceContext* d2d, RectF r, const std::string& id,
                                const std::vector<std::pair<std::string, std::wstring>>& opts, const std::string& cur, float a) {
    // Сегменты «Системных настроек» [M] s6: серая плашка, выбранный — цвета акцента с белой надписью. Выбрали другой — плашка
    // едет к нему стеклом (как ручки ползунков) и снова становится цветной [≈ Liquid Glass macOS 26]
    const float rad = pt(P().segmentRadius);
    fillRound(d2d, r, rad, C(&PrefsColors::segmentFill), a);
    const int n = (int)opts.size();
    int sel = 0;
    for (int i = 0; i < n; ++i)
        if (opts[i].first == cur) sel = i;
    const float sw = r.w / (float)std::max(1, n);
    const float pos = anim(id + "#pos", sel, M("segment", {0.28, 0.86}));
    const bool held = press_.rfind(id + ".", 0) == 0 && pressInside_;
    const float g = anim(id + "#g", held || std::fabs(pos - (float)sel) > 0.04f ? 1 : 0, M("knobGlass", {0.12, 1.0}));
    const RectF plate{r.x + sw * pos, r.y, sw, r.h};
    fillRound(d2d, plate, rad, accentColor(), a * (1 - g));
    const Palette& pl = dark_.value() > 0.5 ? env_.cfg->theme().dark : env_.cfg->theme().light;
    const GlassKnobStyle st = sliderGlassStyle(pl, plate.w + pt(6), plate.h + pt(8), (plate.h + pt(8)) / 2, pt(P().knobGlowDy));
    if (g > 0.002f) drawGlassKnob(d2d, D2D1::Point2F(plate.cx(), plate.cy()), plate.w, plate.h, g, a, st, D2D1::ColorF(0, 0, 0, 0), brush_.Get());
    for (int i = 0; i < n; ++i) {
        const RectF s{r.x + sw * (float)i, r.y, sw, r.h};
        // Надпись на цветной плашке — белая; пока плашка стеклянная — обычная
        const float on = std::clamp(1 - std::fabs((float)i - pos), 0.0f, 1.0f) * (1 - g);
        text(d2d, opts[i].second, P().textSize, DWRITE_FONT_WEIGHT_REGULAR, s, lerpC(C(&PrefsColors::label), C(&PrefsColors::segmentSelectedText), on), a,
             TextAlign::Center);
        hit(s, id + "." + opts[i].first);
    }
}

void SetupWindow::drawTile(ID2D1DeviceContext* d2d, RectF r, const std::string& id, bool on, const std::wstring& name, float a,
                           const std::function<void(RectF)>& picture) {
    // Плитка выбора [M] s5 («Оформление»): картинка, у выбранной — кольцо цвета акцента через зазор, подпись под плиткой
    // (выбранная — полужирная). Нажатие и наведение плитку не меняют
    const float sel = anim(id + "#s", on ? 1 : 0, M("select", {0.12, 1.0}));
    picture(r);
    const float e = pt(T("tileRingWidth", 3)), gap = pt(T("tileRingGap", 2)) + e * 0.5f;
    const RectF ring{r.x - gap, r.y - gap, r.w + gap * 2, r.h + gap * 2};
    if (sel > 0.002f)
        if (auto geo = makeContinuousRect(env_.dev->d2dFactory.Get(), toD2D(ring), pt(T("tileRadius", 13.5f)) + gap, env_.cfg->theme().cornerExponent))
            d2d->DrawGeometry(geo.Get(), brush(accentColor(), a * sel), e);
    text(d2d, name, T("tileLabelSize", 13), on ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_REGULAR,
         RectF{r.x - pt(24), r.bottom() + pt(T("tileLabelGap", 8)), r.w + pt(48), pt(18)}, on ? C(&PrefsColors::label) : C(&PrefsColors::secondaryLabel), a,
         TextAlign::Center);
    hit(inset(r, -pt(4), -pt(4)), id);
}

void SetupWindow::drawSwatches(ID2D1DeviceContext* d2d, RectF row, float a) {
    // Кружки акцента «Системных настроек» [M] s4/s5: 24 через 12 у правого края строки, кромка 1 px темнее; у выбранного —
    // кольцо его цвета и название под ним
    const auto& sw = env_.cfg->theme().accents;
    const float d = pt(P().swatchSize), gap = pt(P().swatchGap);
    float x = row.right() - pt(P().rowInset) - d * (float)sw.size() - gap * (float)(sw.size() - 1);
    const float cy = row.y + pt(P().rowPadV) + d / 2;
    for (const AccentSwatch& s : sw) {
        const float cx = x + d / 2;
        const std::string id = "accent." + s.key;
        const bool on = ch_.accent == s.key;
        const float sel = anim(id + "#s", on ? 1 : 0, M("select", {0.12, 1.0}));
        if (s.key == "multicolor") drawMulticolorDot(d2d, env_.dev->d2dFactory.Get(), brush_.Get(), cx, cy, d / 2, a);
        else d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2, d / 2), brush(s.color, a));
        const float rw = std::max(1.0f, pt(0.75f));
        const Color rim = s.key == "multicolor" ? Color{0, 0, 0, P().swatchRim} : lerpC(s.color, Color{0, 0, 0, 1}, P().swatchRim);
        d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2 - rw / 2, d / 2 - rw / 2), brush(rim, a), rw);
        if (sel > 0.002f) {
            const float rr = d / 2 + pt(P().swatchRing);
            d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rr, rr), brush(s.key == "multicolor" ? C(&PrefsColors::checkOn) : s.color, a * sel),
                             pt(P().swatchRingWidth));
            const wchar_t* title = L"";
            for (const auto& nm : kAccentNames)
                if (s.key == nm.key) title = nm.title;
            const float ly = cy + d / 2 + pt(P().swatchLabelGap);
            text(d2d, title, P().tileLabelSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{cx - pt(60), ly, pt(120), pt(14)}, C(&PrefsColors::secondaryLabel), a * sel,
                 TextAlign::Center);
        }
        hit(RectF{cx - d / 2 - gap / 2, cy - d / 2 - pt(4), d + gap, d + pt(8)}, id);
        x += d + gap;
    }
}

void SetupWindow::drawThumb(ID2D1DeviceContext* d2d, RectF r, int mode, float a) {
    // Картинка Mac из выгрузки («Оформление»: окна на обоях) — как в «Системных настройках»; нет выгрузки — своя
    static const wchar_t* kNames[3] = {L"AppearanceAuto", L"AppearanceLight", L"AppearanceDark"};
    if (ID2D1Bitmap* bmp = png(appleicons::asset(L"Appearance.appex", std::wstring(kNames[mode]) + L"@2x.png"))) {
        d2d->DrawBitmap(bmp, toD2D(r), a, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        return;
    }
    auto half = [&](RectF part, bool dark) {
        d2d->PushAxisAlignedClip(toD2D(part), D2D1_ANTIALIAS_MODE_ALIASED);
        fillRound(d2d, r, pt(T("tileRadius", 13.5f)), dark ? Color{0.10f, 0.13f, 0.30f, 1} : Color{0.42f, 0.66f, 0.95f, 1}, a);
        const RectF win{r.x + r.w * 0.12f, r.y + r.h * 0.16f, r.w * 0.76f, r.h * 0.66f};
        fillRound(d2d, win, pt(6), dark ? Color{0.16f, 0.16f, 0.18f, 1} : Color{0.98f, 0.98f, 0.99f, 1}, a);
        fillRound(d2d, RectF{win.x + pt(8), win.y + pt(10), win.w * 0.5f, pt(6)}, pt(3), accentColor(), a);
        fillRound(d2d, RectF{win.x + pt(8), win.y + pt(22), win.w * 0.36f, pt(5)}, pt(2.5f), dark ? Color{1, 1, 1, 0.3f} : Color{0, 0, 0, 0.18f}, a);
        d2d->PopAxisAlignedClip();
    };
    if (mode == 0) {
        half(RectF{r.x, r.y, r.w / 2, r.h}, false);
        half(RectF{r.cx(), r.y, r.w / 2, r.h}, true);
    } else {
        half(r, mode == 2);
    }
}

void SetupWindow::drawDockThumb(ID2D1DeviceContext* d2d, RectF r, int edge, float a) {
    // Маленький экран: обои, строка меню и Dock у выбранного края
    const float d = (float)dark_.value();
    const float rad = pt(T("tileRadius", 13.5f));
    ComPtr<ID2D1GradientStopCollection> stops;
    ComPtr<ID2D1LinearGradientBrush> g;
    const D2D1_GRADIENT_STOP st[2] = {{0, D2D1::ColorF(0.30f - 0.16f * d, 0.55f - 0.33f * d, 0.92f - 0.42f * d, a)},
                                      {1, D2D1::ColorF(0.95f - 0.55f * d, 0.70f - 0.48f * d, 0.78f - 0.38f * d, a)}};
    auto shape = makeContinuousRect(env_.dev->d2dFactory.Get(), toD2D(r), rad, env_.cfg->theme().cornerExponent);
    if (shape && SUCCEEDED(d2d->CreateGradientStopCollection(st, 2, &stops)) &&
        SUCCEEDED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(r.x, r.y), D2D1::Point2F(r.right(), r.bottom())),
                                                 stops.Get(), &g)))
        d2d->FillGeometry(shape.Get(), g.Get());
    // Строка меню
    if (shape) {
        ComPtr<ID2D1Layer> layer;
        d2d->CreateLayer(&layer);
        d2d->PushLayer(D2D1::LayerParameters(D2D1::RectF(r.x, r.y, r.right(), r.y + pt(8)), shape.Get()), layer.Get());
        d2d->FillRectangle(toD2D(r), brush(lerpC(Color{1, 1, 1, 0.45f}, Color{0, 0, 0, 0.30f}, d), a));
        d2d->PopLayer();
    }
    const int n = 5;
    const float icon = pt(10), gap = pt(3), padd = pt(3.5f);
    const float len = n * icon + (n - 1) * gap + padd * 2, thick = icon + padd * 2;
    RectF dock;
    if (edge == 1) dock = RectF{r.cx() - len / 2, r.bottom() - thick - pt(5), len, thick};
    else if (edge == 0) dock = RectF{r.x + pt(5), r.cy() + pt(4) - len / 2, thick, len};
    else dock = RectF{r.right() - thick - pt(5), r.cy() + pt(4) - len / 2, thick, len};
    fillRound(d2d, dock, pt(6), lerpC(Color{1, 1, 1, 0.55f}, Color{0.12f, 0.12f, 0.14f, 0.6f}, d), a);
    static const Color kIcons[5] = {{0.20f, 0.55f, 1, 1}, {0.30f, 0.80f, 0.40f, 1}, {1, 0.62f, 0.18f, 1}, {0.95f, 0.30f, 0.38f, 1}, {0.62f, 0.42f, 0.95f, 1}};
    for (int i = 0; i < n; ++i) {
        const float o = padd + i * (icon + gap);
        const RectF ir = edge == 1 ? RectF{dock.x + o, dock.y + padd, icon, icon} : RectF{dock.x + padd, dock.y + o, icon, icon};
        fillRound(d2d, ir, icon * 0.24f, kIcons[i], a);
    }
}

// ───────────────────────────── шаги ─────────────────────────────

void SetupWindow::drawPage(ID2D1DeviceContext* d2d, int page, float dx, float a) {
    const float cx = std::round(width_ / 2 + dx);
    const bool current = page == page_;
    const size_t hitsBefore = hits_.size();
    // Сменили язык — текст шага проявляется заново
    if (current) {
        auto it = anims_.find("langFade");
        if (it != anims_.end()) a *= (float)it->second.value();
    }
    switch (page) {
    case Hello: drawHello(d2d, cx, a); break;
    case Language: drawLanguage(d2d, cx, a); break;
    case Appearance: drawAppearance(d2d, cx, a); break;
    case Dock: drawDock(d2d, cx, a); break;
    case Extras: drawExtras(d2d, cx, a); break;
    case Install: drawInstall(d2d, cx, a); break;
    case Done: drawDone(d2d, cx, a); break;
    }
    // Нажимается только текущий шаг (соседний во время перехода — нет)
    if (!current) hits_.resize(hitsBefore);
}

void SetupWindow::drawHeader(ID2D1DeviceContext* d2d, int page, float cx, const std::wstring& title, const std::wstring& sub, float a) {
    // Шапка — как шапка раздела «Системных настроек» [M] s1/s3: значок 52 по центру, название 22, описание 13
    const float top = pt(T("headerTop", 40)), is = pt(P().headerIcon);
    if (kPageIcon[page]) {
        const int px = (int)std::round(is);
        float canvas = (float)px;
        const std::wstring path = appleicons::settingsIcon(kPageIcon[page], appleicons::Style::Default, px, &canvas);
        if (ID2D1Bitmap* bmp = png(path)) {
            const float x = std::round(cx - canvas / 2), y = std::round(top + is / 2 - canvas / 2);
            d2d->DrawBitmap(bmp, D2D1::RectF(x, y, x + canvas, y + canvas), a, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
    }
    const float w = pt(T("contentWidth", 560));
    float y = top + is + pt(P().headerTitleGap);
    Font tf = design().font(P().headerTitleSize, scale(), (DWRITE_FONT_WEIGHT)(int)P().headerTitleWeight, TextAlign::Center);
    tf.tracking = pt(P().headerTitleTracking);
    design().drawText(d2d, tf, title, D2D1::RectF(cx - w / 2, y, cx + w / 2, y + pt(P().headerTitleLine)), brush(C(&PrefsColors::label), a));
    y += pt(P().headerTitleLine + P().headerDescGap);
    text(d2d, sub, P().headerDescSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{cx - w / 2, y, w, pt(P().headerDescLine)}, C(&PrefsColors::secondaryLabel), a,
         TextAlign::Center);
}

void SetupWindow::drawHello(ID2D1DeviceContext* d2d, float cx, float a) {
    // Приветствия сменяют друг друга: проступают из расфокуса чуть увеличиваясь, держатся, гаснут [≈ macOS «hello»]
    const double tin = Mnum("helloIn", 0.9), hold = Mnum("helloHold", 1.6), tout = Mnum("helloOut", 0.6);
    const double period = tin + hold + tout;
    const int count = (int)std::size(kHello);
    const int first = ch_.lang == "en" ? 1 : 0;
    const int idx = (int)(helloTime_ / period);
    const float ph = (float)(helloTime_ - idx * period);
    const float k = ph < tin ? smooth(ph / (float)tin) : ph < tin + hold ? 1.0f : 1 - smooth((ph - (float)(tin + hold)) / (float)tout);
    const wchar_t* word = kHello[(first + idx) % count];
    const float size = T("helloSize", 64) * (0.95f + 0.05f * (ph < tin ? k : 1.0f));
    const float w = width_ - pt(80);
    const float cy = std::round(height_ * T("helloY", 0.42f));
    const RectF box{cx - w / 2, cy - pt(size) * 0.8f, w, pt(size) * 1.6f};
    // Расфокус: копии вокруг, пока слово не стало резким
    const float blur = pt(T("helloBlurIn", 5)) * (1 - k);
    if (blur > 0.3f)
        for (int i = 0; i < 6; ++i) {
            const float ang = i * kPif / 3;
            text(d2d, word, size, DWRITE_FONT_WEIGHT_LIGHT, RectF{box.x + std::cos(ang) * blur, box.y + std::sin(ang) * blur, box.w, box.h},
                 C(&PrefsColors::label), a * k * 0.16f, TextAlign::Center, true);
        }
    text(d2d, word, size, DWRITE_FONT_WEIGHT_LIGHT, box, C(&PrefsColors::label), a * k, TextAlign::Center, true);
    const float sy = cy + pt(size) * 0.55f + pt(T("helloSubtitleGap", 18));
    text(d2d, L"Добро пожаловать в TahoeShell", T("helloSubtitleSize", 15), DWRITE_FONT_WEIGHT_REGULAR, RectF{cx - w / 2, sy, w, pt(22)},
         C(&PrefsColors::secondaryLabel), a, TextAlign::Center);
}

void SetupWindow::drawLanguage(ID2D1DeviceContext* d2d, float cx, float a) {
    drawHeader(d2d, Language, cx, L"Язык", L"На каком языке показывать TahoeShell?", a);
    // Список с выбором (как таблица Mac в фокусе): строки 30, выбранная — плашка цвета акцента с белым текстом
    const float w = pt(T("languageWidth", 340)), rh = pt(T("languageRow", 30)), pad = pt(T("languageInset", 6));
    const RectF g{std::round(cx - w / 2), pt(T("contentTop", 176)), w, rh * 2 + pad * 2};
    drawGroup(d2d, g, a);
    const struct {
        const char* id;
        const wchar_t* name;
        const wchar_t* other;
    } langs[2] = {{"lang.ru", L"Русский", L"Russian"}, {"lang.en", L"English", L"Английский"}};
    for (int i = 0; i < 2; ++i) {
        const RectF row{g.x + pad, g.y + pad + i * rh, g.w - pad * 2, rh};
        const std::string id = langs[i].id;
        const float sel = anim(id + "#s", ch_.lang == id.substr(5) ? 1 : 0, M("select", {0.12, 1.0}));
        fillRound(d2d, row, pt(T("languageRadius", 8)), accentColor(), a * sel);
        text(d2d, langs[i].name, P().textSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{row.x + pt(10), row.y, row.w - pt(20), rh},
             lerpC(C(&PrefsColors::label), Color{1, 1, 1, 1}, sel), a, TextAlign::Leading, true);
        text(d2d, langs[i].other, P().textSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{row.x + pt(10), row.y, row.w - pt(20), rh},
             lerpC(C(&PrefsColors::secondaryLabel), Color{1, 1, 1, 0.75f}, sel), a, TextAlign::Trailing, true);
        hit(row, id);
    }
}

void SetupWindow::drawAppearance(ID2D1DeviceContext* d2d, float cx, float a) {
    drawHeader(d2d, Appearance, cx, L"Оформление", L"Его можно сменить потом в Системных настройках.", a);
    const float tw = pt(T("tileWidth", 134)), th = pt(T("tileHeight", 88)), gap = pt(T("tileGap", 28)), top = pt(T("contentTop", 176));
    const float x0 = std::round(cx - (tw * 3 + gap * 2) / 2);
    const struct {
        const char* id;
        const wchar_t* name;
        int mode;
    } looks[3] = {{"look.light", L"Светлое", 1}, {"look.dark", L"Темное", 2}, {"look.auto", L"Автоматически", 0}};
    for (int i = 0; i < 3; ++i) {
        const std::string id = looks[i].id;
        const int mode = looks[i].mode;
        drawTile(d2d, RectF{x0 + i * (tw + gap), top, tw, th}, id, ch_.appearance == id.substr(5), looks[i].name, a,
                 [&](RectF pic) { drawThumb(d2d, pic, mode, a); });
    }
    // Цвет акцента — строка «Системных настроек» с кружками справа
    const float gw = pt(T("groupWidth", 560));
    const RectF row{std::round(cx - gw / 2), top + th + pt(T("tileLabelGap", 8)) + pt(18) + pt(T("groupTop", 26)), gw, pt(P().swatchRowHeight)};
    drawGroup(d2d, row, a);
    text(d2d, L"Цвет акцента", P().textSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{row.x + pt(P().rowInset), row.y + pt(P().rowPadV) + pt(4), gw * 0.3f, pt(16)},
         C(&PrefsColors::label), a);
    drawSwatches(d2d, row, a);
}

void SetupWindow::drawDock(ID2D1DeviceContext* d2d, float cx, float a) {
    drawHeader(d2d, Dock, cx, L"Dock", L"Где будет Dock и какого он размера.", a);
    const float tw = pt(T("tileWidth", 134)), th = pt(T("tileHeight", 88)), gap = pt(T("tileGap", 28)), top = pt(T("contentTop", 176));
    const float x0 = std::round(cx - (tw * 3 + gap * 2) / 2);
    const struct {
        const char* id;
        const wchar_t* name;
        int edge;
    } edges[3] = {{"dock.edge.left", L"Слева", 0}, {"dock.edge.bottom", L"Внизу", 1}, {"dock.edge.right", L"Справа", 2}};
    for (int i = 0; i < 3; ++i) {
        const std::string id = edges[i].id;
        const int edge = edges[i].edge;
        drawTile(d2d, RectF{x0 + i * (tw + gap), top, tw, th}, id, ch_.dockEdge == id.substr(10), edges[i].name, a,
                 [&](RectF pic) { drawDockThumb(d2d, pic, edge, a); });
    }
    // Группа строк, как «Рабочий стол и Dock»: размер (ползунок с подписями), увеличение, значки программ Windows
    const float gw = pt(T("groupWidth", 560));
    const float h1 = pt(P().sliderLabeledRowHeight), h2 = pt(P().rowHeight), h3 = pt(P().popupRowHeight);
    const RectF g{std::round(cx - gw / 2), top + th + pt(T("tileLabelGap", 8)) + pt(18) + pt(T("groupTop", 26)), gw, h1 + h2 + h3};
    drawGroup(d2d, g, a, {g.y + h1, g.y + h1 + h2});
    const float tx = g.x + pt(P().rowInset), right = g.right() - pt(P().rowInset);
    const Color lc = C(&PrefsColors::label);
    // 1) Размер [M] s5: ползунок 240 + поля под подписи у правого края, напротив первой строки; «малый» / «большой» под ним
    {
        const RectF row{g.x, g.y, gw, h1};
        const float lineCy = row.y + pt(P().rowPadV) + pt(8);
        text(d2d, L"Размер", P().textSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{tx, lineCy - pt(8), gw * 0.35f, pt(16)}, lc, a);
        const float side = pt(P().sliderIcon) + pt(P().sliderIconGap);
        const float tw2 = pt(P().sliderWidth) + side * 2;
        const float kw = pt(P().sliderKnobWidth), kh = pt(P().sliderKnobHeight), trh = pt(P().sliderTrack);
        const RectF tr{right - tw2, lineCy - kh / 2, tw2, kh};
        sizeTrack_ = SliderTrack{tr.x, tr.right(), kw};
        const auto& dk = env_.cfg->theme().dock;
        const float t = sizeDrag_.shown((ch_.dockSize - dk.minIconSize) / std::max(1.0f, dk.maxIconSize - dk.minIconSize));
        const float kx = sizeTrack_.knobX(t);
        const float g2 = anim("dock.size#g", draggingSize_ ? 1 : 0, env_.cfg->motion().slider.knobGlass);
        fillRound(d2d, RectF{tr.x, lineCy - trh / 2, tr.w, trh}, trh / 2, C(&PrefsColors::sliderTrack), a);
        fillRound(d2d, RectF{tr.x, lineCy - trh / 2, kx - tr.x, trh}, trh / 2, lerpC(accentColor(), lerpC(accentColor(), Color{1, 1, 1, 1}, 0.2f), g2), a);
        // Деления у концов [M] s5 (размер Dock)
        for (int i = 0; i < 2; ++i) {
            const float x = tr.x + kw / 2 + (tr.w - kw) * (float)i;
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, lineCy + trh / 2 + pt(P().sliderTickGap)), pt(1), pt(1)), brush(C(&PrefsColors::sliderTick), a));
        }
        // Ручка — белая «таблетка» с тенью; зажатая вырастает в стекло (одна на всю оболочку, ui/Slider.h)
        const RectF knob{kx - kw / 2, lineCy - kh / 2, kw, kh};
        if (g2 < 0.999f)
            for (int i = 1; i <= 3; ++i) {
                const float e = pt(0.5f) * (float)i;
                fillRound(d2d, RectF{knob.x - e, knob.y - e + pt(1), knob.w + e * 2, knob.h + e * 2}, kh / 2 + e, C(&PrefsColors::sliderKnobShadow),
                          a * (1.0f - g2) / 3.0f);
            }
        const Palette& pl = dark_.value() > 0.5 ? env_.cfg->theme().dark : env_.cfg->theme().light;
        const GlassKnobStyle st = sliderGlassStyle(pl, pt(P().knobPressWidth), pt(P().knobPressHeight), pt(P().knobPressRadius), pt(P().knobGlowDy));
        drawGlassKnob(d2d, D2D1::Point2F(kx, lineCy), kw, kh, g2, a, st, toD2D(C(&PrefsColors::sliderKnob)), brush_.Get());
        const float ly = tr.bottom() + pt(P().sliderLabelGap);
        text(d2d, L"малый", P().sliderLabelSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{tr.x, ly, tr.w / 2, pt(13)}, C(&PrefsColors::secondaryLabel), a);
        text(d2d, L"большой", P().sliderLabelSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{tr.cx(), ly, tr.w / 2, pt(13)}, C(&PrefsColors::secondaryLabel), a,
             TextAlign::Trailing);
        hit(RectF{tr.x - pt(4), row.y, tr.w + pt(8), row.h}, "dock.size");
    }
    // 2) Увеличение (по-английски Magnification — просто «Увеличение» там Zoom)
    {
        const RectF row{g.x, g.y + h1, gw, h2};
        text(d2d, lang::trc(L"Dock", L"Увеличение"), P().textSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{tx, row.y, gw * 0.5f, row.h}, lc, a, TextAlign::Leading,
             true);
        const float sw = pt(P().switchWidth), sh = pt(P().switchHeight);
        drawSwitch(d2d, RectF{right - sw, row.cy() - sh / 2, sw, sh}, "dock.magnify", ch_.magnify, a);
    }
    // 3) Значки программ Windows — сегменты
    {
        const RectF row{g.x, g.y + h1 + h2, gw, h3};
        text(d2d, L"Значки программ Windows", P().textSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{tx, row.y, gw * 0.45f, row.h}, lc, a);
        const std::vector<std::pair<std::string, std::wstring>> opts = {{"auto", lang::tr(L"Авто")}, {"plate", lang::tr(L"На подложке")},
                                                                        {"original", lang::tr(L"Как есть")}};
        float ow = 0;
        const Font f = design().font(P().textSize, scale());
        for (const auto& o : opts) ow = std::max(ow, design().measureRaw(f, o.second));
        const float w = std::ceil((ow + pt(24)) * (float)opts.size()), sh = pt(P().segmentHeight);
        drawSegmented(d2d, RectF{right - w, row.cy() - sh / 2, w, sh}, "icons", opts, ch_.iconStyle, a);
    }
}

void SetupWindow::drawExtras(ID2D1DeviceContext* d2d, float cx, float a) {
    drawHeader(d2d, Extras, cx, L"Ещё немного", L"Всё это можно поменять потом в Системных настройках.", a);
    const struct {
        const char* id;
        const wchar_t* title;
        const wchar_t* desc;
        bool on;
    } rows[4] = {{"sw.autostart", L"Запускать вместе с Windows", L"TahoeShell откроется сам, когда вы войдёте в Windows.", ch_.autostart},
                 {"sw.clipboard", L"История буфера обмена", L"Скопированное раньше — в Spotlight и по Win+V.", ch_.clipboard},
                 {"sw.appstore", L"Значки из App Store", L"Для программ, у которых есть версия для Mac: их названия ищутся в App Store.",
                  ch_.appStore},
                 {"sw.sounds", L"Звуки интерфейса", L"Короткие звуки Dock и Корзины, как на Mac.", ch_.sounds}};
    // Строки с описанием [M] s8: название 13, под ним описание 11; переключатель — напротив первой строки
    const float gw = pt(T("groupWidth", 560));
    const float rh = pt(P().rowPadV) * 2 + pt(16) + pt(P().descGap) + pt(P().descLine);
    const RectF g{std::round(cx - gw / 2), pt(T("contentTop", 176)), gw, rh * 4};
    drawGroup(d2d, g, a, {g.y + rh, g.y + rh * 2, g.y + rh * 3});
    const float tx = g.x + pt(P().rowInset), right = g.right() - pt(P().rowInset);
    const float sw = pt(P().switchWidth), sh = pt(P().switchHeight);
    for (int i = 0; i < 4; ++i) {
        const float y = g.y + rh * i;
        const float lineCy = y + pt(P().rowPadV) + pt(8);
        const float textW = right - sw - pt(P().controlGap) - tx;
        text(d2d, rows[i].title, P().textSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{tx, lineCy - pt(8), textW, pt(16)}, C(&PrefsColors::label), a);
        text(d2d, rows[i].desc, P().descSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{tx, lineCy + pt(8) + pt(P().descGap), textW, pt(P().descLine)},
             C(&PrefsColors::secondaryLabel), a);
        drawSwitch(d2d, RectF{right - sw, lineCy - sh / 2, sw, sh}, rows[i].id, rows[i].on, a);
    }
}

void SetupWindow::drawInstall(ID2D1DeviceContext* d2d, float cx, float a) {
    const bool all = inst_.finished && shownDone_ >= inst_.done;
    const bool failed = !inst_.settingsOk || !inst_.autostartOk;
    drawHeader(d2d, Install, cx, !all ? L"Настраиваем TahoeShell…" : failed ? L"Не всё удалось настроить" : L"Всё на месте",
               L"Шрифты и значки уже в папке программы — ничего скачивать не нужно.", a);
    // Не удалось (user.json не записан, задача автозапуска не создана) — серая отметка и «не удалось» в строке
    const struct {
        const wchar_t* title;
        bool ok;
    } rows[4] = {{inst_.fontsFound ? L"Шрифты SF Pro" : L"Шрифтов SF Pro нет — текст шрифтом Windows", inst_.fontsFound},
                 {inst_.iconsFound ? L"Значки Apple" : L"Значков Apple нет — значки Windows", inst_.iconsFound},
                 {inst_.settingsOk ? L"Ваши настройки" : L"Не удалось сохранить настройки", inst_.settingsOk},
                 {!inst_.autostartOk ? L"Не удалось настроить запуск вместе с Windows"
                  : ch_.autostart    ? L"Запуск вместе с Windows"
                                     : L"Без запуска вместе с Windows",
                  ch_.autostart && inst_.autostartOk}};
    const float gw = pt(T("installWidth", 400)), rh = pt(P().rowHeight);
    const RectF g{std::round(cx - gw / 2), pt(T("contentTop", 176)), gw, rh * 4};
    drawGroup(d2d, g, a, {g.y + rh, g.y + rh * 2, g.y + rh * 3});
    for (int i = 0; i < 4; ++i) {
        const float y = g.y + rh * i;
        const bool done = shownDone_ > i, now = shownDone_ == i && !all;
        const float t = anim("inst." + std::to_string(i), done ? 1 : 0, M("check", {0.40, 0.80}));
        const D2D1_POINT_2F ic{g.x + pt(P().rowInset) + pt(9), y + rh / 2};
        if (now) drawSpinner(d2d, ic, pt(P().spinnerSize), a);
        else if (!done)
            d2d->DrawEllipse(D2D1::Ellipse(ic, pt(8) - pt(0.5f), pt(8) - pt(0.5f)), brush(C(&PrefsColors::tertiaryLabel), a), std::max(1.0f, pt(1)));
        // Сделано — круг с галочкой: цвета акцента, а пропущенное (нет шрифтов, без автозапуска) — серый
        drawCheckCircle(d2d, ic, pt(8), t, rows[i].ok ? accentColor() : C(&PrefsColors::tertiaryLabel), a, pt(1.6f));
        text(d2d, rows[i].title, P().textSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{g.x + pt(P().rowInset) + pt(28), y, gw - pt(48), rh},
             done || now ? C(&PrefsColors::label) : C(&PrefsColors::secondaryLabel), a);
    }
    // Полоса хода [≈ NSProgressIndicator Tahoe]: дорожка серая, заполнение — цвета акцента
    const float p = anim("inst.progress", shownDone_ / 4.0, M("progress", {0.40, 1.0}));
    const float bh = pt(T("progressHeight", 6));
    const RectF bar{g.x, g.bottom() + pt(T("progressTop", 22)), gw, bh};
    fillRound(d2d, bar, bh / 2, C(&PrefsColors::sliderTrack), a);
    if (p > 0.001f) fillRound(d2d, RectF{bar.x, bar.y, std::max(bh, bar.w * std::clamp(p, 0.0f, 1.0f)), bh}, bh / 2, accentColor(), a);
}

void SetupWindow::drawDone(ID2D1DeviceContext* d2d, float cx, float a) {
    // Большой круг с галочкой цвета акцента: вырастает, галочка рисуется штрихом
    const float t = anim("done#check", page_ == Done ? 1 : 0, M("check", {0.40, 0.80}));
    const float r = pt(T("doneCircle", 34));
    const D2D1_POINT_2F c{cx, pt(T("doneTop", 150))};
    drawCheckCircle(d2d, c, r, t, accentColor(), a, pt(4.5f));
    const float w = pt(T("contentWidth", 560));
    float y = c.y + r + pt(P().headerTitleGap) + pt(6);
    Font tf = design().font(P().headerTitleSize, scale(), (DWRITE_FONT_WEIGHT)(int)P().headerTitleWeight, TextAlign::Center);
    tf.tracking = pt(P().headerTitleTracking);
    design().drawText(d2d, tf, L"Всё готово", D2D1::RectF(cx - w / 2, y, cx + w / 2, y + pt(P().headerTitleLine)), brush(C(&PrefsColors::label), a));
    y += pt(P().headerTitleLine) + pt(10);
    const wchar_t* where = ch_.dockEdge == "left"    ? L"Dock — у левого края экрана, строка меню — сверху."
                           : ch_.dockEdge == "right" ? L"Dock — у правого края экрана, строка меню — сверху."
                                                     : L"Dock — внизу экрана, строка меню — сверху.";
    for (const wchar_t* h : {where, L"Spotlight — Alt + Пробел.", L"Системные настройки — в меню Apple слева в строке меню."}) {
        text(d2d, h, P().headerDescSize, DWRITE_FONT_WEIGHT_REGULAR, RectF{cx - w / 2, y, w, pt(P().headerDescLine)}, C(&PrefsColors::secondaryLabel), a,
             TextAlign::Center);
        y += pt(P().headerDescLine) + pt(3);
    }
}

void SetupWindow::drawButtons(ID2D1DeviceContext* d2d, float a) {
    // «Назад» и «Продолжить» справа внизу; на установке кнопок нет — дальше ассистент идёт сам
    const float showBack = anim("nav.back#vis", hasBack(page_) ? 1 : 0, M("fade", {0.18, 1.0}));
    const float showNext = anim("nav.next#vis", hasNext(page_) ? 1 : 0, M("fade", {0.18, 1.0}));
    const size_t before = hits_.size();
    if (showBack > 0.003f) {
        drawButton(d2d, backBtn_, lang::tr(L"Назад"), false, "nav.back", a * showBack);
        if (!hasBack(page_)) hits_.resize(before);
    }
    const size_t before2 = hits_.size();
    if (showNext > 0.003f) {
        drawButton(d2d, nextBtn_, nextTitle(page_), true, "nav.next", a * showNext);
        if (!hasNext(page_)) hits_.resize(before2);
    }
}

} // namespace tahoe::setup
