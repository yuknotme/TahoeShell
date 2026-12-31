// Ввод окна-приложения (ui/AppWindow): сообщения окна, мышь и клавиатура каркаса — перетаскивание и размер окна,
// светофор, «‹ ›», поиск, полосы прокрутки, листы; что внутри — крючки наследника
#include "ui/AppWindow.h"
#include "core/Log.h"

namespace tahoe {

namespace {

// Курсор края окна: сочетание AppWindow::kEdge* → стрелка Windows
LPCWSTR edgeCursor(int e) {
    const bool l = e & 1, t = e & 2, r = e & 4, b = e & 8;
    if ((l && t) || (r && b)) return IDC_SIZENWSE;
    if ((r && t) || (l && b)) return IDC_SIZENESW;
    if (l || r) return IDC_SIZEWE;
    return IDC_SIZENS;
}

} // namespace

LRESULT AppWindow::onMessage(UINT msg, WPARAM wp, LPARAM lp) {
    LRESULT contentResult = 0;
    if (contentMessage(msg, wp, lp, contentResult)) return contentResult; // своё сообщение наследника
    if (spec_.snapFrame) {
        bool handled = false;
        const LRESULT r = snapMessage(msg, wp, lp, handled);
        if (handled) return r;
    }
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
        if (animateShowClose && env_.cfg->motion().windowTransition.enabled && IsWindowVisible(hwnd_) && !IsIconic(hwnd_)) startAppear(Appear::Closing);
        else closeNow();
        return 0;
    case WM_ACTIVATE: {
        const bool on = (LOWORD(wp) != WA_INACTIVE || forceActive_) && !forceInactive_;
        if (on != active_) {
            active_ = on;
            if (!on) {
                trafficHover_ = false;
                onDeactivated();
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
            // Тень — обратно после свёрнутого окна (на каждом шаге перетаскивания края она и так видна)
            if (shadow_ && IsWindowVisible(hwnd_) && !IsWindowVisible(shadow_)) ShowWindow(shadow_, SW_SHOWNOACTIVATE);
            invalidate();
        }
        break;
    case WM_WINDOWPOSCHANGED: {
        // Окно сдвинула система (Win+стрелки, другой монитор, восстановление) — тень и фон за ним
        const auto* wpos = reinterpret_cast<const WINDOWPOS*>(lp);
        if (!(wpos->flags & SWP_NOMOVE) || !(wpos->flags & SWP_NOSIZE)) {
            RECT r{};
            GetWindowRect(hwnd_, &r);
            if (!EqualRect(&r, &rect_) && !IsIconic(hwnd_)) setRect(r);
        }
        break;
    }
    case WM_GETMINMAXINFO: {
        auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
        mm->ptMinTrackSize.y = (LONG)std::ceil(T().windowMinHeight * scale_);
        if (spec_.resizeWidth) mm->ptMinTrackSize.x = (LONG)std::ceil(T().windowMinWidth * scale_);
        if (spec_.snapFrame) {
            // Развёрнутое Windows окно (Win+↑, двойное нажатие у рамки) — ровно рабочая область своего монитора: рамки
            // нет, запаса за край экрана (как у окон с рамкой) не нужно
            MONITORINFO mi{sizeof(mi)};
            if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) {
                mm->ptMaxPosition = POINT{mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top};
                mm->ptMaxSize = POINT{mi.rcWork.right - mi.rcWork.left, mi.rcWork.bottom - mi.rcWork.top};
            }
        }
        return 0;
    }
    case WM_DPICHANGED:
        if(!changingMonitor_ && width_>0 && height_>0) displaysChanged();
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(hwnd_, &p);
            const int e = drag_ == Drag::Resize ? dragEdge_ : resizeEdgeAt((float)p.x, (float)p.y);
            const bool text = drag_ == Drag::Text || (drag_ == Drag::None && textAt((float)p.x, (float)p.y));
            SetCursor(LoadCursorW(nullptr, e != 0 && sheets_.empty() ? edgeCursor(e) : text ? IDC_IBEAM : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSELEAVE:
        trackingLeave_ = false;
        mouseX_ = mouseY_ = -1;
        if (updateScrollbarHover()) invalidate();
        if (GetCapture() != hwnd_) {
            hoverNav_ = 0;
            hoverSheetButton_ = -1;
            trafficHover_ = false;
            hoverTool_ = ToolRef{};
            clearContentHover();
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
        if (drag_ == Drag::Content && (HWND)lp != hwnd_) {
            contentCaptureLost(); // своё перетаскивание наследника: ползунок — записать, своя строка — отменить
            return 0;
        }
        if (drag_ != Drag::None && (HWND)lp != hwnd_) {
            if (drag_ == Drag::Resize) reserveForResize(false);
            bool move=drag_==Drag::Resize || drag_==Drag::Window;
            drag_ = Drag::None;
            if(move) finishMove();
            pressTraffic_ = pressSheetButton_ = -1;
            cancelContentPress();
            pressNav_ = 0;
            invalidate();
        }
        if (pressTool_.valid() && (HWND)lp != hwnd_) {
            pressTool_ = ToolRef{};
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

LRESULT AppWindow::snapMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) {
    // П10: окно с WS_THICKFRAME | WS_MAXIMIZEBOX — Windows считает его обычным окном с рамкой (привязка Win+стрелками,
    // развёртывание, «Макеты привязки»), а рамки нет: всё окно — содержимое
    handled = true;
    switch (msg) {
    case WM_NCCALCSIZE:
        return 0; // рамки нет — клиентская область = всё окно (и у развёрнутого: его место задаёт WM_GETMINMAXINFO)
    case WM_NCACTIVATE:
        return TRUE; // свою неактивную рамку Windows не рисует (её нет), активность ловит WM_ACTIVATE
    case WM_NCHITTEST: {
        // Над зелёной кнопкой — «Развернуть» для Windows: тогда Windows 11 показывает над ней «Макеты привязки». Всё
        // остальное — содержимое (края и перетаскивание — свои)
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_, &p);
        if (!ignoreRealMouse_ && drag_ == Drag::None && sheets_.empty() && trafficAt((float)p.x, (float)p.y) == 2) return HTMAXBUTTON;
        return HTCLIENT;
    }
    case WM_NCMOUSEMOVE:
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
    case WM_NCLBUTTONUP: {
        // Над HTMAXBUTTON мышь приходит «рамочными» сообщениями: ведём их как обычные (наведение светофора, нажатие
        // зелёной). DefWindowProc сюда не пускаем — иначе Windows развернула бы окно сама
        if (wp != HTMAXBUTTON) {
            handled = false;
            return 0;
        }
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_, &p);
        if (msg == WM_NCMOUSEMOVE && !trackingNcLeave_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE | TME_NONCLIENT, hwnd_, 0};
            trackingNcLeave_ = TrackMouseEvent(&tme) != FALSE;
        }
        const UINT cm = msg == WM_NCMOUSEMOVE ? WM_MOUSEMOVE : msg == WM_NCLBUTTONDOWN ? WM_LBUTTONDOWN : msg == WM_NCLBUTTONDBLCLK ? WM_LBUTTONDBLCLK
                                                                                                                               : WM_LBUTTONUP;
        if (cm == WM_MOUSEMOVE) {
            mouseX_ = (float)p.x;
            mouseY_ = (float)p.y;
        }
        // Нажатие — с захватом мыши: отпускание придёт обычным WM_LBUTTONUP (где бы ни был курсор)
        if (cm == WM_LBUTTONDOWN || cm == WM_LBUTTONDBLCLK) SetCapture(hwnd_);
        onMouse(cm, (float)p.x, (float)p.y, 0);
        if (cm == WM_LBUTTONUP && GetCapture() == hwnd_) ReleaseCapture();
        // Движение над кнопкой — ещё и DefWindowProc: «Макеты привязки» Windows 11 показывает по его слежению за наведением
        // над HTMAXBUTTON (так велит справка Microsoft «Support snap layouts»). Рисовать ему нечего — рамки нет
        if (msg == WM_NCMOUSEMOVE) return DefWindowProcW(hwnd_, msg, wp, lp);
        return 0;
    }
    case WM_NCMOUSELEAVE:
        trackingNcLeave_ = false;
        if (GetCapture() != hwnd_ && trafficHover_) {
            // Курсор ушёл с зелёной кнопки: на окно (придёт WM_MOUSEMOVE) или прочь
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(hwnd_, &p);
            if (trafficAt((float)p.x, (float)p.y) < 0) {
                trafficHover_ = false;
                invalidate();
            }
        }
        return 0;
    }
    handled = false;
    return 0;
}

void AppWindow::testWheel(float xPt, float yPt, int delta) {
    const float x = pt(xPt);
    const auto& t = T();
    const auto& mo = env_.cfg->motion();
    if (!sheets_.empty()) return;
    if (x < pt(t.sidebarInset * 2 + t.sidebarWidth)) {
        if (sideScroll_.scrollBy(wheelPixels(delta, pt(env_.cfg->theme().scrollLine), height_ * 0.8f), mo.scroll)) invalidate();
    } else {
        scroll_.setMax(contentH_ - height_);
        if (scroll_.scrollBy(wheelPixels(delta, pt(env_.cfg->theme().scrollLine), height_ * 0.9f), mo.scroll)) invalidateScroll();
    }
    (void)yPt;
}

void AppWindow::minimize() {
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

void AppWindow::minimizeNow() {
    if (!minimizeWaiting_) return;
    minimizeWaiting_ = false;
    KillTimer(hwnd_, kMinimizeTimer);
    ShowWindow(hwnd_, SW_MINIMIZE);
}

void AppWindow::testClick(float xPt, float yPt) {
    testMouse(WM_MOUSEMOVE, xPt, yPt);
    testMouse(WM_LBUTTONDOWN, xPt, yPt);
    testMouse(WM_LBUTTONUP, xPt, yPt);
}

void AppWindow::testMouse(UINT msg, float xPt, float yPt) { onMouse(msg, pt(xPt), pt(yPt), msg == WM_LBUTTONDOWN ? MK_LBUTTON : 0); }

void AppWindow::testKey(UINT msg, WPARAM wp) { onKey(msg, wp); }

void AppWindow::testDoubleClick(float xPt, float yPt) {
    testMouse(WM_MOUSEMOVE, xPt, yPt);
    testMouse(WM_LBUTTONDOWN, xPt, yPt);
    testMouse(WM_LBUTTONUP, xPt, yPt);
    testMouse(WM_LBUTTONDBLCLK, xPt, yPt);
    testMouse(WM_LBUTTONUP, xPt, yPt);
}

void AppWindow::testDrag(float x0Pt, float y0Pt, float x1Pt, float y1Pt) {
    // Настоящая мышь не двигается: начало перетаскивания (dragStart_) сдвигается так, чтобы курсор «был» в начальной
    // точке — движение до конечной то же, что у мыши
    testMouse(WM_MOUSEMOVE, x0Pt, y0Pt);
    testMouse(WM_LBUTTONDOWN, x0Pt, y0Pt);
    POINT cur;
    GetCursorPos(&cur);
    dragStart_.x = cur.x - (LONG)std::lround(pt(x1Pt - x0Pt));
    dragStart_.y = cur.y - (LONG)std::lround(pt(y1Pt - y0Pt));
    testMouse(WM_MOUSEMOVE, x1Pt, y1Pt);
    render(); // новое место — раз в кадр, перед рисованием (pendingRect_)
    testMouse(WM_LBUTTONUP, x1Pt, y1Pt);
}

RectF AppWindow::testSearchRect() const {
    const auto& t = T();
    if (!spec_.searchInSidebar) {
        const RectF r = searchRect();
        return RectF{r.x / scale_, r.y / scale_, r.w / scale_, r.h / scale_};
    }
    return RectF{t.sidebarInset + t.searchInset, t.sidebarInset + t.searchTop, t.sidebarWidth - t.searchInset * 2, t.searchHeight};
}

// Меню открыто нажатием: отпускание решит, щелчок это (меню остаётся) или «нажал — повёл — отпустил» (MenuController)
void AppWindow::armMenuPress() {
    if (!env_.menus) return;
    POINT p;
    GetCursorPos(&p);
    env_.menus->armPressRelease(p);
}

bool AppWindow::textAt(float x, float y) const {
    // Открыт лист — только его поля
    for (auto it = sheets_.rbegin(); it != sheets_.rend(); ++it) {
        if ((*it)->closing) continue;
        const SheetState& s = **it;
        return sheetTextAt(s, x - s.rect.x, y - s.rect.y);
    }
    const RectF sr = searchRect();
    // Свёрнутое поле справа — кнопка, не текст
    if (sr.contains(x, y)) return (spec_.searchInSidebar || searchOpen_.value() > 0.5) && (query_.empty() || x <= sr.right() - pt(24)); // кроме «очистить»
    return contentTextAt(x, y);
}

void AppWindow::onMouse(UINT msg, float x, float y, WPARAM keys) {
    const auto& t = T();
    const float colW = pt(t.sidebarInset * 2 + t.sidebarWidth);

    // Наследник — раньше каркаса (правый щелчок по строке со своим меню)
    if (mouseFirst(msg, x, y)) return;

    // Выделение протягиванием в поле ввода (поиск или поле наследника — страницы, листа)
    if (drag_ == Drag::Text && (msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP)) {
        if (msg == WM_LBUTTONUP) {
            drag_ = Drag::None;
            return;
        }
        if (textDragSearch_) searchEdited(searchEdit_.mouseDrag(x));
        else textDragContent(x);
        return;
    }
    // Перетаскивание (окно, размер, своё у наследника — ползунок, полосы прокрутки) — в первую очередь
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
            const int dx = now.x - dragStart_.x, dy = now.y - dragStart_.y;
            const LONG minH = (LONG)std::ceil(t.windowMinHeight * scale_), minW = (LONG)std::ceil(t.windowMinWidth * scale_);
            if (dragEdge_ & kEdgeBottom) r.bottom = std::max(r.top + minH, std::min<LONG>(monitor_.work.bottom, dragRect_.bottom + dy));
            else if (dragEdge_ & kEdgeTop) r.top = std::min(r.bottom - minH, std::max<LONG>(monitor_.work.top, dragRect_.top + dy));
            // Ширина (Spec.resizeWidth): не уже windowMinWidth и не за край рабочей области своего монитора
            if (dragEdge_ & kEdgeRight) r.right = std::max(r.left + minW, std::min<LONG>(monitor_.work.right, dragRect_.right + dx));
            else if (dragEdge_ & kEdgeLeft) r.left = std::min(r.right - minW, std::max<LONG>(monitor_.work.left, dragRect_.left + dx));
            pendingRect_ = r;
            pendingRectSet_ = true;
            invalidate();
            return;
        }
        case Drag::Content:
            contentDragMove(x, y);
            return;
        case Drag::ScrollContent:
        case Drag::ScrollSide: {
            const bool side = drag_ == Drag::ScrollSide;
            SmoothScroll& s = side ? sideScroll_ : scroll_;
            const float total = (side ? sideContentH_ : contentH_);
            const float view = side ? height_ - pt(t.sidebarInset) * 2 : height_;
            const float k = total / std::max(1.0f, view);
            s.jumpTo(dragGrab_ + ((float)now.y - (float)dragStart_.y) * k);
            if (side) invalidate();
            else invalidateScroll();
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
        if(s.closing) {pressSheetButton_=-1;return;}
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
            // Строки листа (переключатели, флажки, кнопки) — у наследника
            if (hb < 0) sheetBodyMouseDown(s, lx, ly);
            invalidate();
        } else if (msg == WM_LBUTTONUP) {
            const int was = pressSheetButton_;
            pressSheetButton_ = -1;
            invalidate();
            if (was >= 0 && was == hb && was < (int)s.sheet.buttons.size()) {
                if(!acceptSheetButton(s,size_t(was))) return;
                auto act = s.sheet.buttons[was].action;
                closeSheet();
                if (act) act();
            }
        }
        return;
    }

    if (msg == WM_MOUSEMOVE) {
        // Наведение: светофор, «‹ ›»; строки и кнопки содержимого — у наследника
        const bool th = trafficAt(x, y) >= 0 || (x > pt(t.sidebarInset + t.trafficX - 10) && x < pt(t.sidebarInset + t.trafficX) + 2 * pt(t.trafficPitch) + pt(10) &&
                                                  y > pt(t.sidebarInset + t.trafficY - 10) && y < pt(t.sidebarInset + t.trafficY + 10));
        bool changed = th != trafficHover_;
        trafficHover_ = th || pressTraffic_ >= 0;
        const RectF nav = navRect();
        const int hn = nav.contains(x, y) ? (x < nav.cx() ? -1 : 1) : 0;
        changed |= hn != hoverNav_;
        hoverNav_ = hn;
        // Элементы панели инструментов справа: сегмент под курсором (нажатый держит подсветку, пока курсор над ним)
        const ToolRef ht = toolAt(x, y);
        changed |= !(ht == hoverTool_);
        hoverTool_ = ht;
        changed = hoverContent(x, y, changed);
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
        // Элементы панели инструментов справа: всплывающая кнопка открывает меню сразу (как у Mac — по нажатию; отпускание
        // решит, щелчок это или «нажал — повёл — отпустил»), кнопка и сегменты — по отпусканию
        if (const ToolRef tr = toolAt(x, y); tr.valid()) {
            const ToolItem& it = toolGroups_[tr.group].items[tr.item];
            if (searchFocused_ && query_.empty()) searchFocused_ = false; // поле без текста сворачивается
            if (!it.enabled) return;
            pressTool_ = tr;
            hoverTool_ = tr;
            invalidate();
            if (it.kind == ToolItem::Kind::Popup && it.onMenu) {
                const RectF r = layoutTools()[tr.group].items[tr.item];
                RECT sr{rect_.left + (LONG)std::floor(r.x), rect_.top + (LONG)std::floor(r.y), rect_.left + (LONG)std::ceil(r.right()),
                        rect_.top + (LONG)std::ceil(r.bottom())};
                if (env_.menuSoon) env_.menuSoon();
                auto cb = it.onMenu; // меню может перестроить панель инструментов
                cb(sr);
                armMenuPress();
                pressTool_ = ToolRef{};
            }
            return;
        }
        // Поиск
        const RectF sr = searchRect();
        if (sr.contains(x, y)) {
            searchFocused_ = true;
            onSearchFocused(); // поле ввода наследника отпускает фокус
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
        // Список боковой панели, строки и кнопки содержимого — у наследника
        if (pressContent(msg, x, y)) return;
        // Пустое место — тянем окно; двойной щелчок по панели инструментов — «Заполнить экран» по высоте
        if (inDragArea(x, y) || x >= colW || y > pt(t.listTop)) {
            if (msg == WM_LBUTTONDBLCLK && y < pt(t.toolbarHeight)) {
                titleDoubleClick();
                return;
            }
            drag_ = Drag::Window;
            GetCursorPos(&dragStart_);
            dragRect_ = rect_;
        }
        return;
    }

    if (msg == WM_LBUTTONUP) {
        // Наследник отпускает своё раньше конца перетаскивания (ссылка в заголовке раздела)
        if (releaseContentFirst(x, y)) return;
        const Drag was = drag_;
        drag_ = Drag::None;
        if (was == Drag::Content) {
            contentDragEnd(x, y);
            return;
        }
        if (was == Drag::Resize) reserveForResize(false);
        if (was == Drag::Resize || was == Drag::Window) finishMove(); // место и размер — на следующий раз (Spec.statePath)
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
            else toggleZoom(); // зелёная — «Заполнить экран» и обратно (у окна постоянной ширины — только по высоте)
            return;
        }
        if (pressTool_.valid()) {
            const ToolRef pr = pressTool_;
            pressTool_ = ToolRef{};
            invalidate();
            if (!(toolAt(x, y) == pr) || pr.group >= (int)toolGroups_.size() || pr.item >= (int)toolGroups_[pr.group].items.size()) return;
            ToolItem& it = toolGroups_[pr.group].items[pr.item];
            if (it.kind == ToolItem::Kind::Segmented) it.selected = pr.seg; // «таблетка» едет к нажатому сразу
            auto cb = it.onPress;                                           // действие может перестроить панель
            if (cb) cb(pr.seg);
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
        // Кнопки содержимого, строки — у наследника
        releaseContent(x, y);
        return;
    }
    (void)keys;
}

bool AppWindow::onKey(UINT msg, WPARAM wp) {
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    // Поле ввода наследника в фокусе (страница или лист): буквы, курсор, выделение и буфер обмена — в него. Enter и Esc
    // он отдаёт дальше: у листа это основная кнопка и отмена
    if (keyFirst(msg, wp)) return true;
    // Лист: буквы мимо его полей не уходят в поиск за ним
    if (!sheets_.empty() && msg == WM_CHAR) return true;
    // Лист: Enter — основная кнопка, Esc — отмена
    if (!sheets_.empty() && msg == WM_KEYDOWN) {
        SheetState& s = *sheets_.back();
        if(s.closing) return true;
        for (size_t i = 0; i < s.sheet.buttons.size(); ++i) {
            const auto& b = s.sheet.buttons[i];
            if ((wp == VK_RETURN && b.primary) || (wp == VK_ESCAPE && b.cancel)) {
                if(!acceptSheetButton(s,i)) return true;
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
            onSearchFocused();
            searchEdit_.selectAll(); // ⌘F у Mac выделяет набранное — новый поиск заменяет его
            updateBlink();
            invalidate();
            return true;
        }
        if (ctrl && (wp == 'W' || wp == 'Q')) { // ⌘W и ⌘Q: приложение закрывается вместе с окном, как «Системные настройки» у Mac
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
            // Свои клавиши наследника (стрелки по боковой панели)
            if (keyContent(msg, wp)) return true;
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
            // Enter в поиске — первый найденный (у наследника), фокус уходит в список
            onSearchSubmit();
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
            if (keyContent(msg, wp)) return true;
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

} // namespace tahoe
