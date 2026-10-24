#include "ui/MenuController.h"
#include "core/Log.h"
#include "platform/InputHooks.h"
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

// Хуки живут в отдельном потоке (platform/InputHooks.h): они глотают нажатия, пока меню открыто,
// и присылают события сюда — в onHookMouse / onHookKey.
void MenuController::startTracking() {
    if (tracking_) return;
    tracking_ = true;
    InputHooks::get().setMenuTracking(true);
}

void MenuController::stopTracking() {
    if (!tracking_) return;
    tracking_ = false;
    InputHooks::get().setMenuTracking(false);
}

void MenuController::onHookMouse(WPARAM msg, POINT pt) {
    if (tracking_) onMouse(msg, pt);
}

void MenuController::onHookKey(DWORD vk) {
    if (!tracking_) return;
    if (vk == VK_LWIN || vk == VK_RWIN) closeAll(false);
    else onKey(vk);
}

// ───────────────────────────── открытие ─────────────────────────────

void MenuController::truncate(int level) {
    for (int l = level; l < depth_; ++l) panel(l).close(false);
    depth_ = std::min(depth_, level);
    if (pendingLevel_ >= level) pendingLevel_ = pendingIndex_ = -1;
    if (async_.token && async_.level + 1 >= level) async_ = {}; // ждали подменю, которое закрылось
}

