#include "ui/MenuController.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/InputHooks.h"
#include "ui/MenuBar.h"

namespace tahoe {

namespace {
MenuController* g_menu = nullptr;

// Следующий заголовок строки меню в сторону dir (+1 / −1), который на экране. Не поместившиеся скрыты (у них x = 0,
// w = 0): стрелки перебирали и их — меню открывалось у левого края монитора без подсветки заголовка. Видимых других
// нет — остаётся from
int nextVisibleTitle(const MenuBar& bar, int from, int dir) {
    const int n = bar.titleCount();
    for (int step = 1; step < n; ++step) {
        const int i = ((from + dir * step) % n + n) % n;
        if (bar.titleVisible(i)) return i;
    }
    return from;
}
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

void MenuController::onHookMouse(WPARAM msg, POINT pt, bool opener) {
    // A context menu opened by button-up must never select a row on that same release.
    if (opener && !pressArmed_ && !bar_) return;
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
    if (searchLevel_ >= level) {
        searchLevel_ = -1;
        searchQuery_.clear();
        searchBase_.clear();
    }
    if (level == 0) {
        searchIndex_.clear();
        searchIndexed_ = false;
        ++rootToken_; // меню закрыто или открыто другое — пункты, что ещё в пути, уже не нужны
    }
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
    // Пункты из другого потока (UI Automation, окно Проводника): пришли — на место прежних, та же панель на том же месте.
    // Пользователь уже в подменю или ищет — не мешаем ему, остаются прежние
    if (auto fetch = bar->asyncMenu(titleIndex)) {
        const uint64_t token = rootToken_;
        fetch([this, token, bar, titleIndex, anchor](std::vector<MenuItem> items) {
            if (token != rootToken_ || bar_ != bar || barIndex_ != titleIndex || depth_ != 1 || items.empty()) return;
            if (searchLevel_ >= 0 || panel(0).blinking() || async_.token) return;
            const int hl = panel(0).highlight();
            panel(0).replace(std::move(items),anchor,INT_MIN);
            if (hl >= 0 && hl < panel(0).count() && panel(0).item(hl).selectable()) panel(0).setHighlight(hl);
        });
    }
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
    else panel(level + 1).open(std::move(children), anchor, flipX, monitor_, backdrop_, MenuPlace::Below,true);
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
    if (searchKey(vk)) return true;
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
            MenuBar* b = bar_;
            // Тот же заголовок (другого видимого нет) — меню остаётся: openFromBar того же закрыл бы его
            const int next = nextVisibleTitle(*b, barIndex_, 1);
            if (next == barIndex_) break;
            openFromBar(b, next);
            panel(0).moveHighlight(1);
        }
        break;
    }
    case VK_LEFT:
        if (depth_ > 1) {
            truncate(depth_ - 1);
        } else if (bar_) {
            MenuBar* b = bar_;
            const int next = nextVisibleTitle(*b, barIndex_, -1);
            if (next == barIndex_) break;
            openFromBar(b, next);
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

// ───────────────────────────── поиск по пунктам («Справка») ─────────────────────────────

bool MenuController::searchKey(DWORD vk) {
    const int level = depth_ - 1;
    MenuPanel& top = panel(level);
    if (top.count() == 0 || !top.item(0).search) return false;
    if (searchLevel_ != level) {
        searchLevel_ = level;
        searchQuery_.clear();
        searchBase_.clear();
        for (int i = 0; i < top.count(); ++i) searchBase_.push_back(top.item(i));
    }
    switch (vk) {
    case VK_BACK:
        if (!searchQuery_.empty()) searchQuery_.pop_back();
        updateSearch();
        return true;
    case VK_ESCAPE:
        if (searchQuery_.empty()) return false; // пустое поле — Esc закрывает меню
        searchQuery_.clear();
        updateSearch();
        return true;
    case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT: case VK_RETURN: case VK_TAB:
        return false;
    case VK_SPACE:
        if (searchQuery_.empty()) return false;
        searchQuery_ += L' ';
        updateSearch();
        return true;
    default: {
        // Буква — по раскладке программы, в которой открыто меню (меню не забирает фокус), как и type-select
        const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
        const UINT ch = MapVirtualKeyExW(vk, MAPVK_VK_TO_CHAR, layout);
        if ((ch & 0x80000000) || ch < 0x20 || ch == 0x7F) return true; // не буква — в поле ничего, меню не реагирует
        searchQuery_ += (wchar_t)towlower((wchar_t)ch);
        updateSearch();
        return true;
    }
    }
}

void MenuController::indexMenus() {
    searchIndexed_ = true;
    searchIndex_.clear();
    if (!bar_) return;
    std::function<void(const std::vector<MenuItem>&, const std::wstring&, int)> walk = [&](const std::vector<MenuItem>& items,
                                                                                          const std::wstring& where, int depth) {
        for (const MenuItem& it : items) {
            if (it.separator || it.header || it.search || it.title.empty()) continue;
            const std::wstring title = it.raw ? it.title : lang::tr(it.title); // ищется то, что видно
            if (it.hasSubmenu()) {
                // Подменю, которое собирается в другом потоке (меню Windows, «Недавние объекты»), не ждём
                if (depth >= 3 || (it.children.empty() && !it.populate)) continue;
                walk(!it.children.empty() ? it.children : it.populate(), where + L" › " + title, depth + 1);
                continue;
            }
            if (!it.action) continue;
            SearchEntry e;
            e.item = it;
            e.item.title = title;
            e.item.raw = true;
            e.where = where;
            e.low = toLower(title);
            searchIndex_.push_back(std::move(e));
        }
    };
    for (int i = 0; i < bar_->titleCount(); ++i) {
        if (i == barIndex_ || bar_->titleIsLogo(i)) continue; // [M] у Mac поиск — по меню программы
        walk(bar_->buildMenu(i), bar_->titleText(i), 1);
    }
}

void MenuController::updateSearch() {
    if (searchLevel_ < 0 || searchLevel_ >= depth_ || searchBase_.empty()) return;
    MenuPanel& p = panel(searchLevel_);
    std::vector<MenuItem> items;
    MenuItem field = searchBase_[0];
    field.title = searchQuery_;
    field.raw = true;
    items.push_back(std::move(field));
    int first = -1;
    std::wstring q = searchQuery_;
    while (!q.empty() && q.back() == L' ') q.pop_back();
    if (q.empty()) {
        items.insert(items.end(), searchBase_.begin() + 1, searchBase_.end());
    } else {
        if (!searchIndexed_) indexMenus();
        items.push_back(MenuItem::sep());
        items.push_back(MenuItem::section(L"Пункты меню"));
        const size_t limit = (size_t)std::max(1, env_.cfg->theme().menu.searchResults);
        std::vector<const SearchEntry*> found;
        for (const SearchEntry& e : searchIndex_)
            if (e.low.find(q) != std::wstring::npos && found.size() < limit) found.push_back(&e);
        for (const SearchEntry* e : found) {
            MenuItem m = e->item;
            // Одинаковые названия в разных меню («Увеличить» в «Виде» и в «Окне») — с меню, откуда пункт
            const bool twin = std::count_if(found.begin(), found.end(), [e](const SearchEntry* o) { return o->low == e->low; }) > 1;
            if (twin) m.title += L" (" + e->where + L")";
            if (first < 0 && m.enabled) first = (int)items.size();
            items.push_back(std::move(m));
        }
        if (found.empty()) {
            MenuItem none;
            none.title = L"Нет результатов";
            none.enabled = false;
            items.push_back(std::move(none));
        }
        if (searchBase_.size() > 1) {
            items.push_back(MenuItem::sep());
            items.insert(items.end(), searchBase_.begin() + 1, searchBase_.end());
        }
    }
    truncate(searchLevel_ + 1);
    const RECT c = p.contentRect();
    p.replace(std::move(items), POINT{c.left, c.top}, INT_MIN);
    if (first >= 0) p.setHighlight(first);
}

// Самопроверка: набрать запрос в поле поиска, как с клавиатуры
void MenuController::testType(const std::wstring& text) {
    if (depth_ == 0 || !searchKey(VK_BACK)) return; // поле есть (Backspace по пустому — ничего)
    for (wchar_t c : text) {
        searchQuery_ += (wchar_t)towlower(c);
    }
    updateSearch();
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
