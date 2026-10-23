// Панели TahoeShell: «Рабочий стол и Dock», «Строка меню» (с Пунктом управления — как в Tahoe), Spotlight.
// Строки — как на Mac пользователя [M] s5, s7; чего TahoeShell не умеет — нет (docs/settings-app.md → каталог)
#include "core/Log.h"
#include "core/Paths.h"
#include "platform/Autostart.h"
#include "render/Draw2D.h"
#include "settings/PrefsBuild.h"
#include "settings/WinSettings.h"
#include "ui/Controls.h"

namespace tahoe::prefs {

using namespace b;

namespace {

// Запись во время перетаскивания ползунка — не чаще раза в 40 мс (оболочка перечитывает настройки на каждую)
bool throttle(bool final) {
    static ULONGLONG last = 0;
    const ULONGLONG now = GetTickCount64();
    if (!final && now - last < 40) return false;
    last = now;
    return true;
}

std::wstring trayCachePath() { return appDataDir() + L"\\settings-tray.json"; }

// Браузеры, зарегистрированные в Windows (Clients\StartMenuInternet), и текущий браузер по умолчанию
struct Browser {
    std::wstring key, name, exe;
};

std::vector<Browser> browsers() {
    std::vector<Browser> out;
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        for (const std::wstring& k : win::regSubkeys(root, L"SOFTWARE\\Clients\\StartMenuInternet")) {
            if (std::any_of(out.begin(), out.end(), [&](const Browser& b) { return _wcsicmp(b.key.c_str(), k.c_str()) == 0; })) continue;
            const std::wstring base = L"SOFTWARE\\Clients\\StartMenuInternet\\" + k;
            Browser b;
            b.key = k;
            b.name = win::regString(root, base.c_str(), nullptr, k);
            std::wstring cmd = win::regString(root, (base + L"\\shell\\open\\command").c_str(), nullptr);
            if (!cmd.empty() && cmd.front() == L'"') cmd = cmd.substr(1, cmd.find(L'"', 1) - 1);
            b.exe = cmd;
            out.push_back(b);
        }
    }
    return out;
}

std::wstring defaultBrowserProgId() {
    return win::regString(HKEY_CURRENT_USER,
                          L"Software\\Microsoft\\Windows\\Shell\\Associations\\UrlAssociations\\https\\UserChoice", L"ProgId");
}

std::string defaultBrowserKey() {
    const std::wstring prog = toLower(defaultBrowserProgId());
    // ProgId браузера → его ключ в StartMenuInternet (по пути exe в команде открытия ProgId)
    std::wstring cmd = win::regString(HKEY_CLASSES_ROOT, (prog + L"\\shell\\open\\command").c_str(), nullptr);
    cmd = toLower(cmd);
    for (const Browser& b : browsers()) {
        const std::wstring exe = toLower(b.exe);
        if (!exe.empty() && cmd.find(exe) != std::wstring::npos) return narrow(b.key);
        const std::wstring k = toLower(b.key);
        if (prog.find(k.substr(0, std::min<size_t>(k.size(), 6))) != std::wstring::npos) return narrow(b.key);
    }
    if (prog.find(L"chrome") != std::wstring::npos) return "Google Chrome";
    if (prog.find(L"msedge") != std::wstring::npos) return "Microsoft Edge";
    return narrow(prog);
}

} // namespace

