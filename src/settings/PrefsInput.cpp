// Ввод окна «Системных настроек»: мышь, клавиатура, перетаскивание и размер окна, всплывающие меню
#include "settings/PrefsWindow.h"
#include "core/Log.h"

namespace tahoe::prefs {

namespace {

// Часть строки — кнопка выбора, которая открывает меню на нажатии: у строки «Кнопка выбора» и справа у отмеченного флажка
bool opensMenuOnPress(const Row& r, int part) {
    if (r.kind == Kind::Popup) return part == 0;
    return r.kind == Kind::Check && part == 103 && (!r.get || r.get());
}

} // namespace

LRESULT PrefsWindow::onMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER:
        if (wp == kScrollbarTimer) {
            KillTimer(hwnd_, kScrollbarTimer);
            invalidate(); // полосе прокрутки пора гаснуть
            return 0;
        }
        if (wp == kMinimizeTimer) {
            minimizeNow(); // оболочка не ответила — сворачиваемся без её картинки
            return 0;
        }
        if (wp == kSheetTimer) {
            invalidate(); // лист с отсчётом: кадр — в нём tick() сверит время
            return 0;
        }
        if (blink_.onTimer(wp)) {
            invalidate(); // мигание курсора ввода
            return 0;
        }
        break;
    case WM_APP_GENIE_READY:
        minimizeNow(); // картинка окна уже на его месте — окно исчезнет под ней
        return 0;
    case WM_CLOSE:
        if (appearing_ == Appear::Closing) return 0;
        if (animateShowClose && env_.cfg->motion().windowTransition.enabled &&
            closeStyle(env_.cfg->motion().windowTransition.closeStyle) != CloseStyle::None &&
            env_.cfg->motion().windowTransition.closeDuration > 0 && windowMotionAllowed(env_.cfg->motion().windowTransition.respectWindows) &&
            appearing_ != Appear::Waiting && IsWindowVisible(hwnd_) && !IsIconic(hwnd_)) startAppear(Appear::Closing);
        else closeNow();
        return 0;
    case WM_ACTIVATE: {
        const bool on = (LOWORD(wp) != WA_INACTIVE || forceActive_) && !forceInactive_;
        if (on != active_) {
            active_ = on;
            if (!on) {
                trafficHover_ = false;
                pressRow_ = -1;
            }
            updateBlink();
            shadowDirty_ = true;
            invalidate();
        }
        break;
    }
    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) {
            if (shadow_) ShowWindow(shadow_, SW_HIDE);
        } else if (wp == SIZE_RESTORED) {
            if (shadow_ && IsWindowVisible(hwnd_)) ShowWindow(shadow_, SW_SHOWNOACTIVATE);
            invalidate();
        }
        break;
    case WM_WINDOWPOSCHANGED: {
        // Окно сдвинула система (Win+стрелки, другой монитор, восстановление) — тень и фон за ним
        const auto* wpos = reinterpret_cast<const WINDOWPOS*>(lp);
        if (!(wpos->flags & SWP_NOMOVE) || !(wpos->flags & SWP_NOSIZE)) {
            RECT r{};
            GetWindowRect(hwnd_, &r);
            if (!settingRect_ && !EqualRect(&r, &rect_) && !IsIconic(hwnd_)) setRect(r);
        }
        break;
    }
    case WM_GETMINMAXINFO: {
        auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
        mm->ptMinTrackSize.y = (LONG)std::ceil(T().windowMinHeight * scale_);
        return 0;
    }
    case WM_DPICHANGED:
        if (lp && !settingRect_ && drag_ == Drag::None && !IsIconic(hwnd_)) dpiRect_ = *reinterpret_cast<const RECT*>(lp);
        if (env_.dpiChanged) env_.dpiChanged();
        invalidate();
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(hwnd_, &p);
            const int e = drag_ == Drag::Resize ? dragEdge_ : resizeEdgeAt((float)p.x, (float)p.y);
            const bool text = drag_ == Drag::Text || (drag_ == Drag::None && textAt((float)p.x, (float)p.y));
            SetCursor(LoadCursorW(nullptr, e != 0 && sheets_.empty() ? IDC_SIZENS : text ? IDC_IBEAM : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSELEAVE:
        trackingLeave_ = false;
        mouseX_ = mouseY_ = -1;
        if (updateScrollbarHover()) invalidate();
        if (GetCapture() != hwnd_) {
            hoverRow_ = hoverPart_ = hoverSide_ = -1;
            hoverNav_ = 0;
            hoverFooter_ = hoverSheetButton_ = -1;
            trafficHover_ = false;
            invalidate();
        }
        return 0;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONUP: {
        if (ignoreRealMouse_) return 0;
        if (msg == WM_MOUSEMOVE && !trackingLeave_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            trackingLeave_ = TrackMouseEvent(&tme) != FALSE;
        }
        if (msg == WM_MOUSEMOVE) {
            mouseX_ = (float)GET_X_LPARAM(lp);
            mouseY_ = (float)GET_Y_LPARAM(lp);
            if (updateScrollbarHover()) invalidate();
        }
        if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) SetCapture(hwnd_);
        onMouse(msg, (float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), wp);
        if (msg == WM_LBUTTONUP && GetCapture() == hwnd_) ReleaseCapture();
        return 0;
    }
    case WM_CAPTURECHANGED:
        // Захват ушёл посреди перетаскивания (нажали Win, Alt+Tab) — WM_LBUTTONUP не придёт. Своё отпускание сюда не
        // попадает: ReleaseCapture — уже после onMouse, когда drag_ сброшен
        if ((drag_ == Drag::Slider || drag_ == Drag::Slider2) && (HWND)lp != hwnd_) {
            // Ползунок: последнее значение записывается, как на отпускании (иначе «Размер Dock» уже показан живым
            // просмотром, а в user.json его нет — ручка прыгала назад)
            const Drag was = drag_;
            drag_ = Drag::None; // до записи: она может перестроить страницу, а повторный WM_CAPTURECHANGED — не записать дважды
            if (dragRow_ >= 0 && dragRow_ < (int)rows_.size()) {
                POINT p;
                GetCursorPos(&p);
                ScreenToClient(hwnd_, &p);
                const LaidRow lr = rows_[(size_t)dragRow_];
                const Row& r = pageData_.groups[lr.group].rows[lr.row];
                sliderDragTo(r, lr.rect, (float)p.x, was == Drag::Slider2, true);
            }
            sliderDrag_.release();
            dragRow_ = -1;
            sliderDragId_.clear();
            pressRow_ = pressPart_ = -1;
            refresh();
            return 0;
        }
        if (drag_ == Drag::Custom && (HWND)lp != hwnd_) {
            // Своя строка (расстановка мониторов): отмена, а не «отпускание» — монитор не переставляется оттого, что
            // нажали Win. Страница перестраивается — у строки новое, «невзведённое» состояние, монитор — на своём месте
            drag_ = Drag::None;
            dragRow_ = -1;
            refresh();
            return 0;
        }
        if (drag_ != Drag::None && (HWND)lp != hwnd_) {
            if (drag_ == Drag::Resize) reserveForResize(false);
            drag_ = Drag::None;
            pressRow_ = pressSide_ = pressTraffic_ = pressFooter_ = pressSheetButton_ = -1;
            pressNav_ = 0;
            invalidate();
        }
        return 0;
    case WM_MOUSEWHEEL: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_, &p);
        testWheel((float)p.x / scale_, (float)p.y / scale_, GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_CHAR:
        if (onKey(msg, wp)) return 0;
        break;
    case WM_SYSCOMMAND:
        // Alt или F10 сами по себе (lParam 0) — вход в строку меню Windows. Меню у окна нет: режим был бы невидимым и
        // съел бы следующий щелчок. Alt+пробел (меню окна) — как обычно
        if ((wp & 0xFFF0) == SC_KEYMENU && lp == 0) return 0;
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_APP_ICON_READY: {
        // Картинка (значок приложения, аватар) загружена в фоне
        std::unique_ptr<std::tuple<std::wstring, std::vector<uint8_t>, int, int>> img(
            reinterpret_cast<std::tuple<std::wstring, std::vector<uint8_t>, int, int>*>(lp));
        if (img) imageArrived(std::get<0>(*img), std::move(std::get<1>(*img)), std::get<2>(*img), std::get<3>(*img));
        return 0;
    }
    case WM_NCHITTEST: {
        // Клиентская область — всё окно (рамки нет); перетаскивание и размер — свои
        const LRESULT r = DefWindowProcW(hwnd_, msg, wp, lp);
        return r == HTNOWHERE ? HTCLIENT : r;
    }
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

void PrefsWindow::testWheel(float xPt, float yPt, int delta) {
    const float x = pt(xPt);
    const auto& t = T();
    const auto& mo = env_.cfg->motion();
    if (!sheets_.empty()) return;
    if (x < pt(t.sidebarInset * 2 + t.sidebarWidth)) {
        if (sideScroll_.scrollBy(wheelPixels(delta, pt(env_.cfg->theme().scrollLine), height_ * 0.8f), mo.scroll)) invalidate();
    } else {
        scroll_.setMax(contentH_ - height_);
        if (scroll_.scrollBy(wheelPixels(delta, pt(env_.cfg->theme().scrollLine), height_ * 0.9f), mo.scroll)) invalidate();
    }
    (void)yPt;
}

void PrefsWindow::minimize() {
    // [M] «Джинн» оболочки (ui/GenieEffect::prepare): картинка окна — на его месте, анимация Windows у окна выключена.
    // Раньше окно выключало себе анимацию само — оболочка о том не знала, и окно сворачивалось вовсе без «Джинна»
    // (Windows без анимации не спрашивает, куда сворачивать; заметил пользователь)
    if (minimizeWaiting_) return;
    if (onBeforeMinimize && onBeforeMinimize()) {
        minimizeWaiting_ = true;
        SetTimer(hwnd_, kMinimizeTimer, kMinimizeWaitMs, nullptr);
        return;
    }
    ShowWindow(hwnd_, SW_MINIMIZE);
}

void PrefsWindow::minimizeNow() {
    if (!minimizeWaiting_) return;
    minimizeWaiting_ = false;
    KillTimer(hwnd_, kMinimizeTimer);
    ShowWindow(hwnd_, SW_MINIMIZE);
}

void PrefsWindow::testClick(float xPt, float yPt) {
    testMouse(WM_MOUSEMOVE, xPt, yPt);
    testMouse(WM_LBUTTONDOWN, xPt, yPt);
    testMouse(WM_LBUTTONUP, xPt, yPt);
}

void PrefsWindow::testMouse(UINT msg, float xPt, float yPt) { onMouse(msg, pt(xPt), pt(yPt), msg == WM_LBUTTONDOWN ? MK_LBUTTON : 0); }

void PrefsWindow::testKey(UINT msg, WPARAM wp) { onKey(msg, wp); }

bool PrefsWindow::textAt(float x, float y) const {
    const auto& t = T();
    // Открыт лист — только его поля
    for (auto it = sheets_.rbegin(); it != sheets_.rend(); ++it) {
        if ((*it)->closing) continue;
        const SheetState& s = **it;
        for (const LaidRow& lr : s.rows)
            if (s.sheet.groups[lr.group].rows[lr.row].kind == Kind::Field && lr.control.contains(x - s.rect.x, y - s.rect.y)) return true;
        return false;
    }
    const RectF sr{pt(t.sidebarInset + t.searchInset), pt(t.sidebarInset + t.searchTop), pt(t.sidebarWidth - t.searchInset * 2), pt(t.searchHeight)};
    if (sr.contains(x, y)) return query_.empty() || x <= sr.right() - pt(24); // кроме кнопки «очистить»
    const float colW = pt(t.sidebarInset * 2 + t.sidebarWidth);
    if (x < colW || y < pt(t.toolbarHeight)) return false;
    for (const LaidRow& lr : rows_)
        if (pageData_.groups[lr.group].rows[lr.row].kind == Kind::Field && lr.control.contains(x, y + rowScroll(lr.group))) return true;
    return false;
}

RectF PrefsWindow::testSearchRect() const {
    const auto& t = T();
    return RectF{t.sidebarInset + t.searchInset, t.sidebarInset + t.searchTop, t.sidebarWidth - t.searchInset * 2, t.searchHeight};
}

void PrefsWindow::openPopup(const Row& r, RectF control) {
    if (!env_.menus || r.options.empty()) return;
    popupRowId_ = r.id;
    const auto& mt = env_.cfg->theme().menu;
    const std::string cur = r.choice ? r.choice() : "";
    std::vector<MenuItem> items;
    int checkedIndex = -1;
    float checkedY = pt(mt.paddingV);
    float y = pt(mt.paddingV);
    for (const Option& o : r.options) {
        if (o.separatorBefore && !items.empty()) {
            items.push_back(MenuItem::sep());
            y += pt(mt.separatorHeight);
        }
        MenuItem m;
        m.title = o.title;
        m.checked = o.key == cur;
        m.enabled = o.enabled;
        if (o.icon.type == Icon::Type::Symbol || o.icon.type == Icon::Type::Plain) m.icon = o.icon.symbol;
        if (o.color.a > 0) m.dotColor = o.color;
        const std::string key = o.key;
        auto choose = r.choose;
        m.action = [this, choose, key] {
            if (choose) choose(key);
            refresh();
        };
        if (m.checked && checkedIndex < 0) {
            checkedIndex = (int)items.size();
            checkedY = y;
        }
        items.push_back(std::move(m));
        y += pt(mt.itemHeight);
    }
    // [M] s4/s5: меню ложится на кнопку — отмеченный пункт на месте текста кнопки (как NSPopUpButton)
    RowPainter rp(*this);
    const float textRight = control.right() - pt(T().popupCircle) - pt(T().popupTextGap);
    const float valueW = design().measure(font(T().textSize), [&] {
        for (const Option& o : r.options)
            if (o.key == cur) return o.title;
        return std::wstring{};
    }());
    bool icons = false;
    for (const MenuItem& m : items) icons |= !m.icon.empty() || m.dotColor.a > 0;
    const float textInset = pt(icons ? mt.textInsetIcons : mt.textInset);
    const float scroll = scroll_.value();
    POINT at{rect_.left + (LONG)std::lround(textRight - valueW - textInset),
             rect_.top + (LONG)std::lround(control.cy() - scroll - checkedY - pt(mt.itemHeight) * 0.5f)};
    Backdrop* b = env_.backdropFor ? env_.backdropFor(monitor_.handle) : nullptr;
    env_.menus->openAt(std::move(items), at, monitor_, b);
}

// Меню кнопки внизу страницы («…», «Добавить») — у курсора
void PrefsWindow::openFooterMenu(const FooterButton& fb) {
    if (!env_.menus) return;
    std::vector<MenuItem> items;
    for (const Option& o : fb.menu) {
        if (o.separatorBefore) items.push_back(MenuItem::sep());
        MenuItem m;
        m.title = o.title;
        m.enabled = o.enabled;
        auto choose = fb.choose;
        const std::string key = o.key;
        m.action = [this, choose, key] {
            if (choose) choose(key);
            refresh();
        };
        items.push_back(std::move(m));
    }
    POINT at;
    GetCursorPos(&at);
    env_.menus->openAt(std::move(items), at, monitor_, env_.backdropFor ? env_.backdropFor(monitor_.handle) : nullptr);
}

// Меню открыто нажатием: отпускание решит, щелчок это (меню остаётся) или «нажал — повёл — отпустил» (MenuController)
void PrefsWindow::armMenuPress() {
    if (!env_.menus) return;
    POINT p;
    GetCursorPos(&p);
    env_.menus->armPressRelease(p);
}

void PrefsWindow::popupMenu(const std::vector<Option>& options, const std::string& current, std::function<void(const std::string&)> choose,
                            POINT screen) {
    if (!env_.menus) return;
    std::vector<MenuItem> items;
    for (const Option& o : options) {
        if (o.separatorBefore && !items.empty()) items.push_back(MenuItem::sep());
        MenuItem m;
        m.title = o.title;
        m.checked = o.key == current;
        m.enabled = o.enabled;
        if (o.color.a > 0) m.dotColor = o.color;
        const std::string key = o.key;
        m.action = [this, choose, key] {
            if (choose) choose(key);
            refresh();
        };
        items.push_back(std::move(m));
    }
    env_.menus->openAt(std::move(items), screen, monitor_, env_.backdropFor ? env_.backdropFor(monitor_.handle) : nullptr);
}

void PrefsWindow::sliderDragTo(const Row& r, RectF row, float x, bool second, bool final) {
    RowPainter rp(*this);
    const SliderTrack track = rp.knobTrack(r, row, second);
    double v = rp.sliderValue(r, row, track.knobX(sliderDrag_.drag(track, x)), second);
    const double mn = second ? r.min2 : r.min, mx = second ? r.max2 : r.max;
    if (!second && !std::isnan(r.detent)) {
        // Фиксатор [M] (середина «Баланса» у Mac): ручка рядом — встаёт ровно на значение
        const float dx = std::abs(track.knobX((float)((v - mn) / std::max(1e-9, mx - mn))) -
                                  track.knobX((float)((r.detent - mn) / std::max(1e-9, mx - mn))));
        if (dx <= pt(T().sliderDetent)) v = r.detent;
    }
    sliderDrag_.show((float)std::clamp((v - mn) / std::max(1e-9, mx - mn), 0.0, 1.0)); // с шагом — ручка на шаге
    // Действие держим копией: запись настройки перестраивает страницу посреди вызова
    auto set = second ? r.setNumber2 : r.setNumber;
    if (set) set(v, final);
}

void PrefsWindow::onMouse(UINT msg, float x, float y, WPARAM keys) {
    const auto& t = T();
    const float colW = pt(t.sidebarInset * 2 + t.sidebarWidth);
    RowPainter rp(*this);

    // Правый щелчок по строке таблицы со своим меню (устройства звука: выключить / включить) — меню у курсора
    if (msg == WM_RBUTTONUP && drag_ == Drag::None && x >= colW && y >= pt(t.toolbarHeight) && env_.menus) {
        for (size_t i = 0; i < rows_.size(); ++i) {
            const float cy = y + rowScroll(rows_[i].group);
            if (!rows_[i].rect.contains(x, cy) || underHero(rows_[i].group, y)) continue;
            const Row& r = pageData_.groups[rows_[i].group].rows[rows_[i].row];
            const int part = rp.hit(r, rows_[i].rect, x, cy);
            if (r.kind != Kind::List || !r.optionMenu || part < 1 || part > (int)r.options.size()) return;
            const std::string key = r.options[part - 1].key;
            auto choose = r.optionMenuChoose; // копия: выбор перестраивает страницу
            std::vector<MenuItem> items;
            for (const Option& o : r.optionMenu(key)) {
                if (o.separatorBefore && !items.empty()) items.push_back(MenuItem::sep());
                MenuItem m;
                m.title = o.title;
                m.enabled = o.enabled;
                const std::string cmd = o.key;
                m.action = [this, choose, key, cmd] {
                    if (choose) choose(key, cmd);
                    refresh();
                };
                items.push_back(std::move(m));
            }
            if (items.empty()) return;
            POINT at;
            GetCursorPos(&at);
            env_.menus->openAt(std::move(items), at, monitor_, env_.backdropFor ? env_.backdropFor(monitor_.handle) : nullptr);
            return;
        }
        return;
    }

    // Выделение протягиванием в поле ввода (поиск, поле страницы или листа)
    if (drag_ == Drag::Text && (msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP)) {
        if (msg == WM_LBUTTONUP) {
            drag_ = Drag::None;
            return;
        }
        if (textDragSearch_) {
            searchEdited(searchEdit_.mouseDrag(x));
        } else {
            float lx = x;
            for (auto it = sheets_.rbegin(); it != sheets_.rend() && textDragSheet_; ++it)
                if (!(*it)->closing) {
                    lx = x - (*it)->rect.x;
                    break;
                }
            fieldEdited(fieldEdit_.mouseDrag(lx));
        }
        return;
    }
    // Перетаскивание (окно, размер, ползунок, полосы прокрутки) — в первую очередь
    if (msg == WM_MOUSEMOVE && drag_ != Drag::None) {
        POINT now;
        GetCursorPos(&now);
        switch (drag_) {
        case Drag::Window: {
            RECT r = dragRect_;
            OffsetRect(&r, now.x - dragStart_.x, now.y - dragStart_.y);
            // Сдвигается только место, размер — нынешний: на мониторе с другим масштабом updateBackdrop пересчитал окно, а
            // размер из начала перетаскивания возвращал старые пиксели (боковая панель раздута, содержимое обрезано)
            r.right = r.left + (rect_.right - rect_.left);
            r.bottom = r.top + (rect_.bottom - rect_.top);
            pendingRect_ = r; // применится в кадре (render), раз в кадр
            pendingRectSet_ = true;
            invalidate();
            return;
        }
        case Drag::Resize: {
            RECT r = dragRect_;
            const int dy = now.y - dragStart_.y;
            const LONG minH = (LONG)std::ceil(t.windowMinHeight * scale_);
            if (dragEdge_ > 0) r.bottom = std::max(r.top + minH, std::min<LONG>(monitor_.work.bottom, dragRect_.bottom + dy));
            else r.top = std::min(r.bottom - minH, std::max<LONG>(monitor_.work.top, dragRect_.top + dy));
            pendingRect_ = r;
            pendingRectSet_ = true;
            invalidate();
            return;
        }
        case Drag::Custom: {
            if (dragRow_ < 0 || dragRow_ >= (int)rows_.size()) return;
            const LaidRow& lr = rows_[dragRow_];
            auto mouse = pageData_.groups[lr.group].rows[lr.row].mouse;
            if (mouse) mouse(WM_MOUSEMOVE, x - lr.rect.x, y + rowScroll(lr.group) - lr.rect.y);
            invalidate();
            return;
        }
        case Drag::Slider:
        case Drag::Slider2: {
            if (dragRow_ < 0 || dragRow_ >= (int)rows_.size()) return;
            const LaidRow& lr = rows_[dragRow_];
            const Row& r = pageData_.groups[lr.group].rows[lr.row];
            RectF rr = lr.rect;
            rr.y -= rowScroll(lr.group);
            sliderDragTo(r, rr, x, drag_ == Drag::Slider2, false);
            invalidate();
            return;
        }
        case Drag::ScrollContent:
        case Drag::ScrollSide: {
            const bool side = drag_ == Drag::ScrollSide;
            SmoothScroll& s = side ? sideScroll_ : scroll_;
            const float total = (side ? sideContentH_ : contentH_);
            const float view = side ? height_ - pt(t.sidebarInset) * 2 : height_;
            const float k = total / std::max(1.0f, view);
            s.jumpTo(dragGrab_ + ((float)now.y - (float)dragStart_.y) * k);
            invalidate();
            return;
        }
        default: break;
        }
    }

    // Листы перехватывают ввод — кроме жёлтой и зелёной кнопок светофора (свернуть и развернуть окно можно и с листом [M] s8)
    const bool trafficFree = trafficAt(x, y) > 0 || pressTraffic_ > 0 ||
                             (msg == WM_MOUSEMOVE && (trafficHover_ || trafficAt(x, y) >= 0));
    if (!sheets_.empty() && !trafficFree) {
        SheetState& s = *sheets_.back();
        const float lx = x - s.rect.x, ly = y - s.rect.y;
        int hb = -1;
        for (size_t i = 0; i < s.buttons.size(); ++i)
            if (s.buttons[i].contains(lx, ly)) hb = (int)i;
        if (msg == WM_MOUSEMOVE && hb != hoverSheetButton_) {
            hoverSheetButton_ = hb;
            invalidate();
        }
        if (msg == WM_LBUTTONDOWN) {
            pressSheetButton_ = hb;
            // Строки листа (переключатели, флажки, кнопки)
            for (size_t i = 0; i < s.rows.size() && hb < 0; ++i) {
                const LaidRow& lr = s.rows[i];
                if (!lr.rect.contains(lx, ly)) continue;
                const Row& r = s.sheet.groups[lr.group].rows[lr.row];
                const int part = rp.hit(r, lr.rect, lx, ly);
                if (part < 0 || !r.enabled) break;
                if (r.kind == Kind::Switch || r.kind == Kind::Check) {
                    if (r.set && r.get) r.set(!r.get());
                } else if (r.kind == Kind::Radio && part >= 1 && part <= (int)r.options.size()) {
                    if (r.choose) r.choose(r.options[part - 1].key);
                } else if ((r.kind == Kind::Button || r.kind == Kind::Nav) && r.action) {
                    r.action();
                } else if (r.kind == Kind::Popup) {
                    RectF c = lr.control;
                    c.x += s.rect.x;
                    c.y += s.rect.y + scroll_.value();
                    openPopup(r, c);
                    armMenuPress();
                } else if (r.kind == Kind::Custom && r.mouse) {
                    auto mouse = r.mouse; // может перестроить лист
                    mouse(WM_LBUTTONDOWN, lx - lr.rect.x, ly - lr.rect.y);
                } else if (r.kind == Kind::Field) {
                    focusField(r, font(T().textSize), rp.fieldTextBox(lr.control), lx, true);
                    invalidate();
                    return;
                }
                layoutSheet(s);
                invalidate();
                break;
            }
            invalidate();
        } else if (msg == WM_LBUTTONUP) {
            const int was = pressSheetButton_;
            pressSheetButton_ = -1;
            invalidate();
            if (was >= 0 && was == hb && was < (int)s.sheet.buttons.size()) {
                auto act = s.sheet.buttons[was].action;
                closeSheet();
                if (act) act();
            }
        }
        return;
    }

    if (msg == WM_MOUSEMOVE) {
        // Наведение: светофор, «‹ ›», разделы, строки, кнопки внизу
        const bool th = trafficAt(x, y) >= 0 || (x > pt(t.sidebarInset + t.trafficX - 10) && x < pt(t.sidebarInset + t.trafficX) + 2 * pt(t.trafficPitch) + pt(10) &&
                                                  y > pt(t.sidebarInset + t.trafficY - 10) && y < pt(t.sidebarInset + t.trafficY + 10));
        bool changed = th != trafficHover_;
        trafficHover_ = th || pressTraffic_ >= 0;
        const RectF nav = navRect();
        const int hn = nav.contains(x, y) ? (x < nav.cx() ? -1 : 1) : 0;
        changed |= hn != hoverNav_;
        hoverNav_ = hn;
        int hr = -1, hp = -1;
        if (x >= colW && y >= pt(t.toolbarHeight)) {
            for (size_t i = 0; i < rows_.size(); ++i) {
                const float cy = y + rowScroll(rows_[i].group);
                if (rows_[i].rect.contains(x, cy) && !underHero(rows_[i].group, y)) {
                    hr = (int)i;
                    const Row& r = pageData_.groups[rows_[i].group].rows[rows_[i].row];
                    hp = rp.hit(r, rows_[i].rect, x, cy);
                }
            }
        }
        changed |= hr != hoverRow_ || hp != hoverPart_;
        hoverRow_ = hr;
        hoverPart_ = hp;
        int hf = -1;
        // Кнопки внизу
        if (x >= colW && (!pageData_.buttons.empty() || pageData_.help) && !(heroLine_ >= 0 && y < heroLine_ + 1)) {
            const float fy = (groups_.empty() ? pt(t.contentTop) : groups_.back().rect.bottom()) + pt(t.footerTop) - scroll_.value();
            if (y >= fy && y < fy + pt(t.buttonHeight)) {
                float fx = width_ - pt(t.contentRight);
                if (pageData_.help) {
                    if (x >= fx - pt(t.helpSize) && x < fx) hf = 1000;
                    fx -= pt(t.helpSize) + pt(t.helpGap);
                }
                for (int i = (int)pageData_.buttons.size() - 1; i >= 0 && hf < 0; --i) {
                    const float bw = rp.footerButtonWidth(pageData_.buttons[i]);
                    if (x >= fx - bw && x < fx) hf = i;
                    fx -= bw + pt(t.footerGap);
                }
            }
        }
        changed |= hf != hoverFooter_;
        hoverFooter_ = hf;
        // Курсор на кнопке, которая откроет меню (на нажатии), — снимок окна для стекла меню начинается заранее
        if (changed && env_.menuSoon) {
            bool menuAhead = hf >= 0 && hf < (int)pageData_.buttons.size() && !pageData_.buttons[hf].menu.empty();
            if (hr >= 0) menuAhead |= opensMenuOnPress(pageData_.groups[rows_[hr].group].rows[rows_[hr].row], hp);
            if (menuAhead) env_.menuSoon();
        }
        if (changed) invalidate();
        return;
    }

    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
        // Светофор
        if (int tr = trafficAt(x, y); tr >= 0) {
            pressTraffic_ = tr;
            trafficHover_ = true;
            invalidate();
            return;
        }
        // Размер окна за верхний и нижний край
        if (int e = resizeEdgeAt(x, y); e != 0) {
            drag_ = Drag::Resize;
            dragEdge_ = e;
            GetCursorPos(&dragStart_);
            dragRect_ = rect_;
            reserveForResize(true);
            return;
        }
        // «‹ ›»
        const RectF nav = navRect();
        if (nav.contains(x, y)) {
            pressNav_ = x < nav.cx() ? -1 : 1;
            invalidate();
            return;
        }
        // Поиск
        const RectF sr{pt(t.sidebarInset + t.searchInset), pt(t.sidebarInset + t.searchTop), pt(t.sidebarWidth - t.searchInset * 2), pt(t.searchHeight)};
        if (sr.contains(x, y)) {
            searchFocused_ = true;
            focusRow_.clear();
            if (!query_.empty() && x > sr.right() - pt(24)) {
                setQuery(L"");
            } else {
                // Щелчок ставит курсор, двойной — выделяет слово, тройной — всё, протягивание — выделение
                drag_ = Drag::Text;
                textDragSearch_ = true;
                searchEdited(searchEdit_.mouseDown(x, GetKeyState(VK_SHIFT) < 0));
            }
            updateBlink();
            invalidate();
            return;
        }
        if (searchFocused_) {
            searchFocused_ = false;
            invalidate();
        }
        // Полосы прокрутки: ползунок тянется, нажатие в дорожку — по настройке «При нажатии полосы прокрутки выполнять»
        if (pressScrollTrack(false, x, y) || pressScrollTrack(true, x, y)) {
            invalidate();
            return;
        }
        const float sbRight = pt(t.sidebarInset + t.sidebarWidth);
        // Фокус [M] несжатые снимки: выделение в боковой панели синее, пока фокус в её списке; нажатие в содержимом окна
        // уводит фокус туда — выделение серое
        const bool inContent = x >= sbRight && y > pt(t.toolbarHeight);
        if (inContent && sideFocus_) {
            sideFocus_ = false;
            invalidate();
        }
        // Разделы боковой панели
        if (int si = sideItemAt(x, y); si >= 0) {
            pressSide_ = si;
            sideFocus_ = true;
            // [M] s2: выделение переходит сразу при нажатии, содержимое — следом
            const std::string id = side_[si].id;
            if (!id.empty()) navigate(id);
            pressSide_ = -1;
            invalidate();
            return;
        }
        // Ссылка справа в строке заголовка раздела («Показать все (34)» [M] s4, s7)
        if (x >= colW && y >= pt(t.toolbarHeight)) {
            if (const int g = titleLinkAt(x, y); g >= 0) {
                pressTitleLink_ = g;
                invalidate();
                return;
            }
        }
        // Строки
        if (x >= colW && y >= pt(t.toolbarHeight)) {
            for (size_t i = 0; i < rows_.size(); ++i) {
                const float cy = y + rowScroll(rows_[i].group);
                if (!rows_[i].rect.contains(x, cy) || underHero(rows_[i].group, y)) continue;
                const Row& r = pageData_.groups[rows_[i].group].rows[rows_[i].row];
                const int part = rp.hit(r, rows_[i].rect, x, cy);
                if (!r.enabled && part != 100) return;
                pressRow_ = (int)i;
                pressPart_ = part;
                if ((r.kind == Kind::Slider || r.kind == Kind::SliderPair) && (part == 0 || part == 2)) {
                    drag_ = part == 2 ? Drag::Slider2 : Drag::Slider;
                    dragRow_ = (int)i;
                    sliderDragId_ = r.id;
                    // [M] Взяли за ручку — она не прыгает к курсору; нажали на полосу — ручка встаёт под курсор (ui/Slider.h)
                    const RectF rr = rows_[i].rect;
                    const double cur = part == 2 ? (r.number2 ? r.number2() : r.min2) : (r.number ? r.number() : r.min);
                    const double mn = part == 2 ? r.min2 : r.min, mx = part == 2 ? r.max2 : r.max;
                    sliderDrag_.press(rp.knobTrack(r, rr, part == 2), x, (float)std::clamp((cur - mn) / std::max(1e-9, mx - mn), 0.0, 1.0),
                                      pt(env_.cfg->theme().slider.grabSlop));
                    sliderDragTo(r, rr, x, part == 2, false);
                } else if (r.kind == Kind::Custom && r.mouse && r.mouse(WM_LBUTTONDOWN, x - rows_[i].rect.x, cy - rows_[i].rect.y)) {
                    // Своя строка взяла нажатие (перетаскивание мониторов в «Дисплеях»): движение и отпускание — ей
                    drag_ = Drag::Custom;
                    dragRow_ = (int)i;
                    pressRow_ = -1;
                } else if (r.kind == Kind::Field) {
                    // Щелчок в поле: фокус и курсор по месту щелчка (x поля — в координатах окна, как и строки)
                    pressRow_ = -1;
                    focusField(r, font(T().textSize), rp.fieldTextBox(rows_[i].control), x, false);
                } else if (opensMenuOnPress(r, part)) {
                    // [M] Кнопка выбора открывает меню сразу, на нажатии (NSPopUpButton): щелчок оставляет его открытым,
                    // «нажал — повёл — отпустил» выбирает пункт
                    pressRow_ = -1;
                    RectF c = rows_[i].control;
                    if (rows_[i].group < pinnedCount()) c.y += scroll_.value(); // строка шапки не прокручивается
                    openPopup(r, c);
                    armMenuPress();
                }
                invalidate();
                return;
            }
        }
        // Кнопки внизу; кнопка с меню (как «…» Mac) открывает его на нажатии
        if (hoverFooter_ >= 0) {
            if (hoverFooter_ < (int)pageData_.buttons.size() && !pageData_.buttons[hoverFooter_].menu.empty()) {
                openFooterMenu(pageData_.buttons[hoverFooter_]);
                armMenuPress();
                return;
            }
            pressFooter_ = hoverFooter_;
            invalidate();
            return;
        }
        // Пустое место — тянем окно; двойной щелчок по панели инструментов — «Заполнить экран» по высоте
        if (inDragArea(x, y) || x >= colW || y > pt(t.listTop)) {
            if (msg == WM_LBUTTONDBLCLK && y < pt(t.toolbarHeight)) {
                RECT r = rect_;
                if (!zoomed_) {
                    unzoomed_ = rect_;
                    r.top = monitor_.work.top + (LONG)pt(12);
                    r.bottom = monitor_.work.bottom - (LONG)pt(12);
                } else {
                    r = unzoomed_;
                }
                zoomed_ = !zoomed_;
                setRect(r);
                return;
            }
            drag_ = Drag::Window;
            GetCursorPos(&dragStart_);
            dragRect_ = rect_;
        }
        return;
    }

    if (msg == WM_LBUTTONUP) {
        // Ссылка в заголовке раздела: срабатывает, если отпустили на ней же
        if (pressTitleLink_ >= 0) {
            const int g = pressTitleLink_;
            pressTitleLink_ = -1;
            invalidate();
            if (titleLinkAt(x, y) == g) {
                auto act = pageData_.groups[g].titleLinkAction; // действие перестраивает страницу — держим копию
                if (act) act();
            }
            return;
        }
        const Drag was = drag_;
        drag_ = Drag::None;
        if (was == Drag::Custom) {
            if (dragRow_ >= 0 && dragRow_ < (int)rows_.size()) {
                const LaidRow& lr = rows_[dragRow_];
                auto mouse = pageData_.groups[lr.group].rows[lr.row].mouse; // может перестроить страницу
                if (mouse) mouse(WM_LBUTTONUP, x - lr.rect.x, y + rowScroll(lr.group) - lr.rect.y);
            }
            dragRow_ = -1;
            refresh();
            return;
        }
        if (was == Drag::Resize) reserveForResize(false);
        if (was == Drag::Slider || was == Drag::Slider2) {
            if (dragRow_ >= 0 && dragRow_ < (int)rows_.size()) {
                const LaidRow& lr = rows_[dragRow_];
                const Row& r = pageData_.groups[lr.group].rows[lr.row];
                drag_ = was; // ручка ещё под курсором, пока значение записывается
                sliderDragTo(r, lr.rect, x, was == Drag::Slider2, true);
                drag_ = Drag::None;
            }
            sliderDrag_.release();
            dragRow_ = -1;
            sliderDragId_.clear();
            pressRow_ = -1;
            refresh();
            return;
        }
        if (was != Drag::None) {
            invalidate();
            return;
        }
        if (pressTraffic_ >= 0) {
            const int tr = pressTraffic_;
            pressTraffic_ = -1;
            invalidate();
            if (trafficAt(x, y) != tr) return;
            if (tr == 0) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            else if (tr == 1) minimize();
            else {
                // Зелёная — окно по высоте во весь экран и обратно (как «Заполнить экран» у Mac, ширина постоянная)
                RECT r = rect_;
                if (!zoomed_) {
                    unzoomed_ = rect_;
                    r.top = monitor_.work.top + (LONG)pt(12);
                    r.bottom = monitor_.work.bottom - (LONG)pt(12);
                } else {
                    r = unzoomed_;
                }
                zoomed_ = !zoomed_;
                setRect(r);
            }
            return;
        }
        if (pressNav_ != 0) {
            const int was2 = pressNav_;
            pressNav_ = 0;
            invalidate();
            const RectF nav = navRect();
            if (!nav.contains(x, y)) return;
            if (was2 < 0 && x < nav.cx()) goBack();
            else if (was2 > 0 && x >= nav.cx()) goForward();
            return;
        }
        if (pressFooter_ >= 0) {
            const int was2 = pressFooter_;
            pressFooter_ = -1;
            invalidate();
            if (was2 != hoverFooter_) return;
            if (was2 == 1000) {
                if (!pageData_.helpUri.empty()) ShellExecuteW(nullptr, L"open", pageData_.helpUri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                return;
            }
            if (was2 < (int)pageData_.buttons.size()) {
                const FooterButton& fb = pageData_.buttons[was2];
                if (fb.menu.empty() && fb.action) fb.action(); // кнопка с меню открыла его ещё на нажатии
            }
            return;
        }
        if (pressRow_ < 0) return;
        const int was2 = pressRow_, part = pressPart_;
        pressRow_ = pressPart_ = -1;
        invalidate();
        if (was2 >= (int)rows_.size()) return;
        const LaidRow lr = rows_[was2];
        const float cy = y + rowScroll(lr.group);
        if (!lr.rect.contains(x, cy)) return;
        const Row& r = pageData_.groups[lr.group].rows[lr.row];
        const int nowPart = rp.hit(r, lr.rect, x, cy);
        if (nowPart != part) return;
        if (part == 100) {
            if (r.linkAction) r.linkAction();
            return;
        }
        if (part == 101) {
            if (r.infoAction) r.infoAction();
            return;
        }
        if (part == 102) {
            if (r.enabled && r.checkSet && r.checkGet) r.checkSet(!r.checkGet());
            return;
        }
        if (!r.enabled) return;
        switch (r.kind) {
        case Kind::Switch:
        case Kind::HeaderRow:
            if (part == 0 && r.set && r.get) r.set(!r.get());
            if (part == 1 && r.action && (!r.get || r.get())) r.action(); // кнопка слева от переключателя — при включённом
            break;
        case Kind::Check:
            if (part == 1) {
                if (r.action) r.action();
                return;
            }
            if (part == 103) return; // кнопка выбора справа (у отмеченного) открыла меню ещё на нажатии
            if (r.set && r.get) r.set(!r.get());
            break;
        case Kind::Checks:
            if (part >= 1 && part <= (int)r.checksSet.size() && r.checksSet[part - 1] && r.checksGet[part - 1])
                r.checksSet[part - 1](!r.checksGet[part - 1]());
            break;
        case Kind::Popup: return; // меню открылось ещё на нажатии
        case Kind::List:
            // «+ −» таблицы: добавить, убрать выбранную строку
            if (part == 1001 && r.add) {
                r.add();
                break;
            }
            if (part == 1002 && r.remove && r.choice && !r.choice().empty()) {
                r.remove();
                break;
            }
            [[fallthrough]];
        case Kind::Segmented:
        case Kind::Radio:
        case Kind::Tiles:
        case Kind::Swatches:
        case Kind::Buttons:
            if (part >= 1 && part <= (int)r.options.size() && r.options[part - 1].enabled && r.choose) r.choose(r.options[part - 1].key);
            break;
        case Kind::Stepper:
            if ((part == 1 || part == 2) && r.number && r.setNumber) {
                const double st = r.step > 0 ? r.step : 1;
                r.setNumber(std::clamp(r.number() + (part == 1 ? st : -st), r.min, r.max), true);
            }
            break;
        case Kind::Button:
        case Kind::Status:
            if (part == 0 && r.action) r.action();
            break;
        case Kind::Nav:
            if (!r.target.empty()) {
                navigate(r.target);
                return;
            }
            if (r.action) r.action();
            break;
        case Kind::Custom:
            if (r.mouse) r.mouse(WM_LBUTTONUP, x - lr.rect.x, cy - lr.rect.y);
            break;
        default:
            if (r.action) r.action();
            break;
        }
        refresh();
        return;
    }
    (void)keys;
}

bool PrefsWindow::onKey(UINT msg, WPARAM wp) {
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    // Поле ввода в фокусе (страница или лист): буквы, курсор, выделение и буфер обмена — в него (ui/TextEdit.h). Enter и
    // Esc — дальше: у листа это основная кнопка и отмена
    if (focusedField()) {
        if (msg == WM_KEYDOWN && wp == VK_TAB) {
            // Tab — к следующему полю, Shift+Tab — к предыдущему (как у Mac); текст поля выделяется целиком
            const std::vector<Group>* groups = &pageData_.groups;
            for (auto it = sheets_.rbegin(); it != sheets_.rend(); ++it)
                if (!(*it)->closing) {
                    groups = &(*it)->sheet.groups;
                    break;
                }
            std::vector<const Row*> fields;
            for (const Group& g : *groups)
                for (const Row& r : g.rows)
                    if (r.kind == Kind::Field && r.enabled) fields.push_back(&r);
            size_t at = 0;
            for (size_t i = 0; i < fields.size(); ++i)
                if (fields[i]->id == focusRow_) at = i;
            if (fields.size() > 1) {
                const Row& next = *fields[(at + (GetKeyState(VK_SHIFT) < 0 ? fields.size() - 1 : 1)) % fields.size()];
                focusRow_ = next.id;
                fieldEdit_.reset(next.text ? next.text() : L"");
                fieldEdit_.setSecure(next.secure);
            }
            fieldEdit_.selectAll();
            fieldEdited(TextEdit::Result::Moved);
            return true;
        }
        if (msg == WM_KEYDOWN && wp != VK_RETURN && wp != VK_ESCAPE) {
            const TextEdit::Result res = fieldEdit_.keyDown(wp);
            if (res != TextEdit::Result::Ignored) {
                fieldEdited(res);
                return true;
            }
        } else if (msg == WM_CHAR) {
            const wchar_t c = (wchar_t)wp;
            if (c != 13 && c != 27 && c != 9) fieldEdited(fieldEdit_.character(c));
            return true;
        }
        if (msg == WM_KEYDOWN && wp == VK_ESCAPE && sheets_.empty()) {
            focusRow_.clear(); // Esc на странице — поле отпускает фокус
            updateBlink();
            invalidate();
            return true;
        }
    }
    // Лист: буквы мимо его полей не уходят в поиск за ним
    if (!sheets_.empty() && msg == WM_CHAR) return true;
    // Лист: Enter — основная кнопка, Esc — отмена
    if (!sheets_.empty() && msg == WM_KEYDOWN) {
        SheetState& s = *sheets_.back();
        for (size_t i = 0; i < s.sheet.buttons.size(); ++i) {
            const auto& b = s.sheet.buttons[i];
            if ((wp == VK_RETURN && b.primary) || (wp == VK_ESCAPE && b.cancel)) {
                auto act = b.action;
                closeSheet();
                if (act) act();
                return true;
            }
        }
        if (wp == VK_ESCAPE) {
            closeSheet();
            return true;
        }
        return true;
    }
    if (msg == WM_SYSKEYDOWN) {
        if (wp == VK_LEFT) goBack();
        else if (wp == VK_RIGHT) goForward();
        else return false;
        return true;
    }
    if (msg == WM_KEYDOWN) {
        // ⌘F — поиск, ⌘W — закрыть, ⌘[ и ⌘] — назад и вперёд (как на Mac; ⌘ = Ctrl)
        if (ctrl && (wp == 'F' || wp == 'L')) {
            searchFocused_ = true;
            focusRow_.clear();
            searchEdit_.selectAll(); // ⌘F у Mac выделяет набранное — новый поиск заменяет его
            updateBlink();
            invalidate();
            return true;
        }
        if (ctrl && (wp == 'W' || wp == 'Q')) { // ⌘W и ⌘Q: «Системные настройки» закрываются вместе с окном, как у Mac
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            return true;
        }
        if (ctrl && wp == VK_OEM_4) {
            goBack();
            return true;
        }
        if (ctrl && wp == VK_OEM_6) {
            goForward();
            return true;
        }
        if (ctrl && wp == 'M') {
            minimize();
            return true;
        }
        if (!searchFocused_) {
            // Стрелки — по разделам боковой панели (как у Mac, когда фокус в списке)
            if (wp == VK_UP || wp == VK_DOWN) {
                const std::string cur = sideOf ? sideOf(pageId_) : pageId_;
                int at = -1;
                for (size_t i = 0; i < side_.size(); ++i)
                    if (side_[i].id == cur && side_[i].style != SideItem::Style::Suggestion) at = (int)i;
                int next = at;
                do {
                    next += wp == VK_UP ? -1 : 1;
                } while (next >= 0 && next < (int)side_.size() && side_[next].style == SideItem::Style::Suggestion);
                if (next >= 0 && next < (int)side_.size()) navigate(side_[next].id);
                return true;
            }
            if (wp == VK_PRIOR || wp == VK_NEXT || wp == VK_HOME || wp == VK_END) {
                const float page = height_ * 0.85f;
                if (wp == VK_HOME) scroll_.jumpTo(0);
                else if (wp == VK_END) scroll_.jumpTo(scroll_.max());
                else scroll_.scrollBy(wp == VK_PRIOR ? -page : page, env_.cfg->motion().scroll);
                invalidate();
                return true;
            }
            if (wp == VK_ESCAPE && !query_.empty()) {
                setQuery(L"");
                return true;
            }
            return false;
        }
        if (wp == VK_ESCAPE) {
            if (!query_.empty()) setQuery(L"");
            else searchFocused_ = false;
            invalidate();
            return true;
        }
        if (wp == VK_RETURN || wp == VK_DOWN) {
            // Enter в поиске — первый найденный раздел, фокус уходит в список
            if (!hits_.empty()) navigate(hits_.front().page, true, hits_.front().row);
            searchFocused_ = false;
            invalidate();
            return true;
        }
        // Поле поиска: ← →, Home/End, Delete, Ctrl+A/C/X/V/Z (Backspace и буквы — в WM_CHAR)
        const TextEdit::Result res = searchEdit_.keyDown(wp);
        searchEdited(res);
        return res != TextEdit::Result::Ignored;
    }
    if (msg == WM_CHAR) {
        const wchar_t c = (wchar_t)wp;
        if (!searchFocused_) {
            // Печать без фокуса — в поиск, в конец набранного (как у Mac: ⌘F не обязателен)
            if (c >= 0x20 && c != 0x7F && !ctrl) {
                searchFocused_ = true;
                searchEdit_.moveToEnd();
                searchEdited(searchEdit_.character(c));
                updateBlink();
                return true;
            }
            return false;
        }
        if (c == 13 || c == 27 || c == 9) return true; // Enter, Esc, Tab — не текст (их ведёт WM_KEYDOWN)
        searchEdited(searchEdit_.character(c));
        return true;
    }
    return false;
}

} // namespace tahoe::prefs
