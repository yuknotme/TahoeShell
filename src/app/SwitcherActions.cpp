// Переключатель программ (Alt+Tab ≈ Cmd+Tab, ui/AppSwitcher): клавиши из хука, программы и значки — из Dock, порядок —
// по тому, когда программа последний раз становилась активной
#include "app/App.h"
#include "core/Log.h"
#include "platform/DesktopShell.h"
#include "platform/InputHooks.h"
#include "platform/Launcher.h"

namespace tahoe {

std::vector<AppSwitcher::App> App::switcherApps(const MonitorInfo& monitor) {
    if (switcherTestApps_) return switcherTestApps_();
    std::vector<Dock::SwitcherApp> list = dock_.switcherApps(switcher_.squircleFor(monitor, dock_.switcherCount()));
    // Порядок недавнего использования: когда программа последний раз становилась активной при нас; остальные — по
    // z-порядку их верхнего окна
    std::unordered_map<HWND, int> z;
    int index = 0;
    for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) z.emplace(w, index++);
    struct Order {
        uint64_t at = 0;
        int z = INT_MAX;
        size_t i = 0;
    };
    std::vector<Order> order;
    for (size_t i = 0; i < list.size(); ++i) {
        Order o;
        o.i = i;
        for (HWND w : list[i].windows) {
            if (auto it = activeAt_.find(w); it != activeAt_.end()) o.at = std::max(o.at, it->second);
            if (auto it = z.find(w); it != z.end()) o.z = std::min(o.z, it->second);
        }
        if (list[i].finder) o.at = std::max(o.at, desktopAt_); // рабочий стол — это Finder
        order.push_back(o);
    }
    std::stable_sort(order.begin(), order.end(), [](const Order& a, const Order& b) { return a.at != b.at ? a.at > b.at : a.z < b.z; });
    std::vector<AppSwitcher::App> out;
    for (const Order& o : order) {
        Dock::SwitcherApp& s = list[o.i];
        AppSwitcher::App a;
        a.name = std::move(s.name);
        a.windows = std::move(s.windows);
        a.tile = std::move(s.tile);
        a.finder = s.finder;
        out.push_back(std::move(a));
    }
    return out;
}

void App::appSwitcherKey(WPARAM key) {
    using K = InputHooks::SwitcherKey;
    switch ((K)key) {
    case K::Next:
    case K::Prev: {
        const int dir = (K)key == K::Next ? 1 : -1;
        if (switcher_.choosing()) {
            switcher_.step(dir);
            break;
        }
        // На мониторе под курсором — как Spotlight
        POINT cur{};
        GetCursorPos(&cur);
        const HMONITOR hm = MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY);
        switcherMonitor_ = dockMonitor_;
        for (const MonitorInfo& m : monitors_)
            if (m.handle == hm) switcherMonitor_ = m;
        // Как ⌘Tab у Mac: открытые меню и панели закрываются
        menus_.closeAll(false);
        if (cc_.isOpen()) cc_.hide(false);
        if (stack_.isOpen()) stack_.hide(true);
        if (preview_.isOpen()) preview_.hide(false);
        if (trayPopup_.isOpen()) trayPopup_.hide();
        switcher_.begin(switcherApps(switcherMonitor_), switcherMonitor_, backdropFor(switcherMonitor_.handle), dir);
        if (const AppSwitcher::App* a = switcher_.selected())
            TLOG("switcher: %zu apps, selected '%s'", switcher_.apps().size(), narrow(a->name).c_str());
        break;
    }
    case K::Commit: switcher_.finish(true); break;
    case K::Cancel: switcher_.finish(false); break;
    case K::Quit:
        // ⌘Q у Mac: выбранная программа завершается (Finder — нет), её значок уходит из переключателя (refresh)
        if (const AppSwitcher::App* a = switcher_.selected(); a && !a->finder)
            for (HWND w : a->windows) closeWindow(w);
        break;
    case K::Hide:
        // ⌘H: выбранная программа скрывается (Dock::hideWindows)
        if (const AppSwitcher::App* a = switcher_.selected()) hideWindows(a->windows);
        break;
    case K::Windows: {
        // [M] ⌘Tab, ↓: переключатель закрывается, окна выбранной программы — «Показать все окна» (без окон — ничего)
        std::vector<HWND> windows;
        if (const AppSwitcher::App* a = switcher_.selected()) windows = a->windows;
        switcher_.finish(false);
        if (switcherTestApps_) {
            switcherLog_ += "windows " + std::to_string(windows.size()) + "\n";
            break;
        }
        if (!windows.empty()) showAppWindows(dockOn(switcherMonitor_.handle), windows);
        break;
    }
    }
}

void App::activateSwitcherApp(const AppSwitcher::App& app) {
    TLOG("switcher: open '%s' (%zu windows)", narrow(app.name).c_str(), app.windows.size());
    if (switcherTestApps_) {
        switcherLog_ += "activate " + narrow(app.name) + "\n";
        return;
    }
    // Как щелчок по значку в Dock: все окна программы вперёд (порядок между ними сохраняется), все свёрнуты — одно
    // возвращается
    if (!app.windows.empty()) {
        // [M] A3: все свёрнуты — как щелчок по значку Dock: последнее открытое окно
        if (std::all_of(app.windows.begin(), app.windows.end(), [](HWND w) { return IsIconic(w) != FALSE; })) {
            HWND newest = app.windows.front();
            for (HWND w : app.windows)
                if (tracker_.createdOrder(w) > tracker_.createdOrder(newest)) newest = w;
            activateWindow(newest);
            return;
        }
        activateWindows(app.windows);
        return;
    }
    // Finder без окон — рабочий стол (строка меню покажет Finder)
    if (app.finder) {
        const desk::Windows d = desk::findWindows();
        if (d.top) activateWindow(d.top);
    }
}

} // namespace tahoe
