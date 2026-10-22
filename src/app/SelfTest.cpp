// Самопроверка TahoeShell: сценарии «как от мыши и клавиатуры», но без настоящего курсора.
// На каждом шаге — снимки (Dock, строка меню, открытое меню) и проверки в selftest.log.
// Запуск: TahoeShell.exe --child --config <…> --shaders <…> --self-test <папка>

#include "app/App.h"
#include "core/Log.h"
#include "render/Snapshot.h"

namespace tahoe {

namespace {
constexpr UINT_PTR kTimerSelfTest = 4;
}

void App::startSelfTest() {
    CreateDirectoryW(opts_.selfTestDir.c_str(), nullptr);
    dock_.setTestMode(true);
    const std::wstring dir = opts_.selfTestDir + L"\\";
    auto shotNo = std::make_shared<int>(0);

    auto check = [this](bool ok, const std::string& what) {
        (ok ? testPass_ : testFail_)++;
        testLog_ += (ok ? "PASS  " : "FAIL  ") + what + "\n";
        TLOG("selftest: %s %s", ok ? "PASS" : "FAIL", what.c_str());
    };
    auto note = [this](const std::string& s) { testLog_ += "      " + s + "\n"; };
    // Снимки: d — Dock, b — строка меню, m — меню (уровень 0), s — подменю (уровень 1)
    auto shoot = [this, dir, shotNo](const std::wstring& name, const std::string& what) {
        wchar_t prefix[8];
        swprintf_s(prefix, L"%02d-", ++*shotNo);
        std::wstring base = dir + prefix + name;
        if (what.find('d') != std::string::npos) dock_.requestSnapshot(base + L"-dock.png", nullptr);
        if (what.find('b') != std::string::npos && !bars_.empty()) bars_.front()->requestSnapshot(base + L"-bar.png", nullptr);
        if (what.find('m') != std::string::npos) menus_.requestSnapshot(base + L"-menu.png", nullptr, 0);
        if (what.find('s') != std::string::npos) menus_.requestSnapshot(base + L"-submenu.png", nullptr, 1);
        requestFrame();
    };
    auto info = [this, note](const char* label) {
        auto t = dock_.testInfo();
        char buf[512];
        snprintf(buf, sizeof(buf), "%s: hover=%d '%s' tooltip='%s' tipA=%.2f magnify=%.2f platter=%.0fx%.0f at %.0f,%.0f", label,
                 t.hoverIndex, narrow(t.hoverName).c_str(), narrow(t.tooltip).c_str(), t.tooltipOpacity, t.magnify, t.platter.w,
                 t.platter.h, t.platter.x, t.platter.y);
        note(buf);
        return t;
    };

    auto& S = testSteps_;
    // 1. Покой: иконки загрузились, Dock не увеличен
    S.push_back({2500, [=]() mutable {
        auto t = info("rest");
        std::string names;
        for (auto& n : t.names) names += narrow(n) + " ";
        note("items: " + names);
        check(t.names.size() >= 3, "dock has items");
        check(t.magnify < 0.01f, "dock at rest is not magnified");
        check(t.platter.w > 100 && t.platter.h > 20, "platter has sane size");
        shoot(L"rest", "db");
    }});
    // 2. Наведение: увеличение и подпись над иконкой
    S.push_back({200, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, 0.25f); }});
    S.push_back({500, [=]() mutable {
        auto t = info("hover 25%");
        check(t.hoverIndex >= 0, "hover finds an item");
        check(t.magnify > 0.95f, "magnification reaches full");
        check(!t.tooltip.empty() && t.tooltip == t.hoverName, "tooltip shows hovered item name");
        check(t.tooltipOpacity > 0.9f, "tooltip faded in");
        shoot(L"hover-25", "d");
    }});
    S.push_back({100, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, 0.6f); }});
    S.push_back({300, [=]() mutable {
        auto t = info("hover 60%");
        check(t.tooltip == t.hoverName, "tooltip follows to new item");
        shoot(L"hover-60", "d");
    }});
    S.push_back({100, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, 0.985f); }});
    S.push_back({300, [=]() mutable {
        auto t = info("hover right edge");
        check(t.platter.right() <= (float)(dockMonitor_.rect.right - dockMonitor_.rect.left), "magnified dock stays on screen");
        shoot(L"hover-edge", "d");
    }});
    // 3. Уход курсора: всё возвращается в покой
    S.push_back({100, [=]() mutable { dock_.testMouse(WM_MOUSELEAVE, 0); }});
    S.push_back({800, [=]() mutable {
        auto t = info("after leave");
        check(t.magnify < 0.02f, "magnification collapses after leave");
        check(t.tooltipOpacity < 0.02f, "tooltip fades out after leave");
        shoot(L"after-leave", "d");
    }});
    // 4. Контекстное меню иконки — стеклянное, над иконкой
    S.push_back({100, [=]() mutable { dock_.testMouse(WM_RBUTTONUP, 0.08f); }});
    S.push_back({450, [=]() mutable {
        check(menus_.depth() == 1, "dock context menu opens");
        if (auto* p = menus_.panelAt(0)) {
            RECT c = p->contentRect();
            auto t = dock_.testInfo();
            check(c.bottom <= dockMonitor_.rect.bottom - (LONG)t.platter.h, "dock menu is above the dock");
        }
        shoot(L"dock-menu", "dm");
    }});
    S.push_back({100, [=]() mutable { menus_.testKey(VK_ESCAPE); }});
    S.push_back({400, [=]() mutable { check(menus_.depth() == 0, "Esc closes dock menu"); }});
    // 4б. Перетаскивание: иконка на новое место, Finder не выбрасывается, выброшенная — исчезает
    auto fracOf = [this](int i) {
        auto t = dock_.testInfo();
        if (i < 0 || i >= (int)t.icons.size() || t.platter.w <= 0) return 0.5f;
        return (t.icons[i].cx() - t.platter.x) / t.platter.w;
    };
    auto names = std::make_shared<std::vector<std::wstring>>();
    S.push_back({200, [=]() mutable {
        *names = dock_.testInfo().names;
        dock_.testMouse(WM_LBUTTONDOWN, fracOf(2));
    }});
    S.push_back({60, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, fracOf(2) + 0.03f); }});
    S.push_back({60, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, fracOf(2) + 0.12f); }});
    S.push_back({200, [=]() mutable {
        auto t = info("dragging");
        check(t.dragging == (*names)[2], "drag starts after small move");
        shoot(L"dragging", "d");
        dock_.testMouse(WM_MOUSEMOVE, 0.32f);
    }});
    S.push_back({300, [=]() mutable { dock_.testMouse(WM_LBUTTONUP, 0.32f); }});
    S.push_back({500, [=]() mutable {
        auto t = info("after reorder");
        std::wstring moved = (*names)[2];
        int pos = -1;
        for (size_t k = 0; k < t.names.size(); ++k)
            if (t.names[k] == moved) pos = (int)k;
        check(pos >= 0 && pos != 2, "dragged icon lands at a new place");
        check(t.dragging.empty(), "drag ends on mouse up");
        shoot(L"after-reorder", "d");
        *names = t.names;
        dock_.testMouse(WM_LBUTTONDOWN, fracOf(0)); // Finder
    }});
    S.push_back({60, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, fracOf(0), 40); }});
    S.push_back({60, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, fracOf(0), 160); }});
    S.push_back({250, [=]() mutable { dock_.testMouse(WM_LBUTTONUP, fracOf(0), 160); }});
    S.push_back({500, [=]() mutable {
        auto t = info("finder dragged out");
        check(!t.names.empty() && t.names[0] == (*names)[0], "Finder cannot be removed from Dock");
        *names = t.names;
        dock_.testMouse(WM_LBUTTONDOWN, fracOf(4));
    }});
    S.push_back({60, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, fracOf(4), 40); }});
    S.push_back({60, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, fracOf(4), 160); }});
    S.push_back({250, [=]() mutable {
        shoot(L"drag-out", "d");
        dock_.testMouse(WM_LBUTTONUP, fracOf(4), 160);
    }});
    S.push_back({700, [=]() mutable {
        auto t = info("after drag out");
        std::wstring gone = (*names)[4];
        int pos = -1;
        for (size_t k = 0; k < t.names.size(); ++k)
            if (t.names[k] == gone) pos = (int)k;
        check(pos != 4, "icon dragged out leaves its place (removed or moved to running apps)");
        note("dragged out: " + narrow(gone) + (pos < 0 ? " -> removed" : " -> stays as running app"));
    }});
    // 4в. Автоскрытие
    S.push_back({100, [=]() mutable {
        cfg_.setAutohideForTest(true);
        dock_.applyConfig();
        dock_.testMouse(WM_MOUSELEAVE, 0);
    }});
    S.push_back({1400, [=]() mutable {
        auto t = info("autohide on");
        check(t.hide > 0.95f, "dock hides when cursor is away");
        shoot(L"autohide-hidden", "d");
        dock_.testEdge(true);
    }});
    S.push_back({1300, [=]() mutable {
        auto t = info("edge touched");
        check(t.hide < 0.05f, "dock appears after holding cursor at the edge");
        shoot(L"autohide-shown", "d");
        dock_.testEdge(false);
        dock_.testMouse(WM_MOUSELEAVE, 0);
    }});
    S.push_back({1400, [=]() mutable {
        check(dock_.testInfo().hide > 0.95f, "dock hides again after leaving");
        cfg_.setAutohideForTest(false);
        dock_.applyConfig();
    }});
    S.push_back({900, [=]() mutable { check(dock_.testInfo().hide < 0.05f, "dock returns when autohide is off"); }});

    // 4г. Пункт управления и индикатор громкости (громкость/яркость/тему не трогаем)
    S.push_back({200, [=]() mutable {
        if (!bars_.empty()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({800, [=]() mutable {
        check(cc_.isOpen(), "Control Center opens from menu bar icon");
        cc_.requestSnapshot(dir + L"cc.png", nullptr);
        if (!bars_.empty()) bars_.front()->requestSnapshot(dir + L"cc-bar.png", nullptr);
        requestFrame();
    }});
    // Свечение изнутри: под курсором и при нажатии (отпускаем мимо модулей — ничего не включается)
    S.push_back({100, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        cc_.testMouse(WM_MOUSEMOVE, c.cell * 1.3f, c.cell * 0.45f);
    }});
    S.push_back({450, [=]() mutable {
        check(cc_.testHoverGlow() > 0.5f, "module under the pointer glows");
        cc_.requestSnapshot(dir + L"cc-hover.png", nullptr);
        requestFrame();
    }});
    // Ползунок под курсором: ручка у конца заливки и «›» у заголовка
    S.push_back({100, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        cc_.testMouse(WM_MOUSEMOVE, c.cell * 2.0f, 4 * (c.cell + c.gap) + c.cell * 0.3f);
    }});
    S.push_back({450, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-hover-slider.png", nullptr);
        requestFrame();
    }});
    // Зажатый ползунок: таблетка становится стеклянным прямоугольником, плитка не «вдавливается» [M]
    // (в режиме самопроверки яркость и громкость системы не трогаются)
    S.push_back({100, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        const float x = c.cell * 2.0f, y = 4 * (c.cell + c.gap) + c.trackY;
        cc_.testMouse(WM_MOUSEMOVE, x, y);
        cc_.testMouse(WM_LBUTTONDOWN, x, y);
    }});
    S.push_back({300, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-press-slider.png", nullptr);
        requestFrame();
    }});
    S.push_back({100, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        cc_.testMouse(WM_LBUTTONUP, c.cell * 2.0f, 4 * (c.cell + c.gap) + c.trackY);
    }});
    S.push_back({350, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-release-slider.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        const float x = 2 * (c.cell + c.gap) + c.cell * 0.5f, y = 2 * (c.cell + c.gap) + c.cell * 0.5f;
        cc_.testMouse(WM_MOUSEMOVE, x, y);
        cc_.testMouse(WM_LBUTTONDOWN, x, y);
    }});
    S.push_back({220, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-press.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        cc_.testMouse(WM_LBUTTONUP, -40, -40);
        cc_.testMouse(WM_MOUSELEAVE, -40, -40);
    }});
    S.push_back({900, [=]() mutable { check(cc_.testHoverGlow() < 0.05f, "glow fades after the pointer leaves"); }});
    // Подробные панели (только смотрим — ничего не переключаем)
    for (auto [id, name] : {std::pair{ControlCenter::Id::WiFi, L"wifi"}, std::pair{ControlCenter::Id::Sound, L"sound"},
                            std::pair{ControlCenter::Id::Display, L"display"}, std::pair{ControlCenter::Id::Bluetooth, L"bluetooth"}}) {
        S.push_back({150, [=]() mutable { cc_.testOpenDetail(id); }});
        S.push_back({1500, [=]() mutable {
            check(cc_.detailOpen(), "Control Center detail opens: " + narrow(name));
            cc_.requestSnapshot(dir + L"cc-detail-" + name + L".png", nullptr);
            requestFrame();
        }});
        S.push_back({200, [=]() mutable { cc_.testOpenDetail(ControlCenter::Id::None); }});
        S.push_back({600, [=]() mutable { check(!cc_.detailOpen(), "detail closes back to grid: " + narrow(name)); }});
    }
    // Подскок значка на конце ползунка [M]: ручку дотягиваем до правого края и снимаем через ~0.23 с (пик)
    S.push_back({200, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        const float x = c.cell * 2.0f, y = 4 * (c.cell + c.gap) + c.trackY;
        cc_.testMouse(WM_MOUSEMOVE, x, y);
        cc_.testMouse(WM_LBUTTONDOWN, x, y);
    }});
    S.push_back({120, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        cc_.testMouse(WM_MOUSEMOVE, 4 * (c.cell + c.gap) - 10, 4 * (c.cell + c.gap) + c.trackY);
    }});
    S.push_back({230, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-slider-end.png", nullptr);
        requestFrame();
    }});
    S.push_back({150, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        cc_.testMouse(WM_LBUTTONUP, 4 * (c.cell + c.gap) - 10, 4 * (c.cell + c.gap) + c.trackY);
        cc_.testMouse(WM_MOUSELEAVE, -40, -40);
    }});
    // Ползунок подробной панели: таблетка под курсором, стекло при зажатии [M]
    S.push_back({300, [=]() mutable { cc_.testOpenDetail(ControlCenter::Id::Display); }});
    S.push_back({900, [=]() mutable { cc_.testDetailSlider(WM_MOUSEMOVE, 0.6f); }});
    S.push_back({300, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-detail-slider-hover.png", nullptr);
        requestFrame();
    }});
    S.push_back({100, [=]() mutable { cc_.testDetailSlider(WM_LBUTTONDOWN, 0.6f); }});
    S.push_back({300, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-detail-slider-press.png", nullptr);
        requestFrame();
    }});
    S.push_back({100, [=]() mutable { cc_.testDetailSlider(WM_LBUTTONUP, 0.6f); }});
    // Значок Пункта управления из подробной панели возвращает к сетке, а не закрывает [M]
    S.push_back({300, [=]() mutable {
        check(cc_.detailOpen(), "detail is open before pressing the Control Center icon");
        if (!bars_.empty()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({90, [=]() mutable { // середина возврата: панель сжимается, плитка-источник уже с содержимым
        cc_.requestSnapshot(dir + L"cc-back-mid.png", nullptr);
        requestFrame();
    }});
    S.push_back({700, [=]() mutable {
        check(cc_.isOpen() && !cc_.detailOpen(), "Control Center icon returns from detail to grid");
        cc_.requestSnapshot(dir + L"cc-back.png", nullptr);
        requestFrame();
    }});
    // Свой набор модулей (без записи в user.json): раскладываются только они, панель становится ниже
    S.push_back({300, [=]() mutable {
        const SIZE full = cc_.sizePt();
        cc_.testSetModules(std::vector<std::string>{"wifi", "bluetooth", "focus", "sound"});
        check(cc_.testModuleCount() == 4, "Control Center lays out only the chosen modules");
        check(cc_.sizePt().cy < full.cy, "Control Center gets shorter without hidden modules");
        if (!bars_.empty() && cc_.isOpen()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({500, [=]() mutable {
        if (!bars_.empty() && !cc_.isOpen()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({800, [=]() mutable {
        check(cc_.isOpen(), "Control Center opens with a custom set of modules");
        cc_.requestSnapshot(dir + L"cc-custom.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        cc_.testSetModules(std::nullopt);
        if (!bars_.empty() && cc_.isOpen()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({400, [=]() mutable {
        // Настоящий щелчок мышью мог уже закрыть панель (клик мимо) — тогда сначала открываем снова
        if (!bars_.empty() && !cc_.isOpen()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({400, [=]() mutable {
        if (!bars_.empty()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({500, [=]() mutable {
        check(!cc_.isOpen(), "Control Center closes on second click");
        showVolumeHud();
    }});
    S.push_back({500, [=]() mutable {
        check(hud_.isOpen(), "volume HUD shows");
        hud_.requestSnapshot(dir + L"hud.png", nullptr);
        requestFrame();
    }});
    S.push_back({2000, [=]() mutable { check(!hud_.isOpen(), "volume HUD hides by itself"); }});

    // 4г+. Полоса скрытых значков: наше окно трея — первое, шеврон, подсказка, закрепление (только в памяти —
    // user.json не трогаем). Клики по значкам не проверяем: они ушли бы настоящим программам пользователя
    S.push_back({200, [=]() mutable {
        trayCheck();
        check(!trayHost_.ensureFirst(), "our tray window is the one apps send their icons to");
        if (!bars_.empty()) toggleTrayPopup(bars_.front().get());
    }});
    S.push_back({900, [=]() mutable {
        check(trayPopup_.isOpen(), "chevron opens the hidden icons bar");
        int pinned = 0, hidden = 0;
        for (const TrayIcon& i : trayHost_.icons())
            if (i.shown()) ++(trayPins_.isPinned(i) ? pinned : hidden);
        note("tray icons: pinned " + std::to_string(pinned) + ", hidden " + std::to_string(hidden));
        for (const TrayIcon& i : trayHost_.icons())
            note("  " + narrow(i.key.substr(i.key.find_last_of(L'\\') + 1)) + "  '" + narrow(i.tip.substr(0, i.tip.find_first_of(L"\r\n"))) +
                 "'" + (i.hidden ? "  hidden-by-app" : "") + (!i.icon ? "  no-image" : i.standIn ? "  image-from-windows" : "") +
                 (trayPins_.isPinned(i) ? "  PINNED" : ""));
        check(trayPopup_.count() == hidden, "the bar shows exactly the hidden icons");
        trayPopup_.requestSnapshot(dir + L"tray-popup.png", nullptr);
        float x = 0, y = 0;
        if (trayPopup_.testCellCenter(0, x, y)) trayPopup_.testMouse(WM_MOUSEMOVE, x, y);
        requestFrame();
    }});
    S.push_back({1100, [=]() mutable {
        if (trayPopup_.count() > 0) {
            check(trayPopup_.testTooltipShown(), "hovering an icon shows its tooltip");
            trayPopup_.requestSnapshot(dir + L"tray-popup-tip.png", nullptr);
        }
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        // Ctrl+клик закрепляет: клавишу Ctrl самопроверке не нажать — вызываем то же действие напрямую
        if (trayPopup_.count() == 0) {
            note("tray: no hidden icons, pin check skipped");
            return;
        }
        const uint64_t uid = trayPopup_.testCellUid(0);
        const TrayIcon* icon = trayHost_.find(uid);
        if (!icon || !trayPopup_.onPin) return;
        const int before = trayPopup_.count();
        trayPopup_.onPin(*icon);
        check(trayPopup_.count() == before - 1, "Ctrl+click moves the icon into the menu bar");
        if (const TrayIcon* i = trayHost_.find(uid)) {
            trayPins_.setPinned(*i, false);
            trayLayoutChanged();
        }
        check(trayPopup_.count() == before, "unpinning puts it back into the bar");
    }});
    // Клик по значку трея доходит до программы: пробуем на значке самого TahoeShell (его меню), не трогая чужие
    S.push_back({300, [=]() mutable {
        for (int i = 0; i < trayPopup_.count(); ++i) {
            const TrayIcon* icon = trayHost_.find(trayPopup_.testCellUid(i));
            if (!icon || icon->pid != GetCurrentProcessId()) continue;
            float x = 0, y = 0;
            trayPopup_.testCellCenter(i, x, y);
            trayPopup_.testMouse(WM_LBUTTONDOWN, x, y);
            trayPopup_.testMouse(WM_LBUTTONUP, x, y);
            return;
        }
        note("tray: TahoeShell's own icon is not in the bar, click check skipped");
    }});
    S.push_back({500, [=]() mutable {
        bool ours = false;
        for (int i = 0; i < trayPopup_.count(); ++i)
            if (const TrayIcon* icon = trayHost_.find(trayPopup_.testCellUid(i)); icon && icon->pid == GetCurrentProcessId()) ours = true;
        if (ours) check(menus_.tracking(), "clicking a tray icon in the bar reaches its program (TahoeShell's menu opens)");
        menus_.closeAll(false);
    }});
    S.push_back({200, [=]() mutable {
        if (!bars_.empty()) toggleTrayPopup(bars_.front().get());
    }});
    S.push_back({600, [=]() mutable { check(!trayPopup_.isOpen(), "the bar closes on second chevron click"); }});

    // 4в+. Меню Dock: правый клик по разделителю
    S.push_back({200, [=]() mutable {
        auto t = dock_.testInfo();
        for (size_t k = 0; k < t.names.size(); ++k)
            if (t.names[k] == L"|") dock_.testMouse(WM_RBUTTONUP, (t.icons[k].cx() - t.platter.x) / t.platter.w);
    }});
    S.push_back({500, [=]() mutable {
        check(menus_.tracking(), "right click on the separator opens the Dock menu");
        shoot(L"dock-settings-menu", "m");
    }});
    S.push_back({300, [=]() mutable { menus_.closeAll(false); }});

    // 4г+. Сворачивание окна «в Dock»: своё тестовое окно → миниатюра справа → развернуть → миниатюра исчезла
    S.push_back({200, [=]() mutable {
        static bool registered = false;
        HINSTANCE inst = GetModuleHandleW(nullptr);
        if (!registered) {
            WNDCLASSEXW wc{sizeof(wc)};
            wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT {
                if (m == WM_PAINT) {
                    PAINTSTRUCT ps;
                    HDC dc = BeginPaint(h, &ps);
                    RECT rc;
                    GetClientRect(h, &rc);
                    HBRUSH b = CreateSolidBrush(RGB(70, 130, 220));
                    FillRect(dc, &rc, b);
                    DeleteObject(b);
                    InflateRect(&rc, -40, -40);
                    b = CreateSolidBrush(RGB(250, 250, 250));
                    FillRect(dc, &rc, b);
                    DeleteObject(b);
                    EndPaint(h, &ps);
                    return 0;
                }
                return DefWindowProcW(h, m, w, l);
            };
            wc.hInstance = inst;
            wc.lpszClassName = L"TahoeShell.TestWindow";
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            RegisterClassExW(&wc);
            registered = true;
        }
        // Окно частично под Dock: стекло должно показать его сквозь себя (составной фон)
        const RECT& mr = dockMonitor_.rect;
        testWindow_ = CreateWindowExW(0, L"TahoeShell.TestWindow", L"Тестовое окно TahoeShell", WS_OVERLAPPEDWINDOW,
                                      (mr.left + mr.right) / 2 - 420, mr.bottom - 330, 640, 420, nullptr, nullptr, inst, nullptr);
        ShowWindow(testWindow_, SW_SHOW);
        UpdateWindow(testWindow_);
    }});
    // Миниатюры уже свёрнутых окон пользователя — точка отсчёта (проверяем, что добавилась ровно одна и ушла)
    auto baseThumbs = std::make_shared<int>(0);
    S.push_back({900, [=]() mutable {
        *baseThumbs = dock_.testInfo().windowItems;
        note("window thumbnails before minimizing: " + std::to_string(*baseThumbs));
        shoot(L"window-under-dock", "d");
    }});
    S.push_back({400, [=]() mutable {
        cfg_.setMinimizeForTest();
        ShowWindow(testWindow_, SW_MINIMIZE);
    }});
    // С --backdrop кадров экрана нет: картинка окна — только из его захвата, а первый кадр к этому мигу может ещё
    // не прийти. Тогда нет ни «джинна», ни миниатюры — это не ошибка, Dock проверяем в обычном прогоне
    const bool noScreen = Backdrop::wallpaperOverridden();
    S.push_back({150, [=]() mutable {
        if (noScreen) note("genie: skipped with --backdrop (no screen frames)");
        else check(dock_.testInfo().genie, "genie effect plays while the window minimizes");
        saveScreenPng(dev_, dockMonitor_.rect, dir + L"genie-150ms-screen.png");
    }});
    S.push_back({150, [=]() mutable { saveScreenPng(dev_, dockMonitor_.rect, dir + L"genie-300ms-screen.png"); }});
    S.push_back({1050, [=]() mutable {
        auto t = dock_.testInfo();
        check(!t.genie, "genie effect finishes");
        if (noScreen) note("minimized thumbnail: skipped with --backdrop");
        else check(t.windowItems == *baseThumbs + 1, "minimized window appears in the Dock as a thumbnail");
        check(IsIconic(testWindow_) != FALSE, "test window is minimized");
        shoot(L"minimized", "d");
    }});
    S.push_back({400, [=]() mutable { ShowWindow(testWindow_, SW_RESTORE); }});
    S.push_back({1200, [=]() mutable {
        check(dock_.testInfo().windowItems == *baseThumbs, "restoring the window removes the thumbnail");
        DestroyWindow(testWindow_);
        testWindow_ = nullptr;
    }});
    // Окно уничтожено, пока его захватывают: закрытие захвата (вызов в систему, который у такого окна может не
    // вернуться) не должно останавливать поток окон — раньше на этом месте самопроверка зависала навсегда
    auto destroyedAt = std::make_shared<ULONGLONG>(0);
    S.push_back({300, [=]() mutable {
        const RECT& mr = dockMonitor_.rect;
        testWindow_ = CreateWindowExW(0, L"TahoeShell.TestWindow", L"Тестовое окно TahoeShell", WS_OVERLAPPEDWINDOW,
                                      (mr.left + mr.right) / 2 - 320, mr.top + 200, 640, 420, nullptr, nullptr, GetModuleHandleW(nullptr),
                                      nullptr);
        ShowWindow(testWindow_, SW_SHOWNOACTIVATE);
        captures_.want(testWindow_, 0);
    }});
    S.push_back({900, [=]() mutable {
        check(captures_.get(testWindow_) != nullptr, "test window is being captured");
        DestroyWindow(testWindow_);
        testWindow_ = nullptr;
        *destroyedAt = GetTickCount64();
    }});
    S.push_back({300, [=]() mutable {
        check(GetTickCount64() - *destroyedAt < 2500, "destroying a captured window does not block the UI thread");
    }});

    // 4д. Стопка «Загрузки»
    S.push_back({100, [=]() mutable {
        auto t = dock_.testInfo();
        int idx = -1;
        for (size_t k = 0; k < t.names.size(); ++k)
            if (t.names[k] == L"Загрузки") idx = (int)k;
        check(idx >= 0, "Downloads stack is in the Dock");
        if (idx >= 0) {
            dock_.testMouse(WM_LBUTTONDOWN, (t.icons[idx].cx() - t.platter.x) / t.platter.w);
            dock_.testMouse(WM_LBUTTONUP, (t.icons[idx].cx() - t.platter.x) / t.platter.w);
        }
    }});
    S.push_back({1200, [=]() mutable {
        check(stack_.isOpen(), "clicking the stack opens the grid");
        note("stack items: " + std::to_string(stack_.itemCount()));
        stack_.requestSnapshot(dir + L"stack.png", nullptr);
        requestFrame();
    }});
    S.push_back({400, [=]() mutable { stack_.hide(); }});

    // 4е. Окно настроек: каждый раздел, «назад», поиск (ничего не переключаем — user.json не трогаем)
    S.push_back({150, [=]() mutable { showSettings(); }});
    for (int pane = 0; pane < 6; ++pane) {
        S.push_back({450, [=]() mutable {
            check(settings_.isOpen(), "settings window is open (pane " + std::to_string(pane) + ")");
            settings_.testSelectPane(pane);
        }});
        S.push_back({250, [=]() mutable {
            settings_.requestSnapshot(dir + L"settings-" + std::to_wstring(pane) + L".png", nullptr);
            requestFrame();
        }});
    }
    // Светофор: значки × − ⤢ при наведении; кнопка выбора открывает меню (пункт не выбираем)
    S.push_back({200, [=]() mutable {
        const auto& st = cfg_.theme().settings;
        settings_.testMouse(WM_MOUSEMOVE, st.inset + st.trafficInset, st.inset + st.trafficInset);
    }});
    S.push_back({250, [=]() mutable {
        settings_.requestSnapshot(dir + L"settings-traffic-hover.png", nullptr);
        requestFrame();
    }});
    S.push_back({250, [=]() mutable {
        settings_.testMouse(WM_MOUSELEAVE, -1, -1);
        settings_.testSelectPane(0);
        check(settings_.testOpenPopup(L"Убирать в Dock с эффектом"), "settings has the minimize-effect popup");
    }});
    S.push_back({400, [=]() mutable {
        check(menus_.depth() == 1, "settings popup button opens a menu");
        menus_.requestSnapshot(dir + L"settings-popup-menu.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        menus_.closeAll(false);
        settings_.testSelectPane(4); // дальше «назад» должен вернуть в «Основные»
        settings_.testSelectPane(5);
    }});
    S.push_back({200, [=]() mutable {
        check(settings_.paneCount() == 6, "settings has 6 panes");
        check(settings_.testCanGoBack(), "settings: back is available after switching panes");
        settings_.testGoBack();
        check(settings_.currentPane() == SettingsWindow::PaneId::General, "settings: back returns to the previous pane");
        // Щелчок в поле поиска: фокус уходит в поле, выделение раздела становится «неактивным» (серым)
        const auto& st = cfg_.theme().settings;
        const float sx = st.inset + st.sidebarWidth * 0.5f, sy = st.inset + st.searchTop + st.searchHeight * 0.5f;
        settings_.testMouse(WM_LBUTTONDOWN, sx, sy);
        settings_.testMouse(WM_LBUTTONUP, sx, sy);
        const int n = settings_.testSearch(L"dock");
        check(n >= 1 && n < settings_.paneCount(), "settings search filters the sidebar (" + std::to_string(n) + " panes)");
        check(settings_.currentPane() == SettingsWindow::PaneId::Dock, "settings search selects a matching pane");
    }});
    S.push_back({250, [=]() mutable {
        settings_.requestSnapshot(dir + L"settings-search.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        check(settings_.testSearch(L"") == settings_.paneCount(), "clearing the settings search shows every pane");
        settings_.hide(false);
        // «Изменить настройки» в Пункте управления открывает настройки на разделе «Пункт управления»
        showSettings(SettingsWindow::PaneId::ControlCenter);
    }});
    S.push_back({450, [=]() mutable {
        check(settings_.isOpen() && settings_.currentPane() == SettingsWindow::PaneId::ControlCenter,
              "settings open on the Control Center pane");
        settings_.hide(false);
    }});

    // 4ж. Элементы управления: все элементы в Пункте управления, галерея «Изменить элементы управления», режим правки
    // (добавить, убрать, перетащить из галереи), элемент в строке меню. Всё — только в памяти (user.json не трогаем)
    S.push_back({200, [=]() mutable {
        std::vector<ModuleSlot> all;
        for (const ControlInfo& c : controlCatalog()) all.push_back(ModuleSlot{c.key, sizeKey(c.gallerySize)});
        cc_.testSetModules(std::optional<std::vector<ModuleSlot>>(all));
        if (!bars_.empty() && !cc_.isOpen()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({800, [=]() mutable {
        check(cc_.isOpen() && cc_.testModuleCount() == (int)controlCatalog().size(), "Control Center lays out every control");
        cc_.requestSnapshot(dir + L"cc-all.png", nullptr);
        requestFrame();
    }});
    S.push_back({400, [=]() mutable {
        // Кнопки — квадратами 2×2 и плитками 2×1
        std::vector<ModuleSlot> big;
        for (const char* k : {"lockScreen", "screenSaver", "quickNote", "tileLeftRight", "recordScreen", "printCenter"})
            big.push_back(ModuleSlot{k, "large"});
        for (const char* k : {"alarm", "voiceMemos", "magnifier", "liveCaptions", "battery", "autohideDock"}) big.push_back(ModuleSlot{k, "medium"});
        for (const char* k : {"wifi", "bluetooth", "focus", "battery", "appearance"}) big.push_back(ModuleSlot{k, "small"});
        big.push_back(ModuleSlot{"sound", "medium"});
        big.push_back(ModuleSlot{"display", "medium"});
        cc_.testSetModules(std::optional<std::vector<ModuleSlot>>(big));
    }});
    S.push_back({500, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-sizes.png", nullptr);
        requestFrame();
    }});
    // Каждый элемент в каждом своём размере — снимки для проверки вида (cc-size-<размер>-<n>.png)
    for (ControlSize size : {ControlSize::Small, ControlSize::Medium, ControlSize::Large}) {
        std::vector<std::string> keys;
        for (const ControlInfo& ci : controlCatalog())
            if (sizeAllowed(ci, size)) keys.push_back(ci.key);
        const size_t per = size == ControlSize::Small ? 16 : size == ControlSize::Medium ? 12 : 8;
        for (size_t start = 0, n = 1; start < keys.size(); start += per, ++n) {
            std::vector<ModuleSlot> group;
            for (size_t i = start; i < std::min(keys.size(), start + per); ++i) group.push_back(ModuleSlot{keys[i], sizeKey(size)});
            const std::wstring name = dir + L"cc-size-" + widen(sizeKey(size)) + L"-" + std::to_wstring(n) + L".png";
            S.push_back({250, [=]() mutable { cc_.testSetModules(std::optional<std::vector<ModuleSlot>>(group)); }});
            S.push_back({400, [=]() mutable {
                cc_.requestSnapshot(name, nullptr);
                requestFrame();
            }});
        }
    }
    S.push_back({300, [=]() mutable {
        cc_.testSetModules(std::nullopt);
        startEditingControls();
    }});
    S.push_back({100, [=]() mutable {
        // Сравнение с кадрами Mac (--backdrop): окно галереи — ровно там же, где на Mac пользователя (592, 46)
        if (!opts_.backdropImage.empty() && gallery_.isOpen()) {
            const RECT cr = gallery_.contentRect();
            gallery_.moveBy(592 - cr.left, 46 - cr.top);
        }
        // [M] rec15/16: окно галереи не двигается — тянуть за пустое место бесполезно
        const RECT before = gallery_.testRect();
        gallery_.testMouse(WM_LBUTTONDOWN, 400, 860);
        gallery_.testMouse(WM_MOUSEMOVE, 300, 700);
        gallery_.testMouse(WM_LBUTTONUP, 300, 700);
        const RECT after = gallery_.testRect();
        check(EqualRect(&before, &after) != FALSE, "the gallery window stays put when dragged by empty space");
    }});
    S.push_back({400, [=]() mutable {
        check(gallery_.isOpen(), "«Edit Controls» opens the gallery window");
        check(cc_.isOpen() && cc_.editing(), "Control Center switches to edit mode");
        note("gallery: " + std::to_string(gallery_.testSectionCount()) + " sections, " + std::to_string(gallery_.testItemCount()) + " items");
        check(gallery_.testSectionCount() >= 15, "gallery lists the suggestions and every category");
        gallery_.requestSnapshot(dir + L"gallery.png", nullptr);
        cc_.requestSnapshot(dir + L"cc-edit-badges.png", nullptr);
        requestFrame();
    }});
    S.push_back({1100, [=]() mutable {
        check(cc_.editDim() > 0.05f, "edit mode dims the screen behind the panels");
        cc_.requestSnapshot(dir + L"cc-edit.png", nullptr);
        saveScreenPng(dev_, bars_.empty() ? dockMonitor_.rect : bars_.front()->monitor().rect, dir + L"edit-screen.png");
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        const int n = gallery_.testSearch(L"окна");
        check(n >= 3 && n < gallery_.testItemCount() + 100, "gallery search filters controls (" + std::to_string(n) + " for «окна»)");
        gallery_.requestSnapshot(dir + L"gallery-search.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        check(gallery_.testSearch(L"zzzz") == 0, "gallery search with no matches is empty");
        gallery_.testSearch(L"");
        int desktop = 0;
        for (size_t i = 0; i < controlCategories().size(); ++i)
            if (std::string_view(controlCategories()[i].key) == "desktop") desktop = (int)i;
        gallery_.testSelectCategory(desktop);
    }});
    S.push_back({300, [=]() mutable {
        check(gallery_.testSectionCount() == 1, "choosing a category shows only its controls");
        gallery_.requestSnapshot(dir + L"gallery-category.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        gallery_.testSelectCategory(-1);
        gallery_.testWheel(-WHEEL_DELTA * 3); // три щелчка колеса к себе
        check(gallery_.testScrollTarget() > 1 && gallery_.testScrollShown() < gallery_.testScrollTarget() - 1,
              "wheel scrolling in the gallery is animated, not a jump");
    }});
    S.push_back({700, [=]() mutable {
        check(std::abs(gallery_.testScrollShown() - gallery_.testScrollTarget()) < 1, "smooth scrolling comes to rest at the target");
        gallery_.testScroll(700);
    }});
    S.push_back({300, [=]() mutable {
        gallery_.requestSnapshot(dir + L"gallery-scrolled.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        gallery_.testScroll(-2000);
        float x = 0, y = 0;
        if (gallery_.testItemCenter(ControlId::Battery, x, y)) gallery_.testMouse(WM_MOUSEMOVE, x, y);
    }});
    S.push_back({500, [=]() mutable {
        gallery_.requestSnapshot(dir + L"gallery-hover.png", nullptr);
        requestFrame();
    }});
    auto before = std::make_shared<int>(0);
    S.push_back({200, [=]() mutable {
        *before = cc_.testModuleCount();
        check(!cc_.contains(ControlId::Battery), "battery is not in Control Center yet");
        cc_.addControl(ControlId::Battery, ControlSize::Medium);
    }});
    S.push_back({500, [=]() mutable {
        check(cc_.contains(ControlId::Battery) && cc_.testModuleCount() == *before + 1, "«Add to Control Center» puts the control in");
        cc_.requestSnapshot(dir + L"cc-edit-added.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable { check(cc_.testRemoveBadge(ControlId::Battery), "battery has a remove badge"); }});
    S.push_back({500, [=]() mutable {
        check(!cc_.contains(ControlId::Battery) && cc_.testModuleCount() == *before, "the «−» badge removes the control");
        // Перетаскивание из галереи: «Заблокировать экран» — в пустую ячейку внизу Пункта управления
        const RECT cr = cc_.contentRect();
        const float s = cc_.scale();
        const auto& c = cfg_.theme().controlCenter;
        const int rows = (int)std::round((cr.bottom - cr.top) / s / (c.cell + c.gap));
        const POINT drop{cr.left + (LONG)std::round((c.cell * 0.5f) * s), cr.top + (LONG)std::round(((rows - 1) * (c.cell + c.gap) + c.cell * 0.5f) * s)};
        galleryDrag(ControlGallery::Drag::Begin, ControlId::LockScreen, ControlSize::Small, POINT{drop.x - 300, drop.y});
        galleryDrag(ControlGallery::Drag::Move, ControlId::LockScreen, ControlSize::Small, drop);
    }});
    S.push_back({300, [=]() mutable {
        check(ghost_.isOpen(), "the dragged control follows the pointer");
        cc_.requestSnapshot(dir + L"cc-edit-drop-target.png", nullptr);
        saveScreenPng(dev_, bars_.empty() ? dockMonitor_.rect : bars_.front()->monitor().rect, dir + L"edit-drag-screen.png");
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        const RECT cr = cc_.contentRect();
        const float s = cc_.scale();
        const auto& c = cfg_.theme().controlCenter;
        const int rows = (int)std::round((cr.bottom - cr.top) / s / (c.cell + c.gap));
        galleryDrag(ControlGallery::Drag::Drop, ControlId::LockScreen, ControlSize::Small,
                    POINT{cr.left + (LONG)std::round((c.cell * 0.5f) * s), cr.top + (LONG)std::round(((rows - 1) * (c.cell + c.gap) + c.cell * 0.5f) * s)});
    }});
    S.push_back({500, [=]() mutable {
        check(cc_.contains(ControlId::LockScreen), "dropping a control from the gallery puts it in Control Center");
        cc_.testRemoveBadge(ControlId::LockScreen);
    }});
    // Перестановка в самом Пункте управления: «Калькулятор» тянут мышью в пустую ячейку (ряд 6, колонка 3)
    S.push_back({400, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        float x = 0, y = 0;
        check(cc_.testModuleCenter(ControlId::Calculator, x, y), "calculator is in Control Center");
        const float tx = (c.cell + c.gap) * 3 + c.cell * 0.5f, ty = (c.cell + c.gap) * 6 + c.cell * 0.5f;
        cc_.testMouse(WM_LBUTTONDOWN, x, y);
        cc_.testMouse(WM_MOUSEMOVE, x + 8, y + 8);
        cc_.testMouse(WM_MOUSEMOVE, (x + tx) * 0.5f, (y + ty) * 0.5f);
        cc_.testMouse(WM_MOUSEMOVE, tx, ty);
    }});
    S.push_back({250, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-edit-moving.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        cc_.testMouse(WM_LBUTTONUP, (c.cell + c.gap) * 3 + c.cell * 0.5f, (c.cell + c.gap) * 6 + c.cell * 0.5f);
    }});
    S.push_back({600, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        float x = 0, y = 0;
        cc_.testModuleCenter(ControlId::Calculator, x, y);
        const float tx = (c.cell + c.gap) * 3 + c.cell * 0.5f, ty = (c.cell + c.gap) * 6 + c.cell * 0.5f;
        check(std::abs(x - tx) < 1 && std::abs(y - ty) < 1, "a module dragged inside Control Center lands in the empty cell");
        cc_.requestSnapshot(dir + L"cc-edit-moved.png", nullptr);
        // [M] rec16: модуль кладут на занятое место — тот, кого он накрыл, съезжает вниз (и сталкивает тех, кто ниже).
        // «Калькулятор» — на ряд «Дисплея» (ряд 4): «Дисплей» → ряд 5, «Звук» → ряд 6
        float cx = 0, cy = 0;
        cc_.testModuleCenter(ControlId::Calculator, cx, cy);
        const float tx2 = c.cell * 0.5f, ty2 = (c.cell + c.gap) * 4 + c.cell * 0.5f;
        cc_.testMouse(WM_LBUTTONDOWN, cx, cy);
        cc_.testMouse(WM_MOUSEMOVE, cx - 8, cy - 8);
        cc_.testMouse(WM_MOUSEMOVE, tx2, ty2);
    }});
    S.push_back({350, [=]() mutable {
        int col = -1, row = -1;
        cc_.testModuleCell(ControlId::Display, col, row);
        check(row == 5, "while dragging, the module under the drop place already moves down (preview)");
        cc_.requestSnapshot(dir + L"cc-edit-pushing.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        cc_.testMouse(WM_LBUTTONUP, c.cell * 0.5f, (c.cell + c.gap) * 4 + c.cell * 0.5f);
    }});
    S.push_back({600, [=]() mutable {
        int col = -1, row = -1, dRow = -1, sRow = -1, dc = 0;
        cc_.testModuleCell(ControlId::Calculator, col, row);
        cc_.testModuleCell(ControlId::Display, dc, dRow);
        cc_.testModuleCell(ControlId::Sound, dc, sRow);
        check(col == 0 && row == 4 && dRow == 5 && sRow == 6, "dropping on an occupied place pushes the modules below down");
        cc_.requestSnapshot(dir + L"cc-edit-pushed.png", nullptr);
        // Меню «Размер»: «Снимок экрана» 1×1 → 2×1 — растёт вправо, «Фокусирование», которое он накрыл, съезжает вниз
        cc_.setModuleSize(ControlId::Screenshot, ControlSize::Medium);
    }});
    S.push_back({110, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-resize-mid.png", nullptr);
        requestFrame();
    }});
    S.push_back({600, [=]() mutable {
        int col = -1, row = -1, fc = -1, fr = -1;
        ControlSize size = ControlSize::Small;
        cc_.testModuleCell(ControlId::Screenshot, col, row, &size);
        cc_.testModuleCell(ControlId::Focus, fc, fr);
        check(size == ControlSize::Medium && col == 1 && row == 3, "«Size → Medium» makes the control 2×1 in place");
        check(fr == 4 && fc == 2, "a resized control pushes the module it covers down");
        cc_.requestSnapshot(dir + L"cc-resize-medium.png", nullptr);
        cc_.setModuleSize(ControlId::Screenshot, ControlSize::Large);
    }});
    S.push_back({600, [=]() mutable {
        ControlSize size = ControlSize::Small;
        int col = -1, row = -1;
        cc_.testModuleCell(ControlId::Screenshot, col, row, &size);
        check(size == ControlSize::Large, "«Size → Large» makes the control 2×2");
        cc_.requestSnapshot(dir + L"cc-resize-large.png", nullptr);
        cc_.setModuleSize(ControlId::Screenshot, ControlSize::Small);
        cc_.testRightClick(ControlId::Calculator); // правая кнопка — меню модуля
    }});
    S.push_back({300, [=]() mutable {
        MenuPanel* p = menus_.panelAt(0);
        const bool ok = p && p->count() == 8 && p->item(0).header && p->item(0).title == L"Размер" && p->item(1).checked &&
                        p->item(1).title == L"Мелкий" && p->item(3).title == L"Крупный" && p->item(5).title == L"Скопировать в строку меню" &&
                        p->item(7).title == L"Удалить";
        check(ok, "right click on a module opens «Size · Copy to menu bar · Remove»");
        menus_.requestSnapshot(dir + L"cc-module-menu.png", nullptr, 0);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        menus_.closeAll(false);
        cc_.testRightClick(ControlId::WiFi);
    }});
    S.push_back({250, [=]() mutable {
        MenuPanel* p = menus_.panelAt(0);
        bool large = false;
        for (int i = 0; p && i < p->count(); ++i) large |= p->item(i).title == L"Крупный";
        check(p && !large && p->count() == 7, "Wi-Fi offers only the small and the medium size");
        menus_.closeAll(false);
        // «−» у «Калькулятора»: его ячейка стоит пустой ~1 с, потом в ней появляется круг [M] rec16
        cc_.testRemoveBadge(ControlId::Calculator);
    }});
    S.push_back({150, [=]() mutable { check(!cc_.testSlotVisible(0, 4), "a removed module leaves its cells blank for a moment"); }});
    S.push_back({1300, [=]() mutable {
        check(cc_.testSlotVisible(0, 4), "then an empty slot appears in its place");
        cc_.requestSnapshot(dir + L"cc-edit-after-remove.png", nullptr);
        // Элемент в строке меню
        setMenuBarControl(ControlId::Stopwatch, true);
    }});
    S.push_back({400, [=]() mutable {
        const auto& list = cfg_.theme().menuBar.controls;
        check(std::find(list.begin(), list.end(), "stopwatch") != list.end(), "«Add to menu bar» puts the control in the menu bar");
        if (!bars_.empty()) bars_.front()->requestSnapshot(dir + L"bar-control.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        setMenuBarControl(ControlId::Stopwatch, false);
        // Перетаскивание из галереи на строку меню (мимо Пункта управления): «Таймер» встаёт в строку меню
        if (bars_.empty()) return;
        const RECT r = bars_.front()->monitor().rect;
        const POINT drop{(r.left + r.right) / 2, r.top + 6};
        galleryDrag(ControlGallery::Drag::Begin, ControlId::Timer, ControlSize::Small, POINT{drop.x, drop.y + 300});
        galleryDrag(ControlGallery::Drag::Move, ControlId::Timer, ControlSize::Small, drop);
        galleryDrag(ControlGallery::Drag::Drop, ControlId::Timer, ControlSize::Small, drop);
    }});
    S.push_back({400, [=]() mutable {
        const auto& list = cfg_.theme().menuBar.controls;
        check(std::find(list.begin(), list.end(), "timer") != list.end() && !ghost_.isOpen(),
              "dropping a control from the gallery on the menu bar puts it there");
        setMenuBarControl(ControlId::Timer, false);
        if (gallery_.onDone) gallery_.onDone(); // «Готово»
    }});
    S.push_back({600, [=]() mutable {
        check(!gallery_.isOpen() && cc_.isOpen() && !cc_.editing(), "«Done» closes the gallery and keeps Control Center open");
        check(cc_.editDim() < 0.02f, "the screen is no longer dimmed after «Done»");
        cc_.requestSnapshot(dir + L"cc-after-edit.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        if (!bars_.empty() && cc_.isOpen()) toggleControlCenter(bars_.front().get());
        cc_.testSetModules(std::nullopt);
    }});
    // Spotlight: открытие, поиск приложений и калькулятор, Esc
    S.push_back({150, [=]() mutable { toggleSpotlight(); }});
    S.push_back({500, [=]() mutable {
        check(spotlight_.isOpen(), "Spotlight opens");
        spotlight_.requestSnapshot(dir + L"spotlight-empty.png", nullptr);
    }});
    S.push_back({300, [=]() mutable { spotlight_.testType(L"2+2*3"); }});
    S.push_back({500, [=]() mutable {
        check(spotlight_.resultCount() >= 1 && spotlight_.resultTitle(0) == L"= 8", "Spotlight calculator: 2+2*3 = 8");
    }});
    S.push_back({100, [=]() mutable {
        for (int i = 0; i < 5; ++i) spotlight_.testType(L"\b");
        spotlight_.testType(L"set");
    }});
    S.push_back({900, [=]() mutable {
        note("spotlight 'set': " + std::to_string(spotlight_.resultCount()) + " results, first '" + narrow(spotlight_.resultTitle(0)) + "'");
        check(spotlight_.resultCount() >= 1, "Spotlight finds something for 'set'");
        spotlight_.requestSnapshot(dir + L"spotlight-results.png", nullptr);
    }});
    S.push_back({300, [=]() mutable { spotlight_.testType(L"\x1b\x1b"); }});
    S.push_back({400, [=]() mutable { check(!spotlight_.isOpen(), "Esc clears and closes Spotlight"); }});

    // 5. Каждое меню строки меню
    int titles = bars_.empty() ? 0 : bars_.front()->titleCount();
    for (int i = 0; i < titles; ++i) {
        S.push_back({150, [=]() mutable { menus_.openFromBar(bars_.front().get(), i); }});
        S.push_back({350, [=]() mutable {
            check(menus_.depth() == 1, "menubar menu " + std::to_string(i) + " opens");
            if (auto* p = menus_.panelAt(0)) check(p->count() > 0, "menu " + std::to_string(i) + " has items");
            shoot(L"menubar-" + std::to_wstring(i), "bm");
        }});
    }
    // 6. Клавиатура и подменю в меню-логотипе
    S.push_back({150, [=]() mutable {
        menus_.closeAll(false);
        if (!bars_.empty()) menus_.openFromBar(bars_.front().get(), 0);
    }});
    S.push_back({300, [=]() mutable {
        // Ищем первый пункт с подменю и идём к нему стрелками
        if (auto* p = menus_.panelAt(0)) {
            int target = -1;
            for (int k = 0; k < p->count(); ++k)
                if (p->item(k).hasSubmenu()) { target = k; break; }
            check(target >= 0, "logo menu has a submenu item");
            for (int guard = 0; guard < 40 && p->highlight() != target; ++guard) menus_.testKey(VK_DOWN);
            check(p->highlight() == target, "arrow keys reach submenu item");
            menus_.testKey(VK_RIGHT);
        }
    }});
    S.push_back({400, [=]() mutable {
        check(menus_.depth() == 2, "Right arrow opens submenu");
        shoot(L"submenu", "ms");
    }});
    S.push_back({150, [=]() mutable { menus_.testKey(VK_LEFT); }});
    S.push_back({250, [=]() mutable {
        check(menus_.depth() == 1, "Left arrow closes submenu");
        menus_.testKey(VK_RIGHT);  // Вправо без подменю у пункта — следующее меню строки
    }});
    S.push_back({300, [=]() mutable {
        check(menus_.depth() >= 1, "menu stays open while switching titles");
        menus_.testKey(VK_ESCAPE);
        menus_.testKey(VK_ESCAPE);
    }});
    S.push_back({400, [=]() mutable { check(menus_.depth() == 0, "Esc closes all menus"); }});
    // Итог
    S.push_back({300, [=]() mutable {
        char buf[96];
        snprintf(buf, sizeof(buf), "\nИТОГ: пройдено %d, не пройдено %d\n", testPass_, testFail_);
        testLog_ += buf;
        writeFileUtf8(opts_.selfTestDir + L"\\selftest.log", testLog_);
        PostMessageW(wnd_, WM_CLOSE, 0, 0);
    }});

    testIndex_ = 0;
    SetTimer(wnd_, kTimerSelfTest, testSteps_.front().delayMs, nullptr);
}

void App::runSelfTestStep() {
    if (testIndex_ >= testSteps_.size()) return;
    auto step = testSteps_[testIndex_++];
    step.fn();
    if (testIndex_ < testSteps_.size()) SetTimer(wnd_, kTimerSelfTest, testSteps_[testIndex_].delayMs, nullptr);
}

} // namespace tahoe
