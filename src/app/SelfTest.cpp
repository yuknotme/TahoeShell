// Самопроверка TahoeShell: сценарии «как от мыши и клавиатуры», но без настоящего курсора.
// На каждом шаге — снимки (Dock, строка меню, открытое меню) и проверки в selftest.log.
// Запуск: TahoeShell.exe --child --config <…> --shaders <…> --self-test <папка>

#include "app/App.h"
#include "core/Log.h"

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
