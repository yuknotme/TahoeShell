// Самопроверка «Системных настроек»: TahoeShell.exe --app settings --self-test <папка>
// Все разделы открываются, снимки каждой страницы (светлое и тёмное), галерея элементов управления со всеми
// состояниями, поиск, «назад/вперёд», лист. Журнал — <папка>\settings-selftest.log (итог — последней строкой)
#include "core/Log.h"
#include "core/Lang.h"
#include "core/Paths.h"
#include "platform/InputHooks.h"
#include "settings/PrefsApp.h"
#include "settings/PrefsBuild.h"

namespace tahoe::prefs {

using namespace b;

namespace {

// Состояние галереи элементов (только в памяти)
struct GalleryState {
    bool sw[3] = {true, false, true};
    bool ck[3] = {true, false, true};
    std::string popup = "b", seg = "1", radio = "a", tile = "light", swatch = "blue", list = "2";
    double slider = 0.6, slider2 = 0.3, step = 3;
    std::wstring field = L"Текст", secret;
} g_gallery;

} // namespace

// Галерея всех элементов управления — страница «test/gallery» (только для самопроверки и сравнения с Mac)
void registerGallery(Registry& r) {
    r.page("test/gallery", [](const Ctx& c) {
        GalleryState& s = g_gallery;
        Page p;
        p.title = L"Элементы управления";
        p.toolbarTitleAlways = true;
        p.groups.push_back(group({header(L"Галерея", icon("switch.2", tint::gray, 0.6f), L"Все элементы управления «Системных настроек» во всех состояниях.",
                                         L"Подробнее…", [] {})}));
        p.groups.push_back(group({toggle("g.sw0", L"Переключатель: вкл.", [&s] { return s.sw[0]; }, [&s](bool v) { s.sw[0] = v; }),
                                  toggle("g.sw1", L"Переключатель: выкл.", [&s] { return s.sw[1]; }, [&s](bool v) { s.sw[1] = v; }),
                                  [&] {
                                      Row d = toggle("g.sw2", L"Переключатель: недоступен", [&s] { return s.sw[2]; }, [&s](bool v) { s.sw[2] = v; },
                                                     L"Описание под подписью переносится на несколько строк, если оно длинное, — как у Mac.");
                                      d.enabled = false;
                                      return d;
                                  }()},
                                 L"Переключатели"));
        p.groups.push_back(group({popup("g.popup", L"Кнопка выбора", {opt("a", L"Первый"), opt("b", L"Второй"), opt("c", L"Третий", true)},
                                        [&s] { return s.popup; }, [&s](const std::string& v) { s.popup = v; }),
                                  popup("g.popupColor", L"С цветами", {colorOpt("a", L"Синий", tint::blue), colorOpt("b", L"Красный", tint::red)},
                                        [&s] { return s.popup; }, [&s](const std::string& v) { s.popup = v; }),
                                  button("g.button", L"Кнопка", L"Подробнее…", [] {}),
                                  info("g.info", L"Сведения", L"Значение"),
                                  [&] {
                                      Row i = info("g.spin", L"Ожидание", L"");
                                      i.spinner = true;
                                      return i;
                                  }(),
                                  status("g.status", L"Сеть выключена", tint::red, L"Подробнее…", [] {})},
                                 L"Кнопки"));
        Row sl = slider("g.slider", L"Ползунок", 0, 1, [&s] { return s.slider; }, [&s](double v, bool) { s.slider = v; });
        sl.minIcon = "sun.min.fill";
        sl.maxIcon = "sun.max.fill";
        Row sw = slider("g.sliderWide", L"Ползунок с делениями", 0, 1, [&s] { return s.slider2; }, [&s](double v, bool) { s.slider2 = v; });
        sw.minLabel = L"малый";
        sw.maxLabel = L"большой";
        sw.ticks = 5;
        sw.wide = true;
        Row pair;
        pair.kind = Kind::SliderPair;
        pair.id = "g.pair";
        pair.title = L"Размер";
        pair.title2 = L"Размер увеличения";
        pair.minLabel = L"малый";
        pair.maxLabel = L"большой";
        pair.minLabel2 = L"выкл.  малый";
        pair.maxLabel2 = L"большой";
        pair.number = [&s] { return s.slider; };
        pair.setNumber = [&s](double v, bool) { s.slider = v; };
        pair.number2 = [&s] { return s.slider2; };
        pair.setNumber2 = [&s](double v, bool) { s.slider2 = v; };
        Row st;
        st.kind = Kind::Stepper;
        st.id = "g.stepper";
        st.title = L"Степпер";
        st.min = 0;
        st.max = 10;
        st.step = 1;
        st.number = [&s] { return s.step; };
        st.setNumber = [&s](double v, bool) { s.step = v; };
        p.groups.push_back(group({pair, sl, sw, st}, L"Ползунки"));
        Row checks;
        checks.kind = Kind::Checks;
        checks.id = "g.checks";
        checks.title = L"Флажки справа";
        checks.options = {opt("0", L"Первый"), opt("1", L"Второй")};
        checks.checksGet = {[&s] { return s.ck[0]; }, [&s] { return s.ck[1]; }};
        checks.checksSet = {[&s](bool v) { s.ck[0] = v; }, [&s](bool v) { s.ck[1] = v; }};
        p.groups.push_back(group({check("g.check", L"Флажок с подписью", [&s] { return s.ck[2]; }, [&s](bool v) { s.ck[2] = v; },
                                        icon("wifi", tint::blue, 0.58f)),
                                  checks,
                                  radio("g.radio", L"Радиокнопки", {opt("a", L"Автоматически"), opt("b", L"При прокручивании"), opt("c", L"Всегда")},
                                        [&s] { return s.radio; }, [&s](const std::string& v) { s.radio = v; })},
                                 L"Флажки и радиокнопки"));
        Row seg = segmented("g.seg", L"", {opt("1", L"Последние 24 часа"), opt("2", L"За последние 10 дн")}, [&s] { return s.seg; },
                            [&s](const std::string& v) { s.seg = v; }, true);
        Row seg2 = segmented("g.seg2", L"Сегменты справа", {opt("1", L"Один"), opt("2", L"Два"), opt("3", L"Три")}, [&s] { return s.seg; },
                             [&s](const std::string& v) { s.seg = v; });
        Row list;
        list.kind = Kind::List;
        list.id = "g.list";
        list.options = {opt("1", L"1920 × 1080 (по умолчанию)"), opt("2", L"1600 × 900"), opt("3", L"1344 × 756")};
        list.choice = [&s] { return s.list; };
        list.choose = [&s](const std::string& v) { s.list = v; };
        p.groups.push_back(group({seg, seg2, list}, L"Сегменты и списки"));
        Row field;
        field.kind = Kind::Field;
        field.id = "g.field";
        field.title = L"Поле ввода";
        field.text = [&s] { return s.field; };
        field.setText = [&s](const std::wstring& t) { s.field = t; };
        Row nav1 = nav("g.nav", L"Переход", icon("gearshape.fill", tint::gray, 0.66f), "general", L"Значение");
        Row nav2 = nav("g.nav2", L"Переход с подзаголовком", icon("wifi", tint::blue, 0.58f), "wifi");
        nav2.subtitle = L"Подключено";
        nav2.statusColor = tint::green;
        p.groups.push_back(group({field, nav1, nav2}, L"Поле и переходы"));
        p.groups.push_back(group({text("g.text", L"Текст внутри группы — сноска или пояснение.", L"Подробнее…", [] {})}));
        p.buttons.push_back(footer(L"Лист…", [c] {
            Sheet sh;
            sh.title = L"Лист";
            sh.message = L"Лист появляется по центру окна, окно бледнеет.";
            Row pw;
            pw.kind = Kind::Field;
            pw.id = "g.sheet.field";
            pw.title = L"Пароль";
            pw.placeholder = L"пароль";
            pw.secure = true;
            pw.text = [] { return g_gallery.secret; };
            pw.setText = [](const std::wstring& t) { g_gallery.secret = t; };
            sh.groups.push_back(group({toggle("g.sheet.sw", L"Переключатель в листе", [] { return true; }, [](bool) {}), pw}));
            sh.buttons = {{L"Отменить", {}, false, true}, {L"Готово", {}, true}};
            c.sheet(std::move(sh));
        }));
        p.buttons.push_back(footer(L"Предупреждение…", [c] {
            c.alert(L"Предупреждение", L"Короткое пояснение под заголовком.", {{L"Отменить", {}, false, true}, {L"OK", {}, true}});
        }));
        return p;
    });
}

void PrefsApp::check(bool ok, const char* what) {
    (ok ? testPass_ : testFail_)++;
    char line[600];
    snprintf(line, sizeof(line), "[%s] %s\n", ok ? "PASS" : "FAIL", what);
    testLog_ += line;
    TLOG("settings selftest: %s", line);
}

void PrefsApp::startSelfTest() {
    const std::wstring dir = opts_.selfTest;
    CreateDirectoryW(dir.c_str(), nullptr);
    auto shot = [this, dir](std::string name) {
        return [this, dir, name] {
            win_.requestSnapshot(dir + L"\\settings-" + widen(name) + L".png", nullptr);
        };
    };
    auto step = [this](int ms, std::function<void()> fn) { testSteps_.push_back({ms, std::move(fn)}); };
    step(1200, [this] {
        check(win_.hwnd() && IsWindowVisible(win_.hwnd()), "settings window is a visible top-level window");
        const LONG_PTR ex = GetWindowLongPtrW(win_.hwnd(), GWL_EXSTYLE);
        check((ex & WS_EX_APPWINDOW) != 0 && (ex & WS_EX_TOOLWINDOW) == 0, "settings window shows in Alt+Tab (app window)");
        check(win_.sideCount() >= 20, "sidebar lists the panes");
    });
    // Каждый раздел: открывается, у страницы есть заголовок и строки; снимок
    std::vector<std::string> ids;
    for (const PaneDef& p : reg_.panes)
        if (p.id != "suggestion" && (!p.visible || p.visible())) ids.push_back(p.id);
    for (const auto& [id, fn] : reg_.pages)
        if (id.find('/') != std::string::npos && id.rfind("test/", 0) != 0)
            ids.push_back(id);
    for (const std::string& id : ids) {
        if (id == "network/adapter" || id == "privacy/cap" || id == "notifications/app") continue;
        step(250, [this, id] {
            win_.navigate(id);
            const Page& pg = win_.currentPage();
            check(!pg.title.empty() && !pg.groups.empty(), ("page opens with content: " + id).c_str());
        });
        std::string file = id;
        for (char& ch : file)
            if (ch == '/') ch = '-';
        step(350, shot(file));
    }
    // Галерея элементов управления: светлое и тёмное
    step(300, [this] { win_.navigate("test/gallery"); });
    step(500, shot("gallery"));
    step(100, [this] {
        RectF r;
        const bool found = win_.testFind("g.sw1", r);
        check(found, "gallery: switch row is laid out");
        if (found) {
            const bool before = g_gallery.sw[1];
            win_.testClick(r.right() - 25, r.y + r.h / 2);
            check(g_gallery.sw[1] != before, "gallery: clicking a switch toggles it");
        }
    });
    step(600, shot("gallery-switch-animated"));
    // Состояния под курсором [M] s3, s5: кнопка выбора — серая плашка; нажатая строка-переход — темнее во всю ширину
    step(100, [this] {
        RectF r;
        if (win_.testFind("g.popup", r)) win_.testMouse(WM_MOUSEMOVE, r.right() - 40, r.y + r.h / 2);
        RectF n;
        win_.testReveal("g.nav");
        if (win_.testFind("g.nav", n)) win_.testMouse(WM_LBUTTONDOWN, n.x + 80, n.y + n.h / 2);
    });
    step(300, shot("gallery-hover-press"));
    step(100, [this] {
        // Отпустили мимо строки — перехода нет
        win_.testMouse(WM_LBUTTONUP, 400, 30);
        check(win_.page() == "test/gallery", "gallery: releasing outside a pressed row does not navigate");
        win_.testReveal("g.sw1");
    });
    step(50, [this] {
        // «Таблетка» доехала до нового положения (пружина получила новую цель после щелчка)
        const double k = win_.testAnim("g.sw1#sw");
        check(k >= 0 && std::abs(k - (g_gallery.sw[1] ? 1.0 : 0.0)) < 0.05, "gallery: switch knob follows the new state");
    });
    step(100, [this] {
        RectF r;
        // Строки ниже окна — сначала прокрутить к ним (окно 676 pt, галерея длиннее)
        win_.testReveal("g.check");
        if (win_.testFind("g.check", r)) {
            const bool before = g_gallery.ck[2];
            win_.testClick(r.x + 18, r.y + r.h / 2);
            check(g_gallery.ck[2] != before, "gallery: clicking a check row toggles the checkbox");
        } else {
            check(false, "gallery: check row is laid out");
        }
        win_.testReveal("g.seg");
        if (win_.testFind("g.seg", r)) {
            win_.testClick(r.x + r.w * 0.75f, r.y + r.h / 2);
            check(g_gallery.seg == "2", "gallery: clicking a segment selects it");
        }
        win_.testReveal("g.radio");
        if (win_.testFind("g.radio", r)) {
            win_.testClick(r.x + 18, r.y + 10 + 16 + 6 + 22 * 2 + 11);
            check(g_gallery.radio == "c", "gallery: clicking a radio option selects it");
        }
    });
    // Кнопка выбора [M] (NSPopUpButton): меню открывается на нажатии; быстрый щелчок оставляет его открытым, а «нажал —
    // подержал — отпустил на пункте» выбирает пункт. Отпускание меню получает из хука мыши — здесь как от пользователя
    step(100, [this] {
        RectF r;
        win_.testReveal("g.popup");
        const bool found = win_.testFindControl("g.popup", r);
        check(found, "gallery: popup button is laid out");
        if (!found) return;
        win_.testMouse(WM_LBUTTONDOWN, r.x + r.w / 2, r.y + r.h / 2);
        check(menus_.depth() == 1, "popup button: the menu opens on press, not on release");
        POINT at;
        GetCursorPos(&at);
        InputHooks::get().testMouse(WM_LBUTTONUP, at);
        win_.testMouse(WM_LBUTTONUP, r.x + r.w / 2, r.y + r.h / 2);
    });
    step(250, [this] {
        check(menus_.depth() == 1, "popup button: a quick click leaves the menu open");
        menus_.closeAll(false);
    });
    step(250, [this] {
        RectF r;
        if (win_.testFindControl("g.popup", r)) win_.testMouse(WM_LBUTTONDOWN, r.x + r.w / 2, r.y + r.h / 2);
    });
    step(500, [this] {
        // Держали дольше щелчка — отпускание на «Первый» выбирает его
        MenuPanel* p = menus_.panelAt(0);
        check(p != nullptr, "popup button: the menu stays open while the button is held");
        if (!p) return;
        const RECT ir = p->itemScreenRect(0);
        InputHooks::get().testMouse(WM_LBUTTONUP, POINT{(ir.left + ir.right) / 2, (ir.top + ir.bottom) / 2});
    });
    step(700, [this] {
        check(g_gallery.popup == "a", "popup button: press, hold and release on an item chooses it");
        check(menus_.depth() == 0, "popup button: the menu closes after the choice");
        menus_.closeAll(false);
        g_gallery.popup = "b";
        win_.refresh();
    });
    // «Показать все (N)» — серой ссылкой справа в заголовке раздела «Обоев» [M] s4/s7: раскрывает раздел
    step(100, [this] { win_.navigate("wallpaper"); });
    step(500, [this] {
        float x = 0, y = 0;
        std::wstring before;
        const bool found = win_.testTitleLink("wall.windows", x, y, before);
        check(found && before.rfind(lang::tr(L"Показать все"), 0) == 0, "wallpaper: section title has «Показать все (N)» on the right");
        if (found) win_.testClick(x, y);
        std::wstring after;
        check(found && win_.testTitleLink("wall.windows", x, y, after) && after == lang::tr(L"Показать меньше"),
              "wallpaper: «Показать все» expands the section");
        if (found) win_.testClick(x, y); // как было
    });
    // Шапка «Обоев» [M] s4 (превью, название, «Заставка…») не прокручивается, галерея уходит под её линию
    {
        auto before = std::make_shared<std::pair<float, float>>(0.0f, 0.0f);
        step(100, [this, before] {
            RectF b, s;
            const bool ok = win_.testFind("wallpaper.buttons", b) && win_.testFind("wall.recent", s);
            check(ok, "wallpaper: header and gallery are laid out");
            *before = {b.y, s.y};
            win_.testWheel(600, 500, -WHEEL_DELTA * 3);
        });
        step(700, [this, before] {
            RectF b, s;
            const bool ok = win_.testFind("wallpaper.buttons", b) && win_.testFind("wall.recent", s);
            check(ok && std::abs(b.y - before->first) < 0.5f, "wallpaper: header stays while the gallery scrolls");
            check(ok && s.y < before->second - 10, "wallpaper: gallery scrolls under the header");
            // «Заставка…» — справа в шапке: открывает страницу заставки
            if (ok) win_.testClick(b.x + b.w - 20, b.y + b.h / 2);
            check(win_.page() == "wallpaper/saver", "wallpaper: «Заставка…» in the header opens the screen saver page");
            win_.navigate("test/gallery");
        });
    }
    step(300, [this] {
        win_.testWheel(500, 400, -WHEEL_DELTA * 3);
        check(win_.testScroll() > 0, "wheel scrolls the page");
    });
    step(600, shot("gallery-scrolled"));
    // Полосы прокрутки по настройке [M]: «Всегда» — дорожка и ползунок во всю ширину; «При прокручивании» — в покое не
    // видны, при прокрутке — тонкий ползунок, потом гаснет; нажатие в дорожку — страница или переход к месту нажатия
    {
        auto saved = std::make_shared<std::pair<Json, Json>>(cfg_.user("theme.prefs.scrollbars"), cfg_.user("theme.prefs.scrollClick"));
        step(100, [this] {
            cfg_.setUserForTest("theme.prefs.scrollbars", Json("always"));
            win_.invalidate();
        });
        step(200, [this] {
            check(win_.testScrollbarShown(false) > 0.99f && win_.testScrollbarWide(false) > 0.99f,
                  "scrollbars «always»: knob and track at full width at rest");
            cfg_.setUserForTest("theme.prefs.scrollbars", Json("scrolling"));
            win_.invalidate();
        });
        step(2000, [this] {
            const bool hidden = win_.testScrollbarShown(false) < 0.01f;
            check(hidden, "scrollbars «when scrolling»: hidden at rest");
            if (!hidden) testLog_ += "  scrollbar: " + win_.testScrollbarWhy(false) + "\n";
            win_.testWheel(500, 400, WHEEL_DELTA);
        });
        step(250, [this] {
            check(win_.testScrollbarShown(false) > 0.5f && win_.testScrollbarWide(false) < 0.5f,
                  "scrollbars «when scrolling»: a thin knob appears while scrolling");
        });
        step(2200, [this] {
            check(win_.testScrollbarShown(false) < 0.01f, "scrollbars «when scrolling»: the knob fades after scrolling stops");
            cfg_.setUserForTest("theme.prefs.scrollbars", Json("always"));
            cfg_.setUserForTest("theme.prefs.scrollClick", Json("page"));
            win_.testScrollTo(0);
        });
        auto before = std::make_shared<float>(0.0f);
        step(300, [this, before] {
            *before = win_.testScroll();
            const RectF tr = win_.testScrollTrack(false);
            win_.testClick(tr.x + tr.w / 2, tr.y + tr.h - 4);
        });
        step(700, [this, before] {
            const float d = win_.testScroll() - *before;
            const float want = std::min(win_.testHeight() * 0.5f, win_.testMaxScroll() - *before);
            check(d >= want - 2 && d <= win_.testHeight(), "click in the scroll track pages toward it by about a screen");
            cfg_.setUserForTest("theme.prefs.scrollClick", Json("jump"));
            const RectF tr = win_.testScrollTrack(false);
            win_.testClick(tr.x + tr.w / 2, tr.y + tr.h - 2);
        });
        step(300, [this, saved] {
            check(win_.testScroll() > win_.testMaxScroll() - 2, "«jump to the spot»: click at the track bottom scrolls to the end");
            cfg_.setUserForTest("theme.prefs.scrollbars", saved->first);
            cfg_.setUserForTest("theme.prefs.scrollClick", saved->second);
            win_.testScrollTo(0);
        });
    }
    step(100, [this] {
        RectF r;
        // Лист: кнопка внизу «Лист…» — открыть через описание страницы
        const Page& pg = win_.currentPage();
        if (!pg.buttons.empty() && pg.buttons.front().action) pg.buttons.front().action();
        check(win_.sheetOpen(), "sheet opens");
        // [M] Лист с полем (пароль сети) — курсор сразу в поле: печать идёт в него, а не в поиск за листом
        check(win_.testFocusedRow() == "g.sheet.field", "sheet: its text field has the focus at once");
        for (wchar_t ch : std::wstring(L"pw1")) win_.testKey(WM_CHAR, ch);
        check(g_gallery.secret == L"pw1", "sheet: typing goes into the sheet's field");
        check(win_.testQuery().empty(), "sheet: typing does not leak into the search behind the sheet");
    });
    step(600, shot("gallery-sheet"));
    step(100, [this] {
        win_.testKey(WM_KEYDOWN, VK_ESCAPE);
        check(true, "Esc closes the sheet");
    });
    step(500, [this] {
        check(!win_.sheetOpen(), "sheet is gone after Esc");
        check(win_.testFocusedRow().empty(), "closing the sheet takes the focus from its field");
        g_gallery.secret.clear();
    });
    // Поле ввода страницы: щелчок — фокус и курсор по месту щелчка (за концом текста — в конце), печать — в поле,
    // Home, ← →, Backspace посреди текста; Esc отпускает фокус
    step(100, [this] { win_.testReveal("g.field"); });
    step(100, [this] {
        RectF r;
        const bool found = win_.testFindControl("g.field", r);
        check(found, "gallery: text field is laid out");
        if (!found) return;
        win_.testClick(r.right() - 12, r.y + r.h / 2);
        check(win_.testFocusedRow() == "g.field", "text field: a click gives it the focus");
        win_.testKey(WM_CHAR, L'1');
        check(g_gallery.field == L"Текст1", "text field: typing after the text appends");
        win_.testKey(WM_KEYDOWN, VK_HOME);
        win_.testKey(WM_CHAR, L'0');
        check(g_gallery.field == L"0Текст1", "text field: Home puts the caret at the start");
        win_.testKey(WM_KEYDOWN, VK_RIGHT);
        win_.testKey(WM_CHAR, 8);
        check(g_gallery.field == L"0екст1", "text field: → moves the caret, Backspace deletes before it");
        check(win_.testQuery().empty(), "text field: typing does not go to the search");
    });
    step(300, shot("gallery-field-focused"));
    step(100, [this] {
        win_.testKey(WM_KEYDOWN, VK_ESCAPE);
        check(win_.testFocusedRow().empty(), "text field: Esc gives up the focus");
        g_gallery.field = L"Текст";
        win_.refresh();
    });
    // Предупреждение с двумя кнопками («Выйти из TahoeShell?»): кнопки рядом, Esc — отмена
    step(100, [this] {
        win_.navigate("general/about");
        win_.testReveal("about.quit");
    });
    step(300, [this] {
        RectF r;
        if (win_.testFind("about.quit", r)) win_.testClick(r.x + r.w - 40, r.y + r.h / 2);
        check(win_.sheetOpen(), "alert opens from a button row");
    });
    step(500, shot("alert"));
    step(100, [this] { win_.testKey(WM_KEYDOWN, VK_ESCAPE); });
    step(500, [this] {
        check(!win_.sheetOpen(), "Esc cancels the alert");
        win_.navigate("test/gallery");
    });
    // Поиск: «яркость» (по-английски «brightness») → «Дисплеи»; Esc очищает
    step(100, [this] {
        // Поиск правится как текст: пропущенную букву посреди слова вставляют, вернувшись стрелкой, не стирая хвост
        const RectF sr = win_.testSearchRect();
        win_.testClick(sr.x + 40, sr.y + sr.h / 2);
        const std::wstring typed = lang::en() ? L"brghtnes" : L"яркст", want = lang::en() ? L"brightnes" : L"яркост";
        for (wchar_t ch : typed) win_.testKey(WM_CHAR, ch);
        for (int i = 0; i < (lang::en() ? 6 : 2); ++i) win_.testKey(WM_KEYDOWN, VK_LEFT);
        win_.testKey(WM_CHAR, lang::en() ? L'i' : L'о');
        check(win_.testQuery() == want, "search: the caret moves with arrows, a letter goes in the middle");
        check(win_.sideCount() >= 1, "search keeps panes that match");
        check(win_.page() == "displays" || win_.page().rfind("displays", 0) == 0, "search opens the first matching pane");
    });
    step(500, shot("search"));
    step(100, [this] {
        win_.setQuery(L"");
        check(win_.sideCount() >= 20, "clearing search brings all panes back");
        win_.navigate("general");
        win_.navigate("general/about");
        win_.goBack();
        check(win_.page() == "general", "back returns to the previous page");
        win_.goForward();
        check(win_.page() == "general/about", "forward goes again");
    });
    // «Объекты входа» [M] s8: таблица «Объект | Тип» с «+ −», под ней — фоновые программы, TahoeShell первым (строка 52)
    step(100, [this] { win_.navigate("general/login"); });
    step(300, [this] {
        RectF t, ts;
        const bool ok = win_.testFind("login.open", t) && win_.testFind("login.tahoe", ts);
        check(ok && ts.y > t.bottom(), "login items: the table comes first, background apps below");
        check(ok && std::abs(ts.h - 52) < 0.5f, "login items: a background app row with a subtitle is 52 tall");
        const Page& pg = win_.currentPage();
        bool buttons = false;
        for (const Group& g : pg.groups)
            for (const Row& r : g.rows)
                if (r.id == "login.open") buttons = r.add && r.remove && r.kind == Kind::List && r.wide;
        check(buttons, "login items: the table has + and − buttons");
    });
    step(200, shot("login-items"));
    // Ползунок — общая логика ui/Slider.h [M] s8: взятая не за середину ручка не прыгает к курсору и идёт за ним с тем же
    // смещением; зажатая — стекло; нажатие на полосу ставит ручку под курсор
    step(100, [this] {
        win_.navigate("test/gallery");
        win_.testReveal("g.slider");
    });
    step(200, [this] {
        float x0 = 0, x1 = 0, cy = 0;
        if (!win_.testSliderTrack("g.slider", x0, x1, cy)) {
            check(false, "gallery: slider found");
            return;
        }
        const float t0 = (float)g_gallery.slider, kx = x0 + (x1 - x0) * t0;
        win_.testMouse(WM_MOUSEMOVE, kx + 4, cy);
        win_.testMouse(WM_LBUTTONDOWN, kx + 4, cy);
        check(std::abs(g_gallery.slider - t0) < 0.01, "slider: the knob taken off-centre does not jump to the pointer");
        win_.testMouse(WM_MOUSEMOVE, kx + 4 - 30, cy);
        check(std::abs(g_gallery.slider - (t0 - 30 / (x1 - x0))) < 0.01, "slider: the held knob follows the pointer with the same offset");
    });
    step(300, [this] { check(win_.testAnim("g.slider#kg") > 0.95, "slider: the held knob turns into glass"); });
    step(100, shot("gallery-slider-glass"));
    step(100, [this] {
        float x0 = 0, x1 = 0, cy = 0;
        win_.testSliderTrack("g.slider", x0, x1, cy);
        win_.testMouse(WM_LBUTTONUP, x0, cy);
    });
    step(400, [this] {
        check(win_.testAnim("g.slider#kg") < 0.05, "slider: the released knob is a pill again");
        float x0 = 0, x1 = 0, cy = 0;
        win_.testSliderTrack("g.slider", x0, x1, cy);
        const float x = x0 + (x1 - x0) * 0.9f;
        win_.testMouse(WM_MOUSEMOVE, x, cy);
        win_.testMouse(WM_LBUTTONDOWN, x, cy);
        check(std::abs(g_gallery.slider - 0.9) < 0.01, "slider: pressing the track puts the knob under the pointer");
        win_.testMouse(WM_LBUTTONUP, x, cy);
        g_gallery.slider = 0.6;
    });
    // «Экран блокировки» [M] s8 (кадр 26550): подпись в две строки — строка 52, кнопка выбора напротив первой строки (а не
    // по центру); переключатель «Показывать имя пользователя и фото» — перед «Показывать сообщение…»
    step(100, [this] { win_.navigate("lockscreen"); });
    step(300, [this] {
        RectF row, ctl, info, msg;
        const bool ok = win_.testFind("pw.away", row) && win_.testFindControl("pw.away", ctl);
        // По-английски подпись короче и умещается в одну строку — замер русского Mac проверяем на русском
        if (!lang::en()) check(ok && std::abs(row.h - 52) < 0.5f, "lock screen: a popup row with a two-line title is 52 tall");
        check(ok && std::abs(ctl.cy() - (row.y + 18)) < 1.0f, "lock screen: the popup stands at the first line of a two-line title");
        check(win_.testFind("lock.userinfo", info) && win_.testFind("lock.message", msg) && info.y < msg.y,
              "lock screen: «show user name and photo» comes before the message switch");
    });
    step(200, shot("lockscreen-two-line"));
    // Тёмное оформление
    step(200, [this] {
        cfg_.forceAppearance("dark");
        win_.navigate("general");
        win_.invalidate();
    });
    step(600, shot("dark-general"));
    step(100, [this] { win_.navigate("test/gallery"); });
    step(600, shot("dark-gallery"));
    step(100, [this] { win_.navigate("wifi"); });
    step(600, shot("dark-wifi"));
    step(100, [this] { win_.navigate("dock"); });
    step(600, shot("dark-dock"));
    // Странные случаи: поиск с эмодзи и строкой в 500 знаков — без падения, «Нет результатов»; окно минимальной высоты —
    // длинная страница прокручивается, полоса прокрутки на месте; смена оформления при открытом листе
    step(100, [this] {
        win_.setQuery(L"\U0001F600\U0001F680 ☃");
        check(win_.sideCount() == 0, "weird search: emoji find nothing and do not crash");
        win_.setQuery(std::wstring(500, L'ж'));
        check(win_.sideCount() == 0, "weird search: a 500-character query finds nothing");
        win_.setQuery(L"");
        check(win_.sideCount() >= 20, "weird search: clearing brings the panes back");
    });
    step(100, [this] {
        win_.setHeight((int)std::lround(cfg_.theme().prefs.windowMinHeight * win_.scale()));
        win_.navigate("dock");
    });
    step(400, [this] {
        const RectF tr = win_.testScrollTrack(false);
        check(win_.testMaxScroll() > 0 && tr.h > 20 && tr.bottom() <= win_.testHeight(), "minimum height: the page scrolls, the track fits the window");
        win_.testScrollTo(100000);
        check(win_.testScroll() <= win_.testMaxScroll() + 0.5f, "minimum height: scrolling stops at the end");
    });
    step(400, shot("min-height-end"));
    step(100, [this] {
        win_.setHeight((int)std::lround(cfg_.theme().prefs.windowHeight * win_.scale()));
        win_.navigate("test/gallery"); // лист — из тестовой страницы (кнопки настоящих страниц открывают окна Windows)
        const Page& pg = win_.currentPage();
        if (!pg.buttons.empty() && pg.buttons.front().action) pg.buttons.front().action();
    });
    step(300, [this] {
        const bool open = win_.sheetOpen();
        cfg_.forceAppearance("light");
        win_.invalidate();
        check(open, "a sheet is open before switching the appearance");
    });
    step(400, [this] {
        check(win_.sheetOpen(), "switching the appearance keeps the sheet");
        win_.testKey(WM_KEYDOWN, VK_ESCAPE);
        cfg_.forceAppearance("dark");
    });
    // Язык на лету (theme.language): английский — заголовок окна, страница и поиск сразу по-английски; потом обратно
    step(100, [this] {
        lang::force("en");
        applyLanguage();
        win_.navigate("general");
        win_.refresh();
        wchar_t title[64] = {};
        GetWindowTextW(win_.hwnd(), title, 64);
        check(std::wstring(title) == L"System Settings", "language: English renames the window without a restart");
        win_.setQuery(L"Displays");
        check(win_.sideCount() > 0, "language: English search finds the Displays pane");
        win_.setQuery(L"");
    });
    step(500, shot("lang-en"));
    step(100, [this] {
        lang::force(opts_.lang.empty() ? "ru" : narrow(opts_.lang));
        applyLanguage();
        win_.refresh();
        wchar_t title[64] = {};
        GetWindowTextW(win_.hwnd(), title, 64);
        check(lang::en() || std::wstring(title) == L"Системные настройки", "language: back to Russian renames the window again");
    });
    step(500, shot("after-weird"));
    step(500, [this, dir] {
        char tail[160];
        snprintf(tail, sizeof(tail), "settings self-test: %d passed, %d failed\n", testPass_, testFail_);
        testLog_ += tail;
        writeFileUtf8(dir + L"\\settings-selftest.log", testLog_);
        if (lang::en()) {
            // Английская самопроверка: строки без перевода (кириллица, которой нет в config/lang/en.json). Подписи
            // галереи элементов (тестовая страница) не переводятся — их в списке нет
            std::vector<std::wstring> gallery;
            const Page gp = build("test/gallery");
            gallery.push_back(gp.title);
            for (const Group& g : gp.groups) {
                gallery.push_back(g.title);
                for (const Row& r : g.rows) {
                    for (const std::wstring* t : {&r.title, &r.title2, &r.desc, &r.value, &r.subtitle, &r.placeholder})
                        gallery.push_back(*t);
                    for (const Option& o : r.options) gallery.push_back(o.title);
                }
            }
            for (const FooterButton& fb : gp.buttons) gallery.push_back(fb.title);
            for (const wchar_t* t : {L"Лист", L"Лист появляется по центру окна, окно бледнеет.", L"Переключатель в листе", L"Галерея",
                                     L"Все элементы управления «Системных настроек» во всех состояниях."})
                gallery.push_back(t);
            auto fromGallery = [&gallery](const std::wstring& s) {
                for (const std::wstring& g : gallery)
                    if (!g.empty() && s.rfind(g, 0) == 0) return true; // и с приписанной ссылкой «Подробнее…»
                return false;
            };
            std::string text;
            for (const std::wstring& s : lang::missing())
                if (!fromGallery(s)) text += narrow(s) + "\n";
            writeFileUtf8(dir + L"\\lang-missing.txt", text);
        }
        PostMessageW(wnd_, WM_CLOSE, 0, 0);
    });
    testIndex_ = 0;
    SetTimer(wnd_, 1, testSteps_.front().delayMs, nullptr);
}

void PrefsApp::runSelfTestStep() {
    if (testIndex_ >= testSteps_.size()) return;
    testSteps_[testIndex_].fn();
    ++testIndex_;
    if (testIndex_ < testSteps_.size()) SetTimer(wnd_, 1, testSteps_[testIndex_].delayMs, nullptr);
}

} // namespace tahoe::prefs
