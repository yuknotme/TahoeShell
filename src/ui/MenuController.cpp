#include "ui/MenuController.h"
#include "core/Log.h"
#include "ui/MenuBar.h"

namespace tahoe {

namespace {
MenuController* g_menu = nullptr;
}

void MenuController::init(const MenuPanel::Env& env) {
    env_ = env;
    g_menu = this;
}

void MenuController::destroy() {
    closeAll(false);
    for (auto& p : panels_) p->destroy();
    panels_.clear();
    g_menu = nullptr;
}

MenuPanel& MenuController::panel(int level) {
    while ((int)panels_.size() <= level) {
        auto p = std::make_unique<MenuPanel>();
        p->init(env_);
        panels_.push_back(std::move(p));
    }
    return *panels_[level];
}

// ───────────────────────────── хуки ─────────────────────────────

void MenuController::startTracking() {
    if (tracking_) return;
    tracking_ = true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    mouseHook_ = SetWindowsHookExW(WH_MOUSE_LL, mouseHook, inst, 0);
    keyHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, keyHook, inst, 0);
}

void MenuController::stopTracking() {
    if (!tracking_) return;
    tracking_ = false;
    if (mouseHook_) UnhookWindowsHookEx(mouseHook_);
    if (keyHook_) UnhookWindowsHookEx(keyHook_);
    mouseHook_ = keyHook_ = nullptr;
}

