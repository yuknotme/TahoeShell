// Обход всех кнопок «Системных настроек»: TahoeShell.exe --app settings --click-all <журнал>
// Каждая страница по очереди: нажимается каждая строка-переход, кнопка, строка состояния, «ⓘ», ссылка под подписью,
// ссылка в заголовке группы и кнопка внизу страницы; у открывшегося листа — его строки тоже (один уровень). Всё в
// «песочнице» (win::setSandbox): запуск программ, «Параметры» Windows, запись реестра и user.json, команды оболочке,
// права администратора и подключение к сетям не выполняются, а пишутся в журнал. Кнопки листов и предупреждений не
// нажимаются — листы закрываются как по Esc без действия. Переключатели, меню выбора, ползунки и свои элементы
// (обои, углы) не трогаются — их запись проверяет --verify-writes. Журнал пишется после каждой строки: если окно
// упало или зависло, последняя строка — то, на чём
#include "core/Log.h"
#include "core/Paths.h"
#include "settings/PrefsApp.h"
#include "settings/WinSettings.h"

namespace tahoe::prefs {

namespace {

// Строка нажимается целиком (как в PrefsWindow::onMouse): переходы, кнопки, строки состояния, «Часы» в списке
// флажков и прочие строки со своим действием. Остальные виды — значения (их запись — --verify-writes)
bool mainClickable(const Row& r) {
    switch (r.kind) {
    case Kind::Nav: return !r.target.empty() || (bool)r.action;
    case Kind::Button:
    case Kind::Status: return (bool)r.action;
    case Kind::Check: return r.checkHidden && r.action;
    case Kind::Switch:
    case Kind::HeaderRow:
    case Kind::Checks:
    case Kind::Popup:
    case Kind::Segmented:
    case Kind::Radio:
    case Kind::Tiles:
    case Kind::Swatches:
    case Kind::List:
    case Kind::Buttons:
    case Kind::Stepper:
    case Kind::Slider:
    case Kind::SliderPair:
    case Kind::Field:
    case Kind::Custom: return false;
    default: return (bool)r.action;
    }
}

std::wstring rowLabel(const Row& r) {
    std::wstring s = r.title.empty() ? widen(r.id) : r.title;
    if (r.kind == Kind::Button && !r.value.empty()) s += L" [" + r.value + L"]";
    return s;
}

// Подписи и значения страницы: нажатие поменяло её на месте (развернуло ленту, обновило состояние)
std::wstring contentOf(const Page& p) {
    std::wstring s;
    for (const Group& g : p.groups) {
        s += g.title + L"|" + g.titleLink + L"|";
        for (const Row& r : g.rows) s += r.title + L"=" + r.value + L"/" + r.subtitle + L";";
    }
    return s;
}

void collect(const std::vector<Group>& groups, bool inSheet, std::vector<PrefsApp::ClickTarget>& out) {
    for (size_t g = 0; g < groups.size(); ++g) {
        const Group& gr = groups[g];
        if (gr.titleLinkAction) out.push_back({{}, 3, (int)g, gr.title + L" → " + gr.titleLink, inSheet});
        for (const Row& r : gr.rows) {
            if (!r.enabled) continue;
            if (mainClickable(r)) out.push_back({r.id, 0, -1, rowLabel(r), inSheet});
            if (r.infoAction && (r.info || !r.accessory.empty())) out.push_back({r.id, 1, -1, rowLabel(r) + L" ⓘ", inSheet});
            if (r.linkAction && !r.link.empty()) out.push_back({r.id, 2, -1, rowLabel(r) + L" → " + r.link, inSheet});
        }
    }
}

} // namespace

void PrefsApp::clickAllNote(const std::string& line) {
    ca_.log += line + "\n";
    writeFileUtf8(ca_.path, ca_.log); // после каждой строки — при падении видно, на чём
    TLOG("clickall: %s", line.c_str());
}

void PrefsApp::startClickAll() {
    ca_ = ClickAll{};
    ca_.path = opts_.clickAll;
    for (const PaneDef& p : reg_.panes)
        if (p.id != "suggestion" && (!p.visible || p.visible())) ca_.pages.push_back(p.id);
    for (const auto& [id, fn] : reg_.pages)
        if (id.find('/') != std::string::npos && id.rfind("test/", 0) != 0 && id != "network/adapter" && id != "privacy/cap" &&
            id != "notifications/app")
            ca_.pages.push_back(id);
    win::setSandbox([this](const std::wstring& what) {
        ++ca_.blocked;
        clickAllNote("      [песочница] " + narrow(what));
    });
    clickAllNote("Обход всех кнопок: " + std::to_string(ca_.pages.size()) + " страниц");
    SetTimer(wnd_, ClickAll::kTimer, 1500, nullptr);
}

void PrefsApp::clickAllStep() {
    auto next = [this](int ms) { SetTimer(wnd_, ClickAll::kTimer, ms, nullptr); };
    if (win_.testMenuOpen()) {
        ++ca_.menus;
        ca_.menuSeen = true;
        clickAllNote("      открылось меню выбора — закрыто без выбора");
        win_.testCloseMenus();
    }
    if (!win_.testSheetsSettled()) {
        next(100); // лист ещё закрывается
        return;
    }
    // 0 — открыть страницу
    if (ca_.phase == 0) {
        if (ca_.page >= ca_.pages.size()) {
            win::setSandbox({});
            char tail[256];
            snprintf(tail, sizeof(tail), "ИТОГ: нажатий %d, листов %d, переходов %d, заблокировано песочницей %d, меню %d, без видимого результата %d",
                     ca_.clicks, ca_.sheets, ca_.navigations, ca_.blocked, ca_.menus, ca_.problems);
            clickAllNote(tail);
            PostMessageW(wnd_, WM_CLOSE, 0, 0);
            return;
        }
        if (win_.testSheetCount() > 0) {
            win_.closeSheet();
            next(50);
            return;
        }
        clickAllNote("== " + ca_.pages[ca_.page]);
        win_.navigate(ca_.pages[ca_.page]);
        ca_.phase = 1;
        next(350); // службы страницы (сеть, звук) успевают ответить
        return;
    }
    // 1 — собрать цели
    if (ca_.phase == 1) {
        ca_.targets.clear();
        ca_.target = 0;
        const Page& pg = win_.currentPage();
        collect(pg.groups, false, ca_.targets);
        for (size_t i = 0; i < pg.buttons.size(); ++i) {
            if (!pg.buttons[i].menu.empty()) {
                clickAllNote("    кнопка внизу «" + narrow(pg.buttons[i].title) + "» — меню из " + std::to_string(pg.buttons[i].menu.size()) +
                             " пунктов (выбор не нажимается)");
                continue;
            }
            if (pg.buttons[i].action) ca_.targets.push_back({{}, 4, (int)i, L"кнопка внизу «" + pg.buttons[i].title + L"»", false});
            else clickAllNote("    ⚠ кнопка внизу «" + narrow(pg.buttons[i].title) + "» без действия");
        }
        ca_.phase = 2;
        next(0);
        return;
    }
    const std::string& pageId = ca_.pages[ca_.page];
    // 2 — нажать цель
    if (ca_.phase == 2) {
        if (ca_.target >= ca_.targets.size()) {
            ++ca_.page;
            ca_.phase = 0;
            next(0);
            return;
        }
        const ClickTarget t = ca_.targets[ca_.target];
        if (t.inSheet) {
            const Sheet* top = win_.testTopSheet();
            if (!top || top->title != ca_.sheetTitle || win_.testSheetCount() != ca_.sheetDepth) {
                // Лист открылся ещё один (его строки — следующей целью не обходятся) или закрылся сам
                if (win_.testSheetCount() > ca_.sheetDepth) {
                    win_.closeSheet();
                    next(50);
                    return;
                }
                clickAllNote("      (лист закрылся — строка «" + narrow(t.label) + "» пропущена)");
                ++ca_.target;
                next(0);
                return;
            }
        } else {
            // Перед строкой страницы: листы закрыты, страница та же
            if (win_.testSheetCount() > 0) {
                win_.closeSheet();
                next(50);
                return;
            }
            if (win_.page() != pageId) {
                win_.navigate(pageId);
                next(250);
                return;
            }
        }
        const Sheet* top = win_.testTopSheet();
        const std::vector<Group>* groups = t.inSheet ? (top ? &top->groups : nullptr) : &win_.currentPage().groups;
        std::function<void()> fn;
        std::string navTarget;
        if (t.part == 4) {
            const auto& b = win_.currentPage().buttons;
            if (t.index >= 0 && t.index < (int)b.size()) fn = b[t.index].action;
        } else if (t.part == 3) {
            if (groups && t.index >= 0 && t.index < (int)groups->size()) fn = (*groups)[t.index].titleLinkAction;
        } else if (groups) {
            for (const Group& g : *groups)
                for (const Row& r : g.rows) {
                    if (r.id != t.row || !navTarget.empty() || fn) continue;
                    if (t.part == 0) {
                        if (r.kind == Kind::Nav && !r.target.empty()) navTarget = r.target;
                        else fn = r.action;
                    } else if (t.part == 1) {
                        fn = r.infoAction;
                    } else {
                        fn = r.linkAction;
                    }
                }
        }
        if (!fn && navTarget.empty()) {
            clickAllNote("    (строка «" + narrow(t.label) + "» пропала после прошлого нажатия)");
            ++ca_.target;
            next(0);
            return;
        }
        clickAllNote(std::string(t.inSheet ? "      → " : "    → ") + narrow(t.label));
        if (!t.inSheet) ca_.sheetTitle.clear();
        ca_.sheetsBefore = win_.testSheetCount();
        ca_.pageBefore = win_.page();
        ca_.logBefore = ca_.log.size();
        ca_.menuSeen = false;
        ca_.contentBefore = contentOf(win_.currentPage());
        ++ca_.clicks;
        if (!navTarget.empty()) {
            win_.navigate(navTarget);
        } else {
            fn(); // копия: действие может перестроить страницу
            win_.refresh();
        }
        ca_.phase = 3; // что получилось — на следующем шаге
        next(300);
        return;
    }
    // 3 — посмотреть, что вышло
    if (ca_.phase == 3) {
        const ClickTarget t = ca_.targets[ca_.target];
        // Строки песочницы после нажатия — действие что-то запускало или записывало
        bool something = ca_.log.find("[песочница]", ca_.logBefore) != std::string::npos;
        if (win_.testSheetCount() > ca_.sheetsBefore) {
            something = true;
            ++ca_.sheets;
            const Sheet* top = win_.testTopSheet();
            std::string btns;
            for (const auto& b : top->buttons) btns += (btns.empty() ? "" : ", ") + narrow(b.title);
            clickAllNote(std::string(t.inSheet ? "        " : "      ") + (top->alert ? "предупреждение «" : "лист «") + narrow(top->title) +
                         "» [" + btns + "]");
            if (!t.inSheet) {
                // Строки листа — следующими целями (один уровень)
                std::vector<ClickTarget> sub;
                collect(top->groups, true, sub);
                ca_.targets.insert(ca_.targets.begin() + (ptrdiff_t)ca_.target + 1, sub.begin(), sub.end());
                ca_.sheetTitle = top->title;
                ca_.sheetDepth = win_.testSheetCount();
            } else {
                win_.closeSheet(); // лист из листа — закрыть, вернуться к строкам первого
            }
        }
        if (win_.page() != ca_.pageBefore) {
            something = true;
            ++ca_.navigations;
            const std::string now = win_.page();
            clickAllNote(std::string(t.inSheet ? "        " : "      ") + "страница → " + now + " «" + narrow(win_.currentPage().title) + "»" +
                         (win_.currentPage().groups.empty() ? "  ⚠ пустая" : ""));
            if (now.find(':') != std::string::npos && std::find(ca_.pages.begin(), ca_.pages.end(), now) == ca_.pages.end())
                ca_.pages.push_back(now); // страница с параметром (сеть, приложение) — обойти и её
        }
        if (ca_.menuSeen) something = true; // меню закрыто в начале этого шага
        if (!something && win_.page() == ca_.pageBefore && contentOf(win_.currentPage()) != ca_.contentBefore) {
            something = true;
            clickAllNote(std::string(t.inSheet ? "        " : "      ") + "страница изменилась на месте");
        }
        if (!something) {
            ++ca_.problems;
            clickAllNote(std::string(t.inSheet ? "        " : "      ") + "? без видимого результата");
        }
        ++ca_.target;
        ca_.phase = 2;
        next(60);
    }
}

} // namespace tahoe::prefs
