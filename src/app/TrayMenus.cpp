// Меню значков трея — нашим стеклом (docs/architecture.md → «Меню значков трея»): щелчок уходит программе как обычно,
// её меню Win32 перехватывает platform/NativeMenus и отдаёт пункты; здесь из них — меню Tahoe под значком, выбор —
// обратно в меню программы. Программа не ответила ничем — своё меню: открыть программу, убрать значок из строки меню
#include "app/App.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "ui/MenuActions.h"

namespace tahoe {

namespace {
constexpr int kArmMs = 5000;      // пока кнопку держат — ждём меню (программы открывают его и на нажатии)
constexpr int kSettleRightMs = 700; // после отпускания правой: ни меню, ни окна за это время — программа молчит
constexpr int kSettleLeftMs = 500;
constexpr WPARAM kOurMenuClosed = 100; // WM_APP_NATIVEMENU: наше меню закрылось (после выполнения выбранного пункта)
} // namespace

void App::trayPress(MenuBar* bar, bool inPopup, const TrayIcon& icon, bool right, const RECT& rect) {
    trayMenu_ = TrayMenu{};
    // Значок самой оболочки — у него и так наше меню (showAppMenu)
    if (icon.pid == GetCurrentProcessId()) return;
    trayMenu_.uid = icon.uid;
    trayMenu_.right = right;
    trayMenu_.bar = bar;
    trayMenu_.inPopup = inPopup;
    trayMenu_.icon = rect;
    // [M] Правый щелчок в полосе: меню программ не Win32 после чтения пунктов отдают фокус прежнему окну (браузеру),
    // программа на миг делает активным своё окно — полоса закрывалась, а наше меню оставалось висеть одно. Как у Mac:
    // пока меню значка открыто (или его ждём), полоса держится; закрываются вместе (trayMenuClosed)
    trayPopup_.holdForMenu(inPopup && right);
    const POINT anchor{rect.left, rect.bottom};
    // Меню не Win32 (Discord, Steam) выбранный пункт выполняет повтором щелчка — копия значка: повтор идёт из потока
    // меню трея, а список значков живёт в потоке интерфейса
    std::function<void()> replay;
    if (right) {
        const TrayIcon copy = icon;
        const POINT at{(rect.left + rect.right) / 2, rect.bottom};
        replay = [copy, at] {
            TrayHost::postMouse(copy, WM_RBUTTONDOWN, at);
            TrayHost::postMouse(copy, WM_RBUTTONUP, at);
        };
    }
    trayMenu_.token = nativeMenus_.arm(icon.pid, anchor, kArmMs, right, std::move(replay));
}

void App::trayRelease(const TrayIcon& icon, bool right) {
    if (!trayMenu_.token || icon.uid != trayMenu_.uid || right != trayMenu_.right) return;
    nativeMenus_.settle(trayMenu_.token, right ? kSettleRightMs : kSettleLeftMs);
}

std::vector<MenuItem> App::trayMenuItems(const std::vector<NativeMenuItem>& items, const std::vector<int>& path, uint64_t token) {
    std::vector<MenuItem> out;
    for (size_t i = 0; i < items.size(); ++i) {
        const NativeMenuItem& n = items[i];
        if (n.separator) {
            // Разделители — как у Mac: ни в начале, ни в конце, ни два подряд
            if (!out.empty() && !out.back().separator) out.push_back(MenuItem::sep());
            continue;
        }
        MenuItem m;
        m.title = n.title;
        // Сочетание — как у меню программ в строке меню (MenuProvider): ⌘O, если так в настройках, иначе как у Windows
        const KeyCombo combo = parseKeys(n.shortcut);
        m.shortcut = combo.valid() ? formatShortcut(combo, cfg_.theme().menu.macShortcuts) : n.shortcut;
        m.raw = true; // текст программы — как есть, без перевода
        m.enabled = n.enabled;
        m.checked = n.checked;
        std::vector<int> at = path;
        at.push_back((int)i);
        if (n.submenu) {
            m.children = trayMenuItems(n.children, at, token);
            if (m.children.empty()) m.enabled = false; // пустое (или глубже, чем читаем) подменю
        } else {
            m.action = [this, token, at] {
                trayMenu_.chosen = true;
                nativeMenus_.invoke(token, at);
            };
        }
        out.push_back(std::move(m));
    }
    while (!out.empty() && out.back().separator) out.pop_back();
    return out;
}

void App::openTrayMenu(std::vector<MenuItem> items) {
    const TrayIcon* icon = trayHost_.find(trayMenu_.uid);
    // Не из macOS (у Mac значок убирают из строки ⌘-перетаскиванием и в «Системных настройках»): последний пункт —
    // «Убрать из строки меню» / «Показать в строке меню» (пользователь: убрать значок правым щелчком)
    if (icon) {
        const bool pinned = trayPins_.isPinned(*icon);
        const uint64_t uid = icon->uid;
        MenuItem pin;
        pin.title = pinned ? L"Убрать из строки меню" : L"Показать в строке меню";
        pin.action = [this, uid, pinned] {
            if (const TrayIcon* i = trayHost_.find(uid)) {
                trayPins_.setPinned(*i, !pinned);
                trayLayoutChanged();
            }
        };
        if (!items.empty()) items.push_back(MenuItem::sep());
        items.push_back(std::move(pin));
    }
    MenuBar* bar = trayMenu_.bar ? trayMenu_.bar : barAt(POINT{trayMenu_.icon.left, trayMenu_.icon.top});
    if (!bar) return;
    // [M] Как меню значка строки меню у Mac: левым краем — под левым краем значка, на зазоре меню ниже строки
    const LONG gap = (LONG)std::round(cfg_.theme().menu.gap * bar->scale());
    const POINT anchor{trayMenu_.icon.left, (trayMenu_.inPopup ? trayMenu_.icon.bottom : bar->screenBottom()) + gap};
    openingTrayMenu_ = true;
    menus_.openAt(std::move(items), anchor, bar->monitor(), bar->backdrop());
    openingTrayMenu_ = false;
    trayMenu_.shown = true;
    if (trayMenu_.bar) trayMenu_.bar->setTrayActive(trayMenu_.uid);
}

void App::trayMenuClosed() {
    if (!trayMenu_.shown) return;
    trayMenu_.shown = false;
    if (trayMenu_.bar) trayMenu_.bar->setTrayActive(0);
    if (trayMenu_.inPopup) trayPopup_.holdForMenu(false);
    // Выбран пункт программы — её меню закроет само выполнение; иначе (мимо, Esc, «Убрать из строки меню») — закрыть.
    // Пункт выполняется сразу после закрытия нашего меню — решаем, когда он уже выполнен
    PostMessageW(wnd_, WM_APP_NATIVEMENU, kOurMenuClosed, (LPARAM)trayMenu_.token);
}

void App::onNativeMenu(WPARAM event, uint64_t token) {
    if (event == kOurMenuClosed) {
        if (token != trayMenu_.token) return; // уже щёлкнули другой значок
        if (!trayMenu_.chosen) nativeMenus_.cancel(token);
        // Меню значка из полосы закрылось: выбран пункт (он уже выполнен) или щелчок мимо обоих — полоса тоже. Esc или
        // щелчок по другому значку полосы (курсор над ней) — полоса остаётся, как подменю у Mac
        POINT c{};
        GetCursorPos(&c);
        if (trayMenu_.inPopup && trayPopup_.isOpen() && (trayMenu_.chosen || !PtInRect(&trayPopup_.contentRect(), c))) {
            TLOG("tray: bar closes with the icon menu%s", trayMenu_.chosen ? " (item chosen)" : "");
            trayPopup_.hide();
        }
        return;
    }
    using E = NativeMenus::Event;
    const E e = (E)event;
    if (token != trayMenu_.token) {
        if (e == E::Opened) nativeMenus_.cancel(token); // меню старого щелчка — уже не нужно
        return;
    }
    // Нашего меню не будет (программа показала своё как есть, открыла окно, промолчала): полосу дальше держит её
    // собственное меню на экране (TrayPopup::keepOpenFor); наше меню — держит до своего закрытия
    if (e != E::Opened && e != E::Silent && !trayMenu_.shown) trayPopup_.holdForMenu(false);
    switch (e) {
    case E::Opened: {
        std::vector<NativeMenuItem> items;
        if (!nativeMenus_.take(token, items)) return;
        menus_.closeAll(false);
        std::vector<MenuItem> menu = trayMenuItems(items, {}, token);
        if (menu.empty()) {
            nativeMenus_.cancel(token);
            if (!trayMenu_.shown) trayPopup_.holdForMenu(false);
            return;
        }
        TLOG("traymenu: app menu shown as ours (%zu items)", menu.size());
        openTrayMenu(std::move(menu));
        return;
    }
    case E::Closed:
        // Меню программы закрылось само (программа закрыла, Windows отменила) — наше тоже: его пункты уже ничего не сделают
        if (trayMenu_.shown && menus_.tracking()) menus_.closeAll(true);
        return;
    case E::Silent: {
        // Уже открыто другое меню (своё меню программы-оболочки, меню строки) — не мешаем
        if (!trayMenu_.right || menus_.tracking()) {
            if (!trayMenu_.shown) trayPopup_.holdForMenu(false);
            return;
        }
        // Правый щелчок, а программа не ответила ничем (значок программы, которая занята, закрылась без NIM_DELETE или
        // работает от администратора): своё меню — открыть её и убрать значок. Иначе значок было не убрать правым щелчком
        const TrayIcon* icon = trayHost_.find(trayMenu_.uid);
        if (!icon) {
            trayPopup_.holdForMenu(false);
            return;
        }
        TLOG("traymenu: the app showed no menu — our own");
        std::vector<MenuItem> items;
        MenuItem open;
        const std::wstring name = !icon->appName.empty() ? icon->appName : icon->tip;
        open.title = name.empty() ? lang::tr(L"Открыть") : lang::trf(L"Открыть «{0}»", {name});
        open.raw = true;
        const uint64_t uid = icon->uid;
        const POINT at{trayMenu_.icon.left + (trayMenu_.icon.right - trayMenu_.icon.left) / 2, trayMenu_.icon.bottom};
        open.action = [this, uid, at] {
            if (const TrayIcon* i = trayHost_.find(uid)) trayHost_.open(*i, at);
        };
        items.push_back(std::move(open));
        openTrayMenu(std::move(items));
        return;
    }
    case E::Foreign:
    case E::Responded:
        return;
    }
}

} // namespace tahoe