LRESULT CALLBACK MenuController::mouseHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && g_menu && g_menu->tracking_) {
        auto* m = reinterpret_cast<MSLLHOOKSTRUCT*>(lp);
        if (!(m->flags & LLMHF_INJECTED) && g_menu->onMouse(wp, m->pt)) return 1;
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

LRESULT CALLBACK MenuController::keyHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && g_menu && g_menu->tracking_) {
        auto* k = reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
        if (!(k->flags & LLKHF_INJECTED)) {
            bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
            switch (k->vkCode) {
            case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
            case VK_MENU: case VK_LMENU: case VK_RMENU:
                break;
            case VK_LWIN: case VK_RWIN:
                if (down) g_menu->closeAll(false);
                break;
            default:
                if (down) g_menu->onKey(k->vkCode);
                return 1; // пока меню открыто, клавиши принадлежат меню
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// ───────────────────────────── открытие ─────────────────────────────

void MenuController::truncate(int level) {
    for (int l = level; l < depth_; ++l) panel(l).close(false);
    depth_ = std::min(depth_, level);
    if (pendingLevel_ >= level) pendingLevel_ = pendingIndex_ = -1;
}

void MenuController::openRoot(std::vector<MenuItem> items, POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop, bool above) {
    truncate(0);
    monitor_ = monitor;
    backdrop_ = backdrop;
    panel(0).open(std::move(items), anchor, -1, monitor, backdrop, above);
    depth_ = 1;
    openedAt_ = now_;
    startTracking();
}

void MenuController::openFromBar(MenuBar* bar, int titleIndex) {
    if (tracking_ && bar_ == bar && barIndex_ == titleIndex) {
        closeAll(true);
        return;
    }
    if (bar_ && bar_ != bar) bar_->setOpenIndex(-1);
    bar_ = bar;
    barIndex_ = titleIndex;
    bar->setOpenIndex(titleIndex);
    RECT r = bar->titleScreenRect(titleIndex);
    POINT anchor{r.left, bar->screenBottom() + (LONG)std::round(env_.cfg->theme().menu.gap * bar->scale())};
    openRoot(bar->buildMenu(titleIndex), anchor, bar->monitor(), bar->backdrop());
}

void MenuController::openAt(std::vector<MenuItem> items, POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop, bool above) {
    if (bar_) bar_->setOpenIndex(-1);
    bar_ = nullptr;
    barIndex_ = -1;
    openRoot(std::move(items), anchor, monitor, backdrop, above);
}

void MenuController::openSubmenu(int level, int index) {
    MenuPanel& parent = panel(level);
    if (index < 0 || index >= parent.count()) return;
    MenuItem& it = parent.item(index);
    std::vector<MenuItem> children = !it.children.empty() ? it.children : (it.populate ? it.populate() : std::vector<MenuItem>{});
    truncate(level + 1);
    if (children.empty()) return;
    const float s = monitor_.scale * env_.cfg->theme().uiScale;
    const auto& mt = env_.cfg->theme().menu;
    RECT r = parent.itemScreenRect(index);
    const RECT& c = parent.contentRect();
    POINT anchor{c.right + (LONG)std::round(2 * s), r.top - (LONG)std::round(mt.paddingV * s)};
    panel(level + 1).open(std::move(children), anchor, c.left - (LONG)std::round(2 * s), monitor_, backdrop_);
    depth_ = level + 2;
    if ((int)openedFrom_.size() <= level) openedFrom_.resize(level + 1, -1);
    openedFrom_[level] = index;
}

void MenuController::closeAll(bool animated) {
    for (int l = 0; l < depth_; ++l) panel(l).close(animated);
    depth_ = 0;
    pendingLevel_ = pendingIndex_ = -1;
    if (bar_) bar_->setOpenIndex(-1);
    bar_ = nullptr;
    barIndex_ = -1;
    stopTracking();
}

void MenuController::activate(int level, int index) {
    MenuPanel& p = panel(level);
    MenuItem& it = p.item(index);
    if (!it.selectable()) return;
    if (it.hasSubmenu()) {
        openSubmenu(level, index);
        if (depth_ > level + 1) panel(level + 1).moveHighlight(1);
        return;
    }
    auto action = it.action;
    p.setHighlight(index);
    p.blink([this, action] {
        closeAll(true);
        if (action) action();
    });
}

int MenuController::deepestAt(POINT pt) const {
    for (int l = depth_ - 1; l >= 0; --l)
        if (panels_[l]->isOpen() && panels_[l]->contains(pt)) return l;
    return -1;
}

// ───────────────────────────── ввод ─────────────────────────────

bool MenuController::onMouse(WPARAM msg, POINT pt) {
    if (depth_ > 0 && panel(depth_ - 1).blinking()) return msg != WM_MOUSEMOVE; // идёт мигание выбранного пункта
    int level = deepestAt(pt);
    switch (msg) {
    case WM_MOUSEMOVE: {
        if (level >= 0) {
            MenuPanel& p = panel(level);
            int idx = p.itemAt(pt);
            p.setHighlight(idx);
            // Наведение на пункт: подменю открывается/закрывается с небольшой задержкой
            bool isOpenChild = depth_ > level + 1 && idx >= 0 && idx == openedFromIndex(level);
            if (isOpenChild) {
                pendingLevel_ = pendingIndex_ = -1; // вернулись на пункт, который открыл подменю
            } else if (pendingLevel_ != level || pendingIndex_ != idx) {
                pendingLevel_ = level;
                pendingIndex_ = idx;
                pendingTime_ = now_;
            }
        } else {
            if (depth_ > 0 && depth_ - 1 == 0) panel(0).setHighlight(-1);
            if (bar_) {
                int t = bar_->titleAt(pt);
                if (t >= 0 && t != barIndex_) openFromBar(bar_, t); // переход между меню наведением — как в macOS
            }
        }
        return false;
    }
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
        mouseDownInside_ = level >= 0;
        if (level >= 0) return true;
        if (bar_) {
            int t = bar_->titleAt(pt);
            if (t >= 0) {
                if (t == barIndex_) closeAll(true);
                else openFromBar(bar_, t);
                return true;
            }
        }
        closeAll(true); // клик мимо меню закрывает его и не уходит дальше (как в macOS)
        return true;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
        if (level >= 0) {
            int idx = panel(level).itemAt(pt);
            if (idx >= 0) activate(level, idx);
            return true;
        }
        return true;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
        if (msg == WM_MBUTTONDOWN || msg == WM_XBUTTONDOWN) closeAll(true);
        return true;
    }
    return false;
}

bool MenuController::onKey(DWORD vk) {
    if (depth_ == 0) {
        closeAll(false);
        return false;
    }
    MenuPanel& top = panel(depth_ - 1);
    switch (vk) {
    case VK_ESCAPE:
        if (depth_ > 1) truncate(depth_ - 1);
        else closeAll(true);
        break;
    case VK_DOWN: top.moveHighlight(1); break;
    case VK_UP: top.moveHighlight(-1); break;
    case VK_RIGHT: {
        int h = top.highlight();
        if (h >= 0 && top.item(h).hasSubmenu()) {
            int level = depth_ - 1;
            openSubmenu(level, h);
            if (depth_ > level + 1) panel(level + 1).moveHighlight(1);
        } else if (bar_) {
            int n = bar_->titleCount();
            MenuBar* b = bar_;
            openFromBar(b, (barIndex_ + 1) % n);
            panel(0).moveHighlight(1);
        }
        break;
    }
    case VK_LEFT:
        if (depth_ > 1) {
            truncate(depth_ - 1);
        } else if (bar_) {
            int n = bar_->titleCount();
            MenuBar* b = bar_;
            openFromBar(b, (barIndex_ + n - 1) % n);
            panel(0).moveHighlight(1);
        }
        break;
    case VK_RETURN:
    case VK_SPACE:
        if (top.highlight() >= 0) activate(depth_ - 1, top.highlight());
        break;
    }
    return true;
}

int MenuController::openedFromIndex(int level) const {
    return level >= 0 && level < (int)openedFrom_.size() && depth_ > level + 1 ? openedFrom_[level] : -1;
}

// ───────────────────────────── кадр ─────────────────────────────

bool MenuController::tick(double dt) {
    now_ += dt;
    bool anim = false;
    if (pendingLevel_ >= 0 && now_ - pendingTime_ >= env_.cfg->motion().menu.submenuDelay) {
        int level = pendingLevel_, idx = pendingIndex_;
        pendingLevel_ = pendingIndex_ = -1;
        if (level < depth_) {
            if (idx >= 0 && panel(level).item(idx).hasSubmenu() && panel(level).item(idx).enabled) openSubmenu(level, idx);
            else truncate(level + 1);
        }
    }
    if (pendingLevel_ >= 0) anim = true;
    for (auto& p : panels_) anim |= p->tick(dt);
    return anim;
}

bool MenuController::needsRender() const {
    for (auto& p : panels_)
        if (p->needsRender()) return true;
    return false;
}

void MenuController::render() {
    for (auto& p : panels_) p->render();
}

void MenuController::forgetBackdrops() {
    closeAll(false);
    backdrop_ = nullptr;
    for (auto& p : panels_) p->forgetBackdrops();
}

void MenuController::requestSnapshot(std::wstring path, std::function<void()> done, int level) {
    if (depth_ > level) panel(level).requestSnapshot(std::move(path), std::move(done));
    else if (done) done();
}

} // namespace tahoe