void MenuController::openRoot(std::vector<MenuItem> items, POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop, MenuPlace place,
                              int flipRightX) {
    truncate(0);
    if (beforeOpen) beforeOpen();
    monitor_ = monitor;
    if (workArea) monitor_.work = workArea(monitor); // и для подменю
    backdrop_ = backdrop;
    panel(0).open(std::move(items), anchor, flipRightX, monitor_, backdrop, place);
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

void MenuController::armPressRelease(POINT press) {
    if (depth_ == 0) return;
    pressArmed_ = true;
    pressPt_ = press;
    pressAt_ = GetTickCount64();
}

void MenuController::openAt(std::vector<MenuItem> items, POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop, MenuPlace place,
                            int flipRightX) {
    if (bar_) bar_->setOpenIndex(-1);
    bar_ = nullptr;
    barIndex_ = -1;
    openRoot(std::move(items), anchor, monitor, backdrop, place, flipRightX);
}

void MenuController::openSubmenu(int level, int index) {
    MenuPanel& parent = panel(level);
    if (index < 0 || index >= parent.count()) return;
    MenuItem& it = parent.item(index);
    if (it.children.empty() && !it.populate && it.populateAsync) {
        if (async_.token && async_.level == level && async_.index == index) return; // уже ждём это подменю
        truncate(level + 1);
        async_ = AsyncSub{level, index, ++asyncToken_, now_, false};
        auto fetch = it.populateAsync; // копия: пункты родителя могут смениться
        fetch([this, token = async_.token](std::vector<MenuItem> items) { asyncArrived(token, std::move(items)); });
        return;
    }
    std::vector<MenuItem> children = !it.children.empty() ? it.children : (it.populate ? it.populate() : std::vector<MenuItem>{});
    showSubmenu(level, index, std::move(children), false);
}

void MenuController::showSubmenu(int level, int index, std::vector<MenuItem> children, bool replace) {
    if (level >= depth_) return;
    MenuPanel& parent = panel(level);
    if (index < 0 || index >= parent.count()) return;
    if (!replace) {
        const AsyncSub keep = async_; // «Загрузка…» на месте этого же подменю — ожидание остаётся
        truncate(level + 1);
        async_ = keep;
    }
    if (children.empty()) return;
    const float s = env_.cfg->scaleFor(monitor_.scale);
    const auto& mt = env_.cfg->theme().menu;
    RECT r = parent.itemScreenRect(index);
    const RECT& c = parent.contentRect();
    POINT anchor{c.right + (LONG)std::round(2 * s), r.top - (LONG)std::round(mt.paddingV * s)};
    const int flipX = c.left - (LONG)std::round(2 * s);
    if (replace && depth_ > level + 1) panel(level + 1).replace(std::move(children), anchor, flipX);
    else panel(level + 1).open(std::move(children), anchor, flipX, monitor_, backdrop_);
    depth_ = level + 2;
    if ((int)openedFrom_.size() <= level) openedFrom_.resize(level + 1, -1);
    openedFrom_[level] = index;
}

void MenuController::asyncArrived(uint64_t token, std::vector<MenuItem> items) {
    if (!async_.token || token != async_.token) return; // ушли с пункта или меню закрыли
    const AsyncSub a = async_;
    async_ = {};
    if (a.level >= depth_) return;
    if (items.empty()) {
        MenuItem none;
        none.title = L"Нет пунктов";
        none.enabled = false;
        items.push_back(none);
    }
    showSubmenu(a.level, a.index, std::move(items), a.placeholder && depth_ > a.level + 1);
}

void MenuController::closeAll(bool animated) {
    const bool wasOpen = depth_ > 0;
    for (int l = 0; l < depth_; ++l) panel(l).close(animated);
    depth_ = 0;
    pressArmed_ = false;
    pendingLevel_ = pendingIndex_ = -1;
    async_ = {};
    if (bar_) bar_->setOpenIndex(-1);
    bar_ = nullptr;
    barIndex_ = -1;
    stopTracking();
    if (wasOpen && afterClose) afterClose();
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
            // Наведение на пункт: подменю открывается/закрывается с небольшой задержкой. Подменю, чьи пункты ещё
            // собираются, — тоже «открыто» (иначе ожидание начиналось бы заново с каждым движением мыши)
            bool isOpenChild = idx >= 0 && ((depth_ > level + 1 && idx == openedFromIndex(level)) ||
                                            (async_.token && async_.level == level && async_.index == idx));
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
        pressArmed_ = false; // новое нажатие — прежний щелчок, открывший меню, позади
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
        if (pressArmed_) {
            // Отпускание нажатия, которое открыло меню (кнопка выбора)
            pressArmed_ = false;
            const bool click = GetTickCount64() - pressAt_ < (ULONGLONG)(env_.cfg->motion().menu.clickToOpen * 1000) &&
                               std::abs(pt.x - pressPt_.x) <= GetSystemMetrics(SM_CXDRAG) && std::abs(pt.y - pressPt_.y) <= GetSystemMetrics(SM_CYDRAG);
            if (click) return true; // щелчок — меню остаётся открытым
            if (level < 0) {
                closeAll(true); // подержали и отпустили мимо меню — без выбора
                return true;
            }
        }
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
    default: {
        // Буква — к первому пункту с таким началом (type-select, как у Mac); набор копится, пока печатают без паузы.
        // Буква — по раскладке программы, в которой открыто меню (меню не забирает фокус)
        const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
        const UINT ch = MapVirtualKeyExW(vk, MAPVK_VK_TO_CHAR, layout);
        if ((ch & 0x80000000) || ch < 0x20 || ch == 0x7F) break; // мёртвая клавиша, не буква
        if (now_ - typedAt_ > env_.cfg->motion().menu.typeSelectPause) typed_.clear();
        typedAt_ = now_;
        typed_ += (wchar_t)ch;
        const int found = top.findPrefix(typed_);
        if (found >= 0) top.setHighlight(found);
        break;
    }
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
    // Пункты подменю собираются дольше asyncWait — «Загрузка…» на его месте, пока не придут
    if (async_.token && !async_.placeholder) {
        if (now_ - async_.since >= env_.cfg->motion().menu.asyncWait) {
            MenuItem wait;
            wait.title = L"Загрузка…";
            wait.enabled = false;
            async_.placeholder = true;
            showSubmenu(async_.level, async_.index, {wait}, false);
        } else {
            anim = true; // нужен следующий кадр, чтобы заметить срок
        }
    }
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