void registerShellPanes(Registry& r) {
    // ───────────── Рабочий стол и Dock ─────────────
    r.page("dock", [](const Ctx& c) {
        const Theme& th = c.theme();
        const Motion& mo = c.motion();
        Page p;
        p.title = L"Рабочий стол и Dock";
        p.toolbarTitleAlways = true;
        p.helpUri = L"https://support.apple.com/ru-ru/guide/mac-help/mchlp1119/mac";

        // [M] s5: «Панель Dock» — два ползунка рядом: «Размер» и «Размер увеличения» (крайнее левое — «выкл.»)
        Row sizes;
        sizes.kind = Kind::SliderPair;
        sizes.id = "dock.size";
        sizes.title = L"Размер";
        sizes.minLabel = L"малый";
        sizes.maxLabel = L"большой";
        sizes.min = th.dock.minIconSize;
        sizes.max = th.dock.maxIconSize;
        sizes.number = [&th] { return (double)th.dock.iconSize; };
        sizes.setNumber = [c](double v, bool final) {
            if (throttle(final)) c.setUser("theme.dock.iconSize", Json(std::round(v)));
        };
        sizes.title2 = L"Размер увеличения";
        sizes.minLabel2 = L"выкл.  малый";
        sizes.maxLabel2 = L"большой";
        sizes.min2 = 0;
        sizes.max2 = 1;
        sizes.ticks = 2;  // [M] s5: точки делений — на концах «Размера» и в начале, середине, конце «Размера увеличения»
        sizes.ticks2 = 3;
        sizes.number2 = [&th] {
            if (!th.dock.magnification) return 0.0;
            return 0.08 + 0.92 * std::clamp((th.dock.magnifiedSize - th.dock.iconSize) / std::max(1.0, 128.0 - th.dock.iconSize), 0.0, 1.0);
        };
        sizes.setNumber2 = [c](double v, bool final) {
            if (!throttle(final)) return;
            if (v < 0.04) {
                c.setUser("theme.dock.magnification", Json(false));
                return;
            }
            const double icon = c.theme().dock.iconSize;
            const double size = icon + (128.0 - icon) * std::clamp((v - 0.08) / 0.92, 0.0, 1.0);
            if (!c.theme().dock.magnification) c.setUser("theme.dock.magnification", Json(true));
            c.setUser("theme.dock.magnifiedSize", Json(std::round(std::max(size, icon + 4))));
        };
        sizes.keywords = {"увеличение", "magnification", "размер dock"};
        p.groups.push_back(group({sizes}, L"Панель Dock"));

        p.groups.push_back(group({
            popup("dock.genie", L"Анимация окон, убираемых в Dock", {opt("true", L"Джинн"), opt("false", L"Простое уменьшение")},
                  [&mo] { return std::string(mo.dock.genie.enabled ? "true" : "false"); },
                  [c](const std::string& v) { c.setUser("motion.dock.genie.enabled", Json(v == "true")); }),
            toggle("dock.minimizeInto", L"Убирать окно в Dock в значок приложения", [&th] { return th.dock.minimizeIntoAppIcon; },
                   [c](bool on) { c.setUser("theme.dock.minimizeInto", Json(on ? "appIcon" : "dock")); }),
        }));
        p.groups.push_back(group({
            toggle("dock.autohide", L"Автоматически скрывать/показывать Dock", [&mo] { return mo.dock.autohide; },
                   [c](bool on) { c.setUser("motion.dock.autohide.enabled", Json(on)); }),
            toggle("dock.bounce", L"Анимировать открывающиеся программы", [&mo] { return mo.dock.launchBounce; },
                   [c](bool on) { c.setUser("motion.dock.launchBounce.enabled", Json(on)); }),
            toggle("dock.dots", L"Показывать индикаторы открытых программ", [&th] { return th.dock.showDots; },
                   [c](bool on) { c.setUser("theme.dock.showDots", Json(on)); }),
        }));
        // Только Windows: значки программ Windows (разной формы) и место под Dock для развёрнутых окон
        {
            Row style = popup("dock.iconStyle", L"Значки программ Windows",
                              {opt("auto", L"Авто"), opt("plate", L"На подложке"), opt("original", L"Как есть")},
                              [&th] {
                                  const IconStyle s = th.dock.iconStyle;
                                  return std::string(s == IconStyle::Plate ? "plate" : s == IconStyle::Original ? "original" : "auto");
                              },
                              [c](const std::string& v) { c.setUser("theme.dock.iconStyle", Json(v)); },
                              L"Значки Windows бывают любой формы — на подложке они становятся сквирклами, как в macOS.");
            p.groups.push_back(group({
                toggle("dock.reserve", L"Развёрнутые окна не заходят под Dock", [&th] { return th.dock.reserveSpace; },
                       [c](bool on) { c.setUser("theme.dock.reserveSpace", Json(on)); }),
                style,
            }));
        }

        // Рабочий стол [M] s5 «Рабочий стол и Постановщик» (Постановщика в Windows нет)
        Row items;
        items.kind = Kind::Checks;
        items.id = "desktop.items";
        items.title = L"Показывать объекты";
        items.options = {opt("desktop", L"На Рабочем столе")};
        items.checksGet = {[] { return win::regDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", L"HideIcons", 0) == 0; }};
        items.checksSet = {[c](bool on) {
            // Значки рабочего стола — через оболочку (вид Проводника), без неё — ключ Проводника
            if (!c.shell(std::string("{\"cmd\":\"desktopIcons\",\"hidden\":") + (on ? "false" : "true") + "}"))
                win::setRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", L"HideIcons", on ? 0 : 1);
        }};
        items.keywords = {"значки рабочего стола", "icons"};
        p.groups.push_back(group(
            {items,
             toggle("desktop.menu", L"Меню рабочего стола в стиле macOS", [&th] { return th.desktopMenu; },
                    [c](bool on) { c.setUser("theme.desktopMenu", Json(on)); },
                    L"Правый клик по рабочему столу и значкам открывает меню Finder. Полное меню Windows — в его пункте «Показать "
                    L"дополнительные параметры» или по Shift + правый клик.")},
            L"Рабочий стол"));

        // Веб-браузер по умолчанию [M] s5 — выбор подтверждает Windows (браузер по умолчанию защищён от программ)
        {
            std::vector<Option> opts;
            for (const auto& br : browsers()) {
                Option o = opt(narrow(br.key), br.name);
                if (!br.exe.empty()) o.icon = Icon::img(br.exe);
                opts.push_back(o);
            }
            Row browser = popup("browser", L"Веб-браузер по умолчанию", opts, [] { return defaultBrowserKey(); },
                                [c](const std::string& key) {
                                    // Windows не даёт программам менять браузер по умолчанию: открываем его страницу в «Параметрах»
                                    c.openWindows(L"ms-settings:defaultapps?registeredAppMachine=" + widen(key));
                                });
            browser.keywords = {"браузер", "browser", "chrome", "edge"};
            p.groups.push_back(group({browser}));
        }

        // Окна: привязка к краям (Snap Windows), перезапуск программ при входе
        const wchar_t* adv = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
        p.groups.push_back(group(
            {toggle("windows.restart", L"Закрывать окна при завершении приложения",
                    [] { return win::regDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", L"RestartApps", 0) == 0; },
                    [](bool on) {
                        win::setRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", L"RestartApps", on ? 0 : 1);
                    },
                    L"Когда этот параметр включен, Windows не открывает при входе программы, которые были открыты при выходе.")},
            L"Окна"));
        p.groups.push_back(group({
            toggle("snap", L"Перетягивать окна к левому или правому краю экрана, чтобы создать плитки",
                   [] { return win::spiBool(SPI_GETWINARRANGING); },
                   [](bool on) { win::setSpi(SPI_SETWINARRANGING, on ? TRUE : FALSE); }),
            toggle("snap.flyout", L"Показывать варианты плиток при наведении на кнопку «Развернуть»",
                   [adv] { return win::regDword(HKEY_CURRENT_USER, adv, L"EnableSnapAssistFlyout", 1) != 0; },
                   [adv](bool on) {
                       win::setRegDword(HKEY_CURRENT_USER, adv, L"EnableSnapAssistFlyout", on ? 1 : 0);
                       win::broadcastSetting(L"TraySettings");
                   }),
            toggle("snap.bar", L"Показывать варианты плиток при перетягивании окна к верхнему краю экрана",
                   [adv] { return win::regDword(HKEY_CURRENT_USER, adv, L"EnableSnapBar", 1) != 0; },
                   [adv](bool on) {
                       win::setRegDword(HKEY_CURRENT_USER, adv, L"EnableSnapBar", on ? 1 : 0);
                       win::broadcastSetting(L"TraySettings");
                   }),
            toggle("snap.assist", L"Предлагать окна для соседней плитки", [adv] { return win::regDword(HKEY_CURRENT_USER, adv, L"SnapAssist", 1) != 0; },
                   [adv](bool on) {
                       win::setRegDword(HKEY_CURRENT_USER, adv, L"SnapAssist", on ? 1 : 0);
                       win::broadcastSetting(L"TraySettings");
                   }),
        }));
        return p;
    });

    // ───────────── Строка меню (и Пункт управления — в Tahoe он здесь) ─────────────
    r.page("menubar", [](const Ctx& c) {
        const Theme& th = c.theme();
        Page p;
        p.title = L"Строка меню";
        p.toolbarTitleAlways = true;
        p.helpUri = L"https://support.apple.com/ru-ru/guide/mac-help/mchlad96d366/mac";
        p.groups.push_back(group({
            toggle("menubar.background", L"Показывать фон строки меню", [&th] { return th.menuBar.glassBackground; },
                   [c](bool on) { c.setUser("theme.menuBar.background", Json(on ? "glass" : "transparent")); }),
            toggle("menubar.all", L"Строка меню на всех мониторах", [&th] { return th.menuBar.allMonitors; },
                   [c](bool on) { c.setUser("theme.menuBar.allMonitors", Json(on)); }),
            popup("menubar.shortcuts", L"Сочетания клавиш в меню", {opt("mac", L"Как в Mac (⌘)"), opt("windows", L"Как в Windows (Ctrl)")},
                  [&th] { return std::string(th.menu.macShortcuts ? "mac" : "windows"); },
                  [c](const std::string& v) { c.setUser("theme.menu.shortcutStyle", Json(v)); }),
        }));

        // [M] s5: «Элементы управления строкой меню» — карточка: описание, под ним кнопка слева, справа рисунок
        {
            Row card;
            card.kind = Kind::Custom;
            card.id = "controls.add";
            card.title = L"Добавить элементы управления…";
            card.desc = L"Элементы управления системой и приложениями можно отображать и в Пункте управления, и в строке меню.";
            card.keywords = {"пункт управления", "элементы управления"};
            PrefsWindow* win = c.win;
            card.height = [win](float) { return win->pt(win->T().cardHeight); };
            auto buttonRect = [win](RectF row) {
                const auto& t = win->T();
                const float w = std::ceil(design().measure(win->font(t.buttonTextSize), L"Добавить элементы управления…")) + win->pt(t.buttonPadH) * 2;
                return RectF{row.x + win->pt(t.rowInset), row.y + win->pt(t.cardButtonY), w, win->pt(t.buttonHeight)};
            };
            card.draw = [buttonRect](DrawCtx& d) {
                PrefsWindow& w = *d.win;
                const auto& t = w.T();
                const PrefsColors& C = w.C();
                auto P = [&](float v) { return w.pt(v); };
                const RectF r = d.rect;
                // Рисунок справа — внутри скругления карточки
                if (auto geo = makeContinuousRect(w.device()->d2dFactory.Get(), toD2D(r), P(t.groupRadius), w.config()->theme().cornerExponent)) {
                    ComPtr<ID2D1Layer> layer;
                    d.d2d->CreateLayer(&layer);
                    d.d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), geo.Get()), layer.Get());
                    const Color tile{C.label.r, C.label.g, C.label.b, C.label.a * 0.105f}; // 218 на 246
                    const Color white{C.windowBackground.r, C.windowBackground.g, C.windowBackground.b, 1};
                    const float right = r.right() - P(t.cardArtRight);
                    // Полоса строки меню: растворяется влево
                    {
                        const float x0 = r.right() - P(200), x1 = r.right() - P(150);
                        D2D1_GRADIENT_STOP stops[2] = {{0, toD2D(Color{tile.r, tile.g, tile.b, 0})}, {1, toD2D(tile)}};
                        ComPtr<ID2D1GradientStopCollection> coll;
                        ComPtr<ID2D1LinearGradientBrush> grad;
                        if (SUCCEEDED(d.d2d->CreateGradientStopCollection(stops, 2, &coll)) &&
                            SUCCEEDED(d.d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(x0, 0), D2D1::Point2F(x1, 0)),
                                                                       coll.Get(), &grad)))
                            d.d2d->FillRectangle(D2D1::RectF(x0, r.y, r.right(), r.y + P(t.cardStrip)), grad.Get());
                        for (int i = 0; i < 7; ++i)
                            d.d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(right - P(84) + i * P(8.6f), r.y + P(5)), P(2.4f), P(2.4f)), w.brush(white));
                        w.fillRound(d.d2d, RectF{right - P(28), r.y + P(3.5f), P(28), P(3)}, P(1.5f), white);
                    }
                    // Плитки Пункта управления: столбцы по 17 через 3, крупная плитка 37 × 37
                    const float u = P(17), g = P(3), x0 = right - u * 4 - g * 3, y0 = r.y + P(13);
                    auto pill = [&](float x, float y) {
                        w.fillRound(d.d2d, RectF{x, y, u * 2 + g, u}, u / 2, tile);
                        d.d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + u / 2, y + u / 2), u * 0.3f, u * 0.3f), w.brush(white));
                        w.fillRound(d.d2d, RectF{x + u * 0.95f, y + u * 0.36f, u * 0.6f, P(1.6f)}, P(0.8f), white);
                        w.fillRound(d.d2d, RectF{x + u * 0.95f, y + u * 0.58f, u * 0.75f, P(1.6f)}, P(0.8f), white);
                    };
                    auto dot = [&](float x, float y) { d.d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + u / 2, y + u / 2), u / 2, u / 2), w.brush(tile)); };
                    pill(x0, y0);
                    {
                        const RectF big{x0 + (u + g) * 2, y0, u * 2 + g, u * 2 + g};
                        w.fillRound(d.d2d, big, P(8), tile);
                        w.fillRound(d.d2d, RectF{big.x + P(4), big.y + P(4), P(13), P(13)}, P(3.5f), white);
                        for (int k = 0; k < 3; ++k) w.fillRound(d.d2d, RectF{big.x + P(20), big.y + P(6) + k * P(4), P(12), P(1.6f)}, P(0.8f), white);
                    }
                    dot(x0, y0 + u + g);
                    dot(x0 + u + g, y0 + u + g);
                    pill(x0, y0 + (u + g) * 2);
                    dot(x0 + (u + g) * 2, y0 + (u + g) * 2);
                    dot(x0 + (u + g) * 3, y0 + (u + g) * 2);
                    w.fillRound(d.d2d, RectF{x0, y0 + (u + g) * 3, u * 4 + g * 3, u}, u / 2, tile);
                    d.d2d->PopLayer();
                }
                // Описание и кнопка
                const std::wstring text =
                    L"Элементы управления системой и приложениями можно отображать и в Пункте управления, и в строке меню.";
                if (auto lay = w.wrapped(w.font(t.descSize), text, P(t.cardTextWidth), P(t.descLine))) {
                    d.d2d->DrawTextLayout(D2D1::Point2F(r.x + P(t.rowInset), r.y + P(t.cardTextY) - P(t.descLine) / 2), lay.Get(), w.brush(C.secondaryLabel));
                }
                const RectF b = buttonRect(r);
                w.fillRound(d.d2d, b, b.h / 2, d.pressed ? C.buttonPressed : C.button);
                design().drawText(d.d2d, w.font(t.buttonTextSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center), L"Добавить элементы управления…", toD2D(b),
                                  w.brush(C.buttonText));
            };
            card.mouse = [buttonRect, win, c](UINT msg, float x, float y) {
                if (msg != WM_LBUTTONUP) return false;
                const RectF b = buttonRect(RectF{0, 0, 0, 0});
                if (!RectF{b.x - win->pt(4), b.y - win->pt(4), b.w + win->pt(8), b.h + win->pt(8)}.contains(x, y)) return false;
                if (!c.shell("{\"cmd\":\"editControls\"}"))
                    c.alert(L"TahoeShell не запущен", L"Элементы управления меняются в Пункте управления TahoeShell. Запустите TahoeShell и повторите.",
                            {{L"OK", {}, true, true}});
                return true;
            };
            p.groups.push_back(group({card}, L"Элементы управления строкой меню"));
        }

        // Список элементов с флажками: флажок — элемент в строке меню (справа от значков трея)
        {
            std::vector<Row> rows;
            Row clock = check("clock", L"Часы", {}, {}, Icon::sym("clock.fill", Color{0.97f, 0.97f, 0.98f, 1}, Color{0.25f, 0.25f, 0.27f, 1}, 0.72f));
            clock.checkHidden = true; // [M] s5: часы всегда в строке меню — без флажка, «Настройки часов…» справа
            clock.value = L"Настройки часов…";
            clock.action = [c] {
                // [M] s5: «Настройки часов…» — лист с параметрами часов строки меню
                Sheet s;
                s.title = L"Часы";
                const std::wstring df = c.theme().menuBar.dateFormat;
                std::vector<Row> rows2;
                rows2.push_back(popup("clock.date", L"Показывать дату", {opt("always", L"Всегда"), opt("never", L"Никогда")},
                                      [df] { return std::string(df.empty() ? "never" : "always"); },
                                      [c](const std::string& v) {
                                          const bool wd = c.theme().menuBar.dateFormat.find(L"ddd") != std::wstring::npos;
                                          c.setUser("theme.menuBar.dateFormat", Json(v == "never" ? (wd ? "ddd" : "") : (wd ? "ddd d MMM" : "d MMM")));
                                      }));
                rows2.push_back(toggle("clock.weekday", L"Показывать день недели",
                                       [c] { return c.theme().menuBar.dateFormat.find(L"ddd") != std::wstring::npos; },
                                       [c](bool on) {
                                           const bool date = c.theme().menuBar.dateFormat.find(L"MMM") != std::wstring::npos;
                                           c.setUser("theme.menuBar.dateFormat", Json(on ? (date ? "ddd d MMM" : "ddd") : (date ? "d MMM" : "")));
                                       }));
                rows2.push_back(toggle("clock.24", L"24-часовой формат времени",
                                       [] {
                                           wchar_t buf[80] = {};
                                           GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SSHORTTIME, buf, 80);
                                           return wcschr(buf, L'H') != nullptr;
                                       },
                                       [](bool on) {
                                           // Формат времени Windows (тот же, что в «Параметрах → Время и язык»)
                                           SetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_SSHORTTIME, on ? L"HH:mm" : L"h:mm tt");
                                           SetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_STIMEFORMAT, on ? L"HH:mm:ss" : L"h:mm:ss tt");
                                           win::broadcastSetting(L"intl");
                                       }));
                s.groups.push_back(group(rows2));
                s.buttons.push_back({L"Готово", {}, true, true});
                c.sheet(std::move(s));
            };
            clock.keywords = {"часы", "дата", "время", "clock"};
            rows.push_back(clock);
            const auto& list = th.menuBar.controls;
            for (const ControlInfo& ci : controlCatalog()) {
                const std::string key = ci.key;
                Icon ic = icon(ci.symbol, tint::gray);
                for (const ControlCategory& cat : controlCategories())
                    if (std::string(cat.key) == ci.category) {
                        ic.tint = cat.tint;
                        ic.glyph = cat.glyph;
                    }
                Row row = check("mb." + key, ci.title, [&list, key] { return std::find(list.begin(), list.end(), key) != list.end(); },
                                [c, key](bool on) {
                                    std::vector<std::string> l = c.theme().menuBar.controls;
                                    const auto it = std::find(l.begin(), l.end(), key);
                                    if (on && it == l.end()) l.push_back(key);
                                    if (!on && it != l.end()) l.erase(it);
                                    Json arr = Json::array();
                                    for (const std::string& k : l) arr.push(Json(k));
                                    c.setUser("theme.menuBar.controls", std::move(arr));
                                },
                                ic);
                row.kind = Kind::Check;
                rows.push_back(row);
            }
            p.groups.push_back(group(rows));
        }
        p.groups.push_back(group({button("cc.reset", L"Пункт управления", L"Вернуть стандартный набор", [c] {
            Json arr = Json::array();
            for (const ModuleSlot& s : ControlCenterTheme{}.modules) arr.push(Json(s.id));
            c.setUser("theme.controlCenter.modules", std::move(arr));
        })}));

        // [M] s5: «Разрешить в строке меню» — значки программ (трей Windows) с переключателями
        {
            // Список значков отдаёт оболочка (у неё — трей), закрепление — тоже через неё
            c.shell("{\"cmd\":\"exportTray\",\"path\":\"" + narrow([] {
                        std::wstring s = trayCachePath();
                        std::wstring e;
                        for (wchar_t ch : s) e += ch == L'\\' ? L"\\\\" : std::wstring(1, ch);
                        return e;
                    }()) + "\"}");
            bool ok = false;
            Json tray = Json::parse(readFileUtf8(trayCachePath(), &ok));
            std::vector<Row> rows;
            if (ok)
                for (const Json& i : tray["icons"].items()) {
                    const std::string key = i["key"].str("");
                    const std::wstring name = widen(i["name"].str(""));
                    const bool pinned = i["pinned"].boolean();
                    Row row = toggle("tray." + key, name, [pinned] { return pinned; },
                                     [c, key](bool on) {
                                         c.shell("{\"cmd\":\"trayPin\",\"key\":\"" + key + "\",\"on\":" + (on ? "true" : "false") + "}");
                                         c.refresh();
                                     });
                    const std::wstring png = widen(i["png"].str(""));
                    if (!png.empty()) row.icon = Icon::img(png);
                    else row.icon = icon("app.fill", tint::gray);
                    rows.push_back(row);
                }
            if (rows.empty())
                rows.push_back(text("tray.none", c.shellRunning() ? L"Нет значков программ." : L"Значки программ видны, когда TahoeShell запущен."));
            Group g = group(rows, L"Разрешить в строке меню",
                            L"Приложения могут добавлять объекты в строку меню, чтобы обеспечивать доступ к дополнительным функциям, например "
                            L"запуску утилит или выполнению задач, когда приложение не открыто. Если выключить объект строки меню, он будет "
                            L"в полосе под стрелкой рядом со значками.");
            p.groups.push_back(g);
        }
        p.groups.push_back(group({
            popup("tray.style", L"Значки в строке меню", {opt("monochrome", L"Одноцветные"), opt("color", L"Цветные")},
                  [&th] { return std::string(th.menuBar.trayMonochrome ? "monochrome" : "color"); },
                  [c](const std::string& v) { c.setUser("theme.menuBar.trayIcons", Json(v)); }),
            popup("tray.popup", L"Значки в полосе под стрелкой",
                  {opt("menuBar", L"Как в строке меню"), opt("monochrome", L"Одноцветные"), opt("color", L"Цветные")},
                  [&th] {
                      const auto m = th.trayPopup.icons;
                      return std::string(m == TrayPopupTheme::Icons::Monochrome ? "monochrome" : m == TrayPopupTheme::Icons::Color ? "color" : "menuBar");
                  },
                  [c](const std::string& v) { c.setUser("theme.trayPopup.icons", Json(v)); }),
        }));
        return p;
    });

    // ───────────── Spotlight ─────────────
    r.page("spotlight", [](const Ctx& c) {
        const Theme& th = c.theme();
        Page p;
        p.title = L"Spotlight";
        p.helpUri = L"https://support.apple.com/ru-ru/guide/mac-help/mchlp1008/mac";
        p.groups.push_back(group({[&] {
            Row h;
            h.kind = Kind::HeaderRow;
            h.id = "spotlight.header";
            h.title = L"Spotlight";
            h.icon = icon("magnifyingglass", tint::blue);
            h.desc = L"Spotlight помогает быстро находить приложения, документы, настройки, папки и файлы на компьютере, считать и выполнять действия.";
            return h;
        }()}));
        std::vector<Option> keys;
        for (const wchar_t* k : {L"Alt+Space", L"Ctrl+Alt+Space", L"Alt+Shift+Space", L"Ctrl+Shift+Space", L"Win+Alt+Space"})
            keys.push_back(opt(narrow(k), k));
        p.groups.push_back(group({popup("spotlight.hotkey", L"Сочетание клавиш", keys, [&th] { return narrow(th.spotlightHotkey); },
                                        [c](const std::string& v) { c.setUser("theme.spotlight.hotkey", Json(v)); },
                                        L"Если сочетание занято другой программой (Raycast, PowerToys Run), Spotlight берёт следующее свободное.")}));
        // [M] s5 «Результаты из буфера обмена» — журнал буфера обмена Windows (Win+V)
        p.groups.push_back(group({toggle("clipboard", L"Результаты из буфера обмена",
                                         [] { return win::regDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Clipboard", L"EnableClipboardHistory", 0) != 0; },
                                         [](bool on) {
                                             win::setRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Clipboard", L"EnableClipboardHistory", on ? 1 : 0);
                                         },
                                         L"Журнал буфера обмена Windows хранит последние скопированные объекты — его открывает Win+V. "
                                         L"В нём может оказаться личная и конфиденциальная информация.")}));
        // [M] s5 «Системные результаты» — что Spotlight показывает (значок, название, переключатель)
        {
            struct Kind2 {
                const char* key;
                const wchar_t* title;
                Icon ic;
                bool on;
            };
            const auto& r = th.spotlightResults;
            const Kind2 kinds[] = {{"apps", L"Приложения", icon("square.grid.2x2.fill", tint::blue, 0.56f), r.apps},
                                   {"settings", L"Системные настройки", icon("tahoe.gear", tint::gray), r.settings},
                                   {"actions", L"Действия", icon("bolt.fill", tint::orange, 0.58f), r.actions},
                                   {"folders", L"Папки", icon("folder.fill", tint::cyan, 0.58f), r.folders},
                                   {"files", L"Файлы", icon("doc.fill", tint::gray, 0.58f), r.files},
                                   {"calc", L"Калькулятор", icon("plus.forwardslash.minus", tint::orange, 0.58f), r.calc}};
            std::vector<Row> rows;
            for (const Kind2& k : kinds) {
                const std::string key = k.key;
                const bool on = k.on;
                Row row = toggle("spotlight.res." + key, k.title, [on] { return on; },
                                 [c, key](bool v) { c.setUser("theme.spotlight.results." + key, Json(v)); });
                row.icon = k.ic;
                rows.push_back(row);
            }
            p.groups.push_back(group(rows, L"Системные результаты", L"Выберите, что Spotlight показывает в результатах поиска."));
        }
        return p;
    });
}

} // namespace tahoe::prefs
