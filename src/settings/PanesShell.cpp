// Панели TahoeShell: «Рабочий стол и Dock», «Строка меню» (с Пунктом управления — как в Tahoe), Spotlight.
// Строки — как на Mac пользователя [M] s5, s7; чего TahoeShell не умеет — нет (docs/settings-app.md → каталог)
#include "core/Log.h"
#include "finder/FinderLink.h"
#include "core/Paths.h"
#include "platform/Autostart.h"
#include "platform/SystemOverrides.h"
#include "render/Draw2D.h"
#include "settings/PrefsBuild.h"
#include "settings/MotionCard.h"
#include "core/Lang.h"
#include "settings/WinSettings.h"
#include "ui/Controls.h"

namespace tahoe::prefs {

using namespace b;

namespace {

// Команда оболочке во время перетаскивания ползунка — не чаще раза в 16 мс (кадр 60 Гц)
bool throttle(bool final) {
    static ULONGLONG last = 0;
    const ULONGLONG now = GetTickCount64();
    if (!final && now - last < 16) return false;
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

// «Активные углы…» [M] s8 #17940–18060: лист без заголовка — четыре кнопки выбора вокруг картинки рабочего стола
// (кнопки 308 × 24 в 13 от краёв группы, ряды — 25 и 71 от её верха; картинка 98 × 68 по центру, с уголками) и «Готово».
// Действия выполняет оболочка (app/WindowActions.cpp); чего у Windows нет — пункт недоступен
void hotCornersSheet(const Ctx& c) {
    auto options = std::make_shared<std::vector<Option>>(std::vector<Option>{
        opt("missionControl", L"Mission Control"), opt("appWindows", L"Окна приложения"), opt("desktop", L"Рабочий стол"),
        opt("notifications", L"Центр уведомлений"), opt("apps", L"Приложения", true), opt("quickNote", L"Короткая заметка", true),
        opt("screensaver", L"Запустить заставку", true), opt("noScreensaver", L"Отключить заставку"),
        opt("displaySleep", L"Перевести дисплей в режим сна", true), opt("lock", L"Блокировка экрана", true), opt("", L"-", true)});
    for (Option& o : *options)
        if (o.key == "quickNote") o.enabled = false; // заметок у Windows нет; «Окна приложения» — своё (ui/AppExpose)
    PrefsWindow* win = c.win;
    const auto& T = win->T();
    // Клетки: 0 — левый верхний, 1 — правый верхний, 2 — левый нижний, 3 — правый нижний
    auto cell = [win, &T](RectF row, int i) {
        const float w = win->pt(T.cornerPopupWidth), h = win->pt(T.cornerPopupHeight), inset = win->pt(T.cornerPopupInset);
        const float x = (i % 2 == 0) ? row.x + inset : row.right() - inset - w;
        const float cy = row.y + win->pt(i < 2 ? T.cornerRow1 : T.cornerRow2);
        return RectF{x, cy - h / 2, w, h};
    };
    auto titleOf = [options](const std::string& key) {
        for (const Option& o : *options)
            if (o.key == key) return o.title;
        return std::wstring(L"-");
    };
    Row grid;
    grid.kind = Kind::Custom;
    grid.id = "corners";
    grid.height = [win, &T](float) { return win->pt(T.cornerRowHeight); };
    grid.draw = [c, cell, titleOf](DrawCtx& d) {
        PrefsWindow& w = *d.win;
        const auto& T = w.T();
        const PrefsColors& C = w.C();
        for (int i = 0; i < 4; ++i) {
            const RectF r = cell(d.rect, i);
            w.fillRound(d.d2d, r, w.pt(T.cornerPopupRadius), C.button);
            design().drawText(d.d2d, w.font(T.textSize), titleOf(c.theme().hotCorners[(size_t)i]),
                              D2D1::RectF(r.x + w.pt(10), r.y, r.right() - w.pt(24), r.bottom()), w.brush(C.label));
            design().drawSymbol(d.d2d, "chevron.up.chevron.down", D2D1::Point2F(r.right() - w.pt(13), r.cy()), w.pt(T.popupGlyph),
                                w.brush(C.label), DWRITE_FONT_WEIGHT_SEMI_BOLD);
        }
        // Картинка рабочего стола (как обои «Обоев»), в углах — белые уголки с тёмной кромкой
        const RectF pic{d.rect.cx() - w.pt(T.cornerPictureWidth) / 2, d.rect.cy() - w.pt(T.cornerPictureHeight) / 2, w.pt(T.cornerPictureWidth),
                        w.pt(T.cornerPictureHeight)};
        const std::wstring file = win::currentWallpaper();
        ID2D1Bitmap* bmp = file.empty() ? nullptr : w.imageFor(file);
        if (!bmp && !file.empty()) w.requestImage(file);
        const COLORREF dc = win::desktopColor();
        d.d2d->FillRectangle(toD2D(pic), w.brush(file.empty() ? Color{GetRValue(dc) / 255.0f, GetGValue(dc) / 255.0f, GetBValue(dc) / 255.0f, 1}
                                                              : C.wallTileFill));
        if (bmp) {
            const D2D1_SIZE_F bs = bmp->GetSize();
            const float k = std::max(pic.w / std::max(1.0f, bs.width), pic.h / std::max(1.0f, bs.height));
            const float bw = bs.width * k, bh = bs.height * k;
            d.d2d->PushAxisAlignedClip(toD2D(pic), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            const D2D1_RECT_F dst = D2D1::RectF(pic.cx() - bw / 2, pic.cy() - bh / 2, pic.cx() + bw / 2, pic.cy() + bh / 2);
            d.d2d->DrawBitmap(bmp, &dst, 1, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
            d.d2d->PopAxisAlignedClip();
        }
        const float s = w.pt(T.cornerMark);
        for (int i = 0; i < 4; ++i) {
            const float x = i % 2 == 0 ? pic.x : pic.right(), y = i < 2 ? pic.y : pic.bottom();
            const float dx = i % 2 == 0 ? s : -s, dy = i < 2 ? s : -s;
            ComPtr<ID2D1PathGeometry> tri;
            ComPtr<ID2D1GeometrySink> sink;
            if (FAILED(w.device()->d2dFactory->CreatePathGeometry(&tri)) || FAILED(tri->Open(&sink))) continue;
            sink->BeginFigure(D2D1::Point2F(x, y), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(x + dx, y));
            sink->AddLine(D2D1::Point2F(x, y + dy));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            d.d2d->FillGeometry(tri.Get(), w.brush(Color{1, 1, 1, 1}));
            d.d2d->DrawGeometry(tri.Get(), w.brush(Color{0, 0, 0, 0.6f}), std::max(1.0f, w.pt(0.75f)));
        }
    };
    grid.mouse = [c, cell, options](UINT msg, float x, float y) {
        if (msg != WM_LBUTTONDOWN) return false;
        PrefsWindow& w = *c.win;
        const RectF row{0, 0, w.pt(w.T().cornerSheetWidth) - w.pt(w.T().sheetPad) * 2, w.pt(w.T().cornerRowHeight)};
        for (int i = 0; i < 4; ++i) {
            const RectF r = cell(row, i);
            if (!r.contains(x, y)) continue;
            const std::string cur = c.theme().hotCorners[(size_t)i];
            // Меню ложится на кнопку: отмеченный пункт — на месте её текста (как у кнопок выбора)
            const auto& mt = w.config()->theme().menu;
            int idx = 0, seps = 0;
            for (size_t k = 0; k < options->size(); ++k) {
                if ((*options)[k].separatorBefore && k > 0) ++seps;
                if ((*options)[k].key == cur) {
                    idx = (int)k;
                    break;
                }
            }
            POINT cursor{};
            GetCursorPos(&cursor);
            const float itemY = w.pt(mt.paddingV) + idx * w.pt(mt.itemHeight) + seps * w.pt(mt.separatorHeight) + w.pt(mt.itemHeight) / 2;
            const POINT at{cursor.x - (LONG)std::lround(x - r.x) + (LONG)std::lround(w.pt(10) - w.pt(mt.textInset)),
                           cursor.y - (LONG)std::lround(y - r.cy()) - (LONG)std::lround(itemY)};
            w.popupMenu(*options, cur, [c, i](const std::string& key) {
                std::array<std::string, 4> list = c.theme().hotCorners;
                list[(size_t)i] = key;
                Json arr = Json::array();
                for (const std::string& k : list) arr.push(Json(k));
                c.setUser("theme.hotCorners", std::move(arr));
            }, at);
            return true;
        }
        return false;
    };
    grid.keywords = {"активные углы", "углы экрана", "hot corners"};
    Sheet s;
    s.width = T.cornerSheetWidth;
    s.groups.push_back(group({grid}));
    s.buttons.push_back({L"Готово", {}, true, true});
    c.sheet(std::move(s));
}

// «Сочетания клавиш…» [M] s8 #17220–17550: лист «Сочетания клавиш клавиатуры и мыши» с описанием; три группы — Mission
// Control, Окна приложения, Показывать Рабочий стол — по две кнопки выбора: клавиша и кнопка мыши; внизу подсказка и
// Назначения обрабатывает оболочка. Системная комбинация Win+Tab остаётся у Windows.
void missionShortcutsSheet(const Ctx& c) {
    std::vector<Option> keys = {opt("ctrl+up", L"\u2303\u2191"), opt("ctrl+down", L"\u2303\u2193")};
    for (int i = 1; i <= 12; ++i) keys.push_back(opt("f" + std::to_string(i), L"F" + std::to_wstring(i), i == 1));
    keys.push_back(opt("rshift", L"Правая клавиша Shift", true));
    keys.push_back(opt("rctrl", L"Правая клавиша Ctrl"));
    keys.push_back(opt("ralt", L"Правая клавиша Alt"));
    keys.push_back(opt("rwin", L"Правая клавиша Windows"));
    keys.push_back(opt("lshift", L"Левая клавиша Shift", true));
    keys.push_back(opt("lctrl", L"Левая клавиша Ctrl"));
    keys.push_back(opt("lalt", L"Левая клавиша Alt"));
    keys.push_back(opt("lwin", L"Левая клавиша Windows"));
    keys.push_back(opt("", L"-", true));
    const std::vector<Option> mouse = {opt("right", L"Вспомогательная кнопка мыши"), opt("middle", L"Кнопка мыши 3"),
                                       opt("x1", L"Кнопка мыши 4"), opt("x2", L"Кнопка мыши 5"), opt("", L"-", true)};
    static const char* names[3] = {"missionControl", "appWindows", "desktop"};
    static const wchar_t* titles[3] = {L"Mission Control", L"Окна приложения", L"Показывать Рабочий стол"};
    Sheet s;
    s.smallHeader = true;
    s.title = L"Сочетания клавиш клавиатуры и мыши";
    s.message = L"Одним нажатием клавиши можно просмотреть миниатюры всех открытых окон, а также скрыть все окна, чтобы найти на "
                L"Рабочем столе объект, который мог быть незаметен за другими объектами.";
    for (int i = 0; i < 3; ++i) {
        const std::string name = names[i];
        auto setPart = [c, name](int part, const std::string& v) {
            const auto& ms = c.theme().missionShortcuts[name == "missionControl" ? 0 : name == "appWindows" ? 1 : 2];
            Json arr = Json::array();
            arr.push(Json(part == 0 ? v : ms.key));
            arr.push(Json(part == 1 ? v : ms.mouse));
            c.setUser("theme.missionShortcuts." + name, std::move(arr));
        };
        const size_t idx = (size_t)i;
        Row head = info("ms.head." + name, titles[i], L"");
        head.bold = true;
        Row key = popup("ms.key." + name, L"Сочетание клавиш", keys, [c, idx] { return c.theme().missionShortcuts[idx].key; },
                        [setPart](const std::string& v) { setPart(0, v); });
        Row mo = popup("ms.mouse." + name, L"Сочетание клавиш для мыши", mouse, [c, idx] { return c.theme().missionShortcuts[idx].mouse; },
                       [setPart](const std::string& v) { setPart(1, v); });
        s.groups.push_back(group({head, key, mo}));
    }
    // [M] s8: подсказка — внутри последней группы, под её строками
    s.groups.back().rows.push_back(text("ms.note", L"Нажатие той же клавиши ещё раз возвращает окна. Клавиши ⌃↑ и F-клавиши заняты "
                                                   L"во многих программах — выбирайте сочетание, которое вам не мешает."));
    s.buttons.push_back({L"Готово", {}, true, true});
    c.sheet(std::move(s));
}

} // namespace

void registerDesktopBoard(Registry& r);
void registerShellPanes(Registry& r) {
    registerDesktopBoard(r);
    // ───────────── Рабочий стол и Dock ─────────────
    // [M] s8 #15240–18630 (тёмное): «Панель Dock» — ползунки размера и увеличения, расположение, анимация, двойное нажатие
    // на заголовок, «в значок приложения»; автоскрытие, анимация запуска, индикаторы; «Рабочий стол и Постановщик»;
    // браузер; «Окна» (плитки); «Mission Control»; внизу «Активные углы…» и «?». Чего у Windows нет (Постановщик,
    // вкладки документов, Spaces) — строк нет (docs/architecture.md → «Отличия от macOS»)
    r.page("dock", [](const Ctx& c) {
        const Theme& th = c.theme();
        const Motion& mo = c.motion();
        Page p;
        p.title = L"Рабочий стол и Dock";
        p.toolbarTitleAlways = true;
        p.helpUri = appleHelp(L"mchlp1119");

        // Пока ползунок тянут, Dock меняется сразу — в памяти оболочки (команда dockLive); в файл — когда отпустили
        auto dockLive = [c](double icon, bool mag, double magSize) {
            char buf[160];
            snprintf(buf, sizeof(buf), "{\"cmd\":\"dockLive\",\"iconSize\":%.1f,\"magnification\":%s,\"magnifiedSize\":%.1f}", icon,
                     mag ? "true" : "false", magSize);
            c.shell(buf);
        };
        // «Размер увеличения»: крайнее левое — выкл., дальше — от чуть больше значка до 128
        auto magSizeFor = [](double v, double icon) { return std::max(icon + 4, icon + (128.0 - icon) * std::clamp((v - 0.08) / 0.92, 0.0, 1.0)); };

        // [M] s5, s8: «Панель Dock» — два ползунка рядом: «Размер» и «Размер увеличения» (крайнее левое — «выкл.»)
        Row sizes;
        sizes.kind = Kind::SliderPair;
        sizes.id = "dock.size";
        sizes.title = L"Размер";
        sizes.minLabel = L"малый";
        sizes.maxLabel = L"большой";
        sizes.min = th.dock.minIconSize;
        sizes.max = th.dock.maxIconSize;
        sizes.number = [&th] { return (double)th.dock.iconSize; };
        sizes.setNumber = [c, dockLive](double v, bool final) {
            const auto& d = c.theme().dock;
            if (!final) {
                if (throttle(false)) dockLive(v, d.magnification, std::max<double>(d.magnifiedSize, v));
                return;
            }
            c.setUser("theme.dock.iconSize", Json(std::round(v)));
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
        sizes.setNumber2 = [c, dockLive, magSizeFor](double v, bool final) {
            const auto& d = c.theme().dock;
            const bool mag = v >= 0.04;
            const double size = mag ? magSizeFor(v, d.iconSize) : (double)d.magnifiedSize;
            if (!final) {
                if (throttle(false)) dockLive(d.iconSize, mag, size);
                return;
            }
            // Оба значения — одной записью: каждая запись перестраивает страницу
            if (mag) c.setUsers({{"theme.dock.magnification", Json(true)}, {"theme.dock.magnifiedSize", Json(std::round(size))}});
            else c.setUser("theme.dock.magnification", Json(false));
        };
        sizes.keywords = {"увеличение", "magnification", "размер dock"};

        // [M] s8: «Расположение Dock на экране — Слева / Внизу / Справа»
        Row position = popup("dock.position", L"Расположение Dock на экране", {opt("left", L"Слева"), opt("bottom", L"Внизу"), opt("right", L"Справа")},
                             [&th] {
                                 return std::string(th.dock.position == DockEdge::Left    ? "left"
                                                    : th.dock.position == DockEdge::Right ? "right"
                                                                                          : "bottom");
                             },
                             [c](const std::string& v) { c.setUser("theme.dock.position", Json(v)); });
        position.keywords = {"положение", "слева", "справа", "position"};
        // [M] s8: двойное нажатие на строку заголовка любого окна — делает оболочка (хук мыши, app/WindowActions.cpp)
        Row title = popup("windows.titleDoubleClick", L"Действие при двойном нажатии на строку заголовка окна",
                          {opt("fill", L"Заполнить экран"), opt("zoom", L"Увеличить окно"), opt("minimize", L"Убрать окно в Dock"),
                           opt("none", L"Без действия")},
                          [&th] { return th.titleDoubleClick; }, [c](const std::string& v) { c.setUser("theme.titleDoubleClick", Json(v)); });
        title.keywords = {"двойное нажатие", "заголовок", "развернуть", "title bar"};
        // [M] s8: ползунки — своя группа под заголовком «Панель Dock», кнопки выбора — следующая
        p.groups.push_back(group({sizes}, L"Панель Dock"));
        p.groups.push_back(group({position}));
        p.groups.back().rows.push_back(
            popup("dock.genie", L"Анимация окон, убираемых в Dock", {opt("true", L"Джинн"), opt("false", L"Простое уменьшение")},
                  [&mo] { return std::string(mo.dock.genie.enabled ? "true" : "false"); },
                  [c](const std::string& v) { c.setUser("motion.dock.genie.enabled", Json(v == "true")); }));
        Row closing = popup("window.closeStyle", L"Анимация закрытия окон",
                            {opt("classic", L"Стандартная"), opt("dissolve", L"Растворение"), opt("depth", L"В глубину"),
                             opt("lift", L"Мягкий подъём"), opt("tube", L"Кинескоп"), opt("none", L"Без анимации")},
                            [&mo] { return mo.windowTransition.closeStyle; },
                            [c](const std::string& v) { c.setUser("motion.windowTransition.closeStyle", Json(v)); c.win->playSample("close"); });
        closing.keywords = {"закрытие", "анимация", "исчезновение", "растворение", "подъём", "в глубину", "кинескоп", "телевизор", "close windows", "fade", "depth", "lift", "crt"};
        p.groups.back().rows.push_back(std::move(closing));
        p.groups.back().rows.push_back(closeMotionCard(c));
        Row moreEffects=nav("window.motion",L"Окна и движение",icon("play.fill",tint::indigo),"dock/motion");
        moreEffects.keywords={"анимация","открытие","разворот","эффекты","тема","движение","motion","animations"};
        p.groups.back().rows.push_back(std::move(moreEffects));
        if (!mo.windowTransition.enabled || mo.windowTransition.closeDuration <= 0)
            p.groups.back().rows.push_back(action("window.enableMotion",L"Включить анимации окон",icon("play.fill",tint::blue),
                [c] { c.setUsers({{"motion.windowTransition.enabled",Json(true)},{"motion.windowTransition.closeDuration",Json(0.165)}}); }));
        if (!windowMotionAllowed() || !mo.windowTransition.respectWindows)
            p.groups.back().rows.push_back(toggle("window.respectMotion",L"Учитывать анимации Windows",
                [&mo] { return mo.windowTransition.respectWindows; },
                [c](bool on) { c.setUser("motion.windowTransition.respectWindows",Json(on)); },
                L"Если Windows ограничивает движение, переходы окон пропускаются. Отключение влияет только на TahoeShell."));
        p.groups.back().rows.push_back(title);
        p.groups.back().rows.push_back(toggle("dock.minimizeInto", L"Убирать окно в Dock в значок приложения",
                                              [&th] { return th.dock.minimizeIntoAppIcon; },
                                              [c](bool on) { c.setUser("theme.dock.minimizeInto", Json(on ? "appIcon" : "dock")); }));
        // Не из macOS: окна программы при наведении на значок, как у панели задач Windows, или как у Mac — только в меню значка
        {
            Row previews = popup("dock.windowPreviews", L"Окна программы при наведении на значок",
                                 {opt("hover", L"Показывать, как в Windows"), opt("menu", L"Только в меню значка, как на Mac")},
                                 [&th] { return std::string(th.dock.windowPreviews ? "hover" : "menu"); },
                                 [c](const std::string& v) { c.setUser("theme.dock.windowPreviews", Json(v)); });
            previews.keywords = {"окна", "эскиз", "превью", "наведение", "windows", "preview", "thumbnail"};
            p.groups.back().rows.push_back(previews);
        }
        p.groups.push_back(group({
            toggle("dock.autohide", L"Автоматически скрывать/показывать Dock", [&mo] { return mo.dock.autohide; },
                   [c](bool on) { c.setUser("motion.dock.autohide.enabled", Json(on)); }),
            toggle("dock.bounce", L"Анимировать открывающиеся программы", [&mo] { return mo.dock.launchBounce; },
                   [c](bool on) { c.setUser("motion.dock.launchBounce.enabled", Json(on)); }),
            toggle("dock.dots", L"Показывать индикаторы открытых программ", [&th] { return th.dock.showDots; },
                   [c](bool on) { c.setUser("theme.dock.showDots", Json(on)); }),
            toggle("dock.recents", L"Показывать предложенные и недавние приложения в Dock", [&th] { return th.dock.showRecents; },
                   [c](bool on) { c.setUser("theme.dock.showRecents", Json(on)); }),
            // Не из macOS: на мониторе другого разрешения Dock — той же доли экрана, что на основном
            toggle("dock.fitMonitor", L"Размер Dock на других мониторах — по размеру экрана", [&th] { return th.dock.fitMonitor; },
                   [c](bool on) { c.setUser("theme.dock.fitMonitor", Json(on)); }),
        }));
        // Только Windows ([≈] у Mac — autohide-delay и autohide-time-modifier, меняются лишь командой): как скоро Dock
        // выезжает от края — при автоскрытии и в «Погружении». Середина — как у Mac (0.5 с); docs/motion-spec.md
        {
            Row speed = slider("dock.revealSpeed", L"Скорость появления Dock", 0, 1,
                               [&mo] { return std::clamp(1.0 - mo.dock.autohideShowDelay, 0.0, 1.0); },
                               [c](double v, bool final) {
                                   if (!final) return;
                                   const double delay = std::round((1.0 - v) * 100) / 100;
                                   const double response = v < 0.5 ? 0.6 - 0.3 * v : 0.45 - 0.4 * (v - 0.5);
                                   c.setUsers({{"motion.dock.autohide.showDelay", Json(delay)},
                                               {"motion.dock.autohide.slide.response", Json(std::round(response * 100) / 100)}});
                               });
            speed.minLabel = L"Медленно";
            speed.maxLabel = L"Быстро";
            speed.ticks = 5;
            speed.keywords = {"скорость", "задержка", "отзывчивость", "автоскрытие", "delay", "speed"};
            p.groups.back().rows.push_back(speed);
        }
        {
            auto enabled=toggle("dock.finder",L"Открывать папки в Finder",
                [&th]{return th.finderEnabled;},[c](bool on){c.setUser("theme.finder.enabled",Json(on));},
                L"Для значка Finder в Dock и папок из Spotlight. Системный Проводник останется доступен по правой кнопке мыши.");
            enabled.keywords={"finder","файндер","файлы","папки","проводник","explorer","вкладки"};
            auto launch=button("dock.finderOpen",L"Окно Finder",L"Открыть",[]{finder::launchBrowser();});
            p.groups.push_back(group({std::move(enabled),std::move(launch)},L"Finder"));
        }
        // Не из macOS: программы, скрытые из Dock («Параметры» → «Не показывать в Dock»), — только они, по одной строке
        if (!th.dock.hiddenApps.empty()) {
            std::vector<Row> rows;
            const auto hidden = th.dock.hiddenApps;
            for (size_t i = 0; i < hidden.size(); ++i) {
                Row r = button("dock.hidden." + std::to_string(i), hidden[i].name.empty() ? hidden[i].key : hidden[i].name,
                               L"Показывать в Dock", [c, hidden, i] {
                                   Json list = Json::array();
                                   for (size_t k = 0; k < hidden.size(); ++k) {
                                       if (k == i) continue;
                                       Json e = Json::object();
                                       e.set("key", narrow(hidden[k].key));
                                       e.set("name", narrow(hidden[k].name));
                                       list.push(std::move(e));
                                   }
                                   c.setUser("theme.dock.hiddenApps", std::move(list));
                               });
                rows.push_back(std::move(r));
            }
            p.groups.push_back(group(rows, L"Не показывать в Dock",
                                     L"Эти программы работают как обычно, но их значков и окон в Dock нет."));
        }
        // Только Windows: значки программ Windows (разной формы) и развёрнутые окна. «Погружение» — по мотивам MyDockFinder
        // (theme.immersive): окно во весь экран, Dock уступает ему, строка меню продолжает его верх; «Оставляют место» —
        // как у Mac (окно до Dock), «Заходят под Dock» — Dock поверх окна
        {
            Row style = popup("dock.iconStyle", L"Значки программ Windows",
                              {opt("auto", L"Авто"), opt("plate", L"На подложке"), opt("original", L"Как есть")},
                              [&th] {
                                  const IconStyle s = th.dock.iconStyle;
                                  return std::string(s == IconStyle::Plate ? "plate" : s == IconStyle::Original ? "original" : "auto");
                              },
                              [c](const std::string& v) { c.setUser("theme.dock.iconStyle", Json(v)); },
                              L"Значки Windows бывают любой формы — на подложке они становятся сквирклами, как в macOS.");
            Row maximized = popup("dock.maximized", L"Развёрнутые окна",
                                  {opt("reserve", L"Оставляют место для Dock"), opt("under", L"Заходят под Dock"), opt("immersive", L"Погружение")},
                                  [&th] { return std::string(th.immersive ? "immersive" : th.dock.reserveSpace ? "reserve" : "under"); },
                                  [c](const std::string& v) {
                                      if (v == "immersive") c.setUser("theme.immersive", Json(true));
                                      else c.setUsers({{"theme.immersive", Json(false)}, {"theme.dock.reserveSpace", Json(v == "reserve")}});
                                  },
                                  L"Погружение: развёрнутое окно занимает весь экран — Dock уходит и выезжает, если подвести курсор к краю "
                                  L"экрана, а строка меню перенимает цвет окна.");
            maximized.keywords = {"погружение", "immersive", "развёрнутые окна", "полный экран", "строка меню", "цвет окна", "mydockfinder"};
            // Несколько мониторов: Dock на каждом (по умолчанию, как строка меню на всех мониторах) или один — переезжает к
            // курсору, как у Mac, или только на основном
            Row monitors = popup("dock.monitor", L"Dock на мониторах",
                                 {opt("all", L"На всех мониторах"), opt("follow", L"Переезжает за курсором"), opt("primary", L"Только на основном")},
                                 [&th] { return std::string(th.dock.allMonitors ? "all" : th.dock.followCursor ? "follow" : "primary"); },
                                 [c](const std::string& v) { c.setUser("theme.dock.monitor", Json(v)); },
                                 L"Переезжает за курсором — как в macOS: Dock один и переходит на тот монитор, у нижнего края которого "
                                 L"задержать курсор.");
            monitors.keywords = {"мониторы", "второй монитор", "несколько мониторов", "дисплеи", "monitors", "displays"};
            p.groups.push_back(group({maximized, monitors, style}));
        }

        // Рабочий стол [M] s5, s8 «Рабочий стол и Постановщик» (Постановщика в Windows нет)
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
        auto boardSettings=nav("desktop.board",L"Стопки и виджеты",icon("rectangle.3.group",tint::indigo),"dock/board");
        boardSettings.keywords={"стопки","виджеты","погода","динамические обои","stacks","widgets","weather"};
        // [M] s8: «Показывать Рабочий стол при нажатии на обои — Всегда / Только в Постановщике»; Постановщика нет —
        // второе значение честно «Никогда». Щелчок по обоям — Win+D (окна уходят, повторный щелчок их возвращает)
        Row reveal = popup("desktop.reveal", L"Показывать Рабочий стол при нажатии на обои", {opt("always", L"Всегда"), opt("never", L"Никогда")},
                           [&th] { return std::string(th.revealDesktopOnClick ? "always" : "never"); },
                           [c](const std::string& v) { c.setUser("theme.revealDesktopOnClick", Json(v == "always")); },
                           L"При нажатии на обоях окна убираются, и отображается Рабочий стол с объектами. Повторное нажатие "
                           L"возвращает окна.");
        reveal.keywords = {"обои", "показать рабочий стол", "win+d"};
        p.groups.push_back(group(
            {items, boardSettings, reveal,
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
                if (!br.exe.empty()) o.icon = appIcon(br.exe, br.name, br.exe);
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

        // Окна [M] s8: закрытие при завершении, затем плитки — привязка окон Windows (Snap)
        const wchar_t* adv = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
        p.groups.push_back(group(
            {toggle("windows.restart", L"Закрывать окна при завершении приложения",
                    [] { return win::regDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", L"RestartApps", 0) == 0; },
                    [](bool on) {
                        win::setRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", L"RestartApps", on ? 0 : 1);
                    },
                    L"Когда этот параметр включен, Windows не открывает при входе программы, которые были открыты при выходе."),
             toggle("windows.appSwitcher", L"Переключатель программ в стиле macOS (Alt+Tab)", [&th] { return th.appSwitcher.enabled; },
                    [c](bool on) { c.setUser("theme.appSwitcher.enabled", Json(on)); },
                    L"Alt+Tab показывает программы, как ⌘Tab на Mac: Tab — следующая, Shift+Tab — предыдущая, Q — завершить, "
                    L"H — скрыть. Отпустите Alt — откроется выбранная. Выключено — переключатель Windows.")},
            L"Окна"));
        p.groups.push_back(group({
            toggle("snap", L"Перетягивать окна к левому или правому краю экрана, чтобы создать плитки",
                   [] { return win::spiBool(SPI_GETWINARRANGING); },
                   [](bool on) { win::setSpi(SPI_SETWINARRANGING, on ? TRUE : FALSE); }),
            toggle("snap.bar", L"Показывать варианты плиток при перетягивании окна к верхнему краю экрана",
                   [adv] { return win::regDword(HKEY_CURRENT_USER, adv, L"EnableSnapBar", 1) != 0; },
                   [adv](bool on) {
                       win::setRegDword(HKEY_CURRENT_USER, adv, L"EnableSnapBar", on ? 1 : 0);
                       win::broadcastSetting(L"TraySettings");
                   }),
            toggle("snap.flyout", L"Показывать варианты плиток при наведении на кнопку «Развернуть»",
                   [adv] { return win::regDword(HKEY_CURRENT_USER, adv, L"EnableSnapAssistFlyout", 1) != 0; },
                   [adv](bool on) {
                       win::setRegDword(HKEY_CURRENT_USER, adv, L"EnableSnapAssistFlyout", on ? 1 : 0);
                       win::broadcastSetting(L"TraySettings");
                   }),
            toggle("snap.assist", L"Предлагать окна для соседней плитки", [adv] { return win::regDword(HKEY_CURRENT_USER, adv, L"SnapAssist", 1) != 0; },
                   [adv](bool on) {
                       win::setRegDword(HKEY_CURRENT_USER, adv, L"SnapAssist", on ? 1 : 0);
                       win::broadcastSetting(L"TraySettings");
                   }),
        }));
        // Mission Control и переход в системное представление задач Windows.
        auto mcFlag=[c](std::string option){return [c,key="theme.mission."+option](bool on){c.setUser(key,Json(on));};};
        p.groups.push_back(group(
            {toggle("mc.enabled",L"Обзор окон TahoeShell",[c]{return c.theme().mission.enabled;},mcFlag("enabled"),
                    L"Откройте Mission Control из Пункта управления, активного угла или Spotlight. Win+Tab всегда открывает обзор Windows."),
             toggle("mc.allScreens",L"Показывать обзор на всех экранах",[c]{return c.theme().mission.allScreens;},mcFlag("allScreens"),
                    L"На каждом экране будут его окна. Если выключить, все окна соберутся на экране указателя."),
             toggle("mc.group",L"Группировать окна по приложениям",[c]{return c.theme().mission.group;},mcFlag("group")),
             toggle("mc.minimized",L"Показывать свёрнутые окна",[c]{return c.theme().mission.minimized;},mcFlag("minimized")),
             toggle("mc.previews",L"Живые миниатюры",[c]{return c.theme().mission.previews;},mcFlag("previews")),
             toggle("mc.close",L"Разрешить закрытие окон из обзора",[c]{return c.theme().mission.close;},mcFlag("close")),
             toggle("mc.switch", L"При переключении на программу переключаться в пространство с открытыми окнами программы",
                    [adv] { return win::regDword(HKEY_CURRENT_USER, adv, L"VirtualDesktopAltTabFilter", 1) == 0; },
                    [adv](bool on) {
                        // Alt+Tab показывает окна всех рабочих столов: выбранное окно переключает на свой стол
                        win::setRegDword(HKEY_CURRENT_USER, adv, L"VirtualDesktopAltTabFilter", on ? 0 : 1);
                        win::broadcastSetting(L"TraySettings");
                    })},
            L"Mission Control",
            L"Перетащите окно к краю экрана для размещения или на другой монитор для переноса. "
            L"Кнопка «Рабочие столы» открывает системное представление задач."));

        // [M] s8: внизу «Сочетания клавиш…», «Активные углы…» и «?»
        p.buttons.push_back({L"Сочетания клавиш…", [c] { missionShortcutsSheet(c); }});
        p.buttons.push_back({L"Активные углы…", [c] { hotCornersSheet(c); }});
        return p;
    });

    // ───────────── Окна и движение ─────────────
    r.page("dock/motion",[](const Ctx& c) {
        Page p;
        p.title=L"Окна и движение";
        p.toolbarTitleAlways=true;
        const auto& mo=c.motion();
        const auto& wt=mo.windowTransition;
        auto style=[c](std::string path,std::string sample) {
            return [c,path,sample](const std::string& v) { c.setUser("motion."+path,Json(v));c.win->playSample(sample); };
        };
        auto flag=[c](std::string key) {
            return [c,key](bool on) { c.setUser("motion.effects."+key,Json(on));c.win->playSample(key); };
        };
        p.groups.push_back(group({
            toggle("window.enabled",L"Выполнять переходы окон",[&wt]{return wt.enabled;},
                [c](bool on){c.setUser("motion.windowTransition.enabled",Json(on));}),
            toggle("window.systemMotion",L"Учитывать анимации Windows",[&wt]{return wt.respectWindows;},
                [c](bool on){c.setUser("motion.windowTransition.respectWindows",Json(on));},
                L"Если Windows ограничивает движение, переходы окон пропускаются. Отключение влияет только на TahoeShell.")
        },L"Эффекты окон",L"Выберите эффект, чтобы увидеть пример. Для разворота по умолчанию сохранено прежнее поведение."));
        p.groups.push_back(group({
            popup("window.openStyle",L"Открытие окон",{opt("classic",L"Стандартная"),opt("soft",L"Плавное появление"),
                  opt("rise",L"Мягкий подъём"),opt("none",L"Без анимации")},[&wt]{return wt.openStyle;},
                  style("windowTransition.openStyle","open")),
            effectMotionCard(c,"open",L"Предпросмотр открытия",L"Появление окна программы")
        }));
        p.groups.push_back(group({
            popup("window.resizeStyle",L"Разворот и восстановление",{opt("system",L"По умолчанию"),opt("smooth",L"Плавно"),opt("quick",L"Быстро")},
                [&wt]{return wt.resizeStyle;},style("windowTransition.resizeStyle","resize")),
            effectMotionCard(c,"resize",L"Предпросмотр разворота",wt.resizeStyle=="system"?L"Без перехода TahoeShell":L"Размер и положение окна")
        },{},L"При быстром повторном развороте, в играх и для неподдерживаемых окон размер меняет сама Windows."));
        p.groups.push_back(group({
            popup("window.menuStyle",L"Анимация меню",{opt("reveal",L"От точки нажатия"),opt("fade",L"Растворение"),opt("none",L"Без анимации")},
                [&mo]{return mo.menu.style;},style("menu.style","menu")),
            effectMotionCard(c,"menu",L"Предпросмотр меню",L"Меню и подменю TahoeShell")
        }));
        p.groups.push_back(group({
            toggle("motion.theme",L"Плавная смена темы",[&mo]{return mo.effects.theme;},flag("theme")),
            effectMotionCard(c,"theme",L"Предпросмотр темы",L"Смена светлого и тёмного оформления")
        }));
        p.groups.push_back(group({
            toggle("motion.notices",L"Движение карточек уведомлений",[&mo]{return mo.effects.notices;},flag("notices")),
            effectMotionCard(c,"notices",L"Предпросмотр уведомлений",L"Новые карточки в истории острова")
        }));
        return p;
    });

    // ───────────── Остров (вырез вверху экрана, ui/Island) ─────────────
    r.page("island", [](const Ctx& c) {
        const IslandTheme& is = c.theme().island;
        Page p;
        p.title = L"Остров";
        p.toolbarTitleAlways = true;
        auto flag = [c](std::string key) { return [c, key](bool on) { c.setUser("theme.island." + key, Json(on)); }; };
        auto pick = [c](std::string key) { return [c, key](const std::string& v) { c.setUser("theme.island." + key, Json(v)); }; };
        p.groups.push_back(group({header(L"Остров", icon("capsule.fill", tint::black, 0.58f),
                                         L"Вырез вверху экрана показывает то, что происходит сейчас: музыку, уведомления, таймер, загрузки и файлы "
                                         L"на полке. Наведите на него курсор — он раскроется; перетащите к нему файлы — они лягут на полку.")}));
        p.groups.push_back(group({
            toggle("island.enabled", L"Показывать остров", [&is] { return is.enabled; }, flag("enabled")),
            popup("island.idle", L"Когда ничего не происходит",
                  {opt("always", L"Показывать вырез всегда"), opt("hover", L"Выплывать при наведении"), opt("events", L"Скрывать")},
                  [&is] { return is.idle; }, pick("idle")),
            popup("island.open", L"Раскрывать", {opt("hover", L"При наведении"), opt("click", L"По нажатию")}, [&is] { return is.openOn; },
                  pick("openOn")),
            popup("island.monitor", L"Монитор", {opt("primary", L"Основной"), opt("cursor", L"Тот, где курсор")}, [&is] { return is.monitor; },
                  pick("monitor")),
            segmented("island.size", L"Размер", {opt("small", L"Мелкий"), opt("medium", L"Средний"), opt("large", L"Крупный")}, [&is] { return is.size; },
                      pick("size")),
            toggle("island.split", L"Второе событие — отдельной «каплей»", [&is] { return is.split; }, flag("split")),
            toggle("island.third", L"Третье и четвёртое события", [&is] {return is.showThird;},flag("showThird"),L"По бокам острова, когда занята вторая кнопка"),
            popup("island.priority", L"В центре острова",
                  {opt("auto",L"Автоматически"),opt("media",L"Музыка и видео"),opt("timer",L"Таймер и секундомер"),opt("download",L"Загрузки")},
                  [&is]{return is.priority;},pick("priority")),
            toggle("island.sounds", L"Звуки острова", [&is] { return is.sounds; }, flag("sounds"), L"Звонок, когда таймер закончился"),
        }));
        p.groups.push_back(group(
            {
                toggle("island.media", L"Музыка и видео", [&is] { return is.media; }, flag("media"), L"Обложка, волна по настоящему звуку, управление и перемотка"),
                toggle("island.peek", L"Показывать новую песню", [&is] { return is.peekOnTrackChange; }, flag("peekOnTrackChange")),
                toggle("island.notifications", L"Уведомления", [&is] { return is.notifications; }, flag("notifications")),
                toggle("island.shelf", L"Полка для файлов", [&is] { return is.shelf; }, flag("shelf"), L"Перетащите файлы к острову, чтобы держать их под рукой"),
                toggle("island.timer", L"Таймер и секундомер", [&is] { return is.timer; }, flag("timer")),
                toggle("island.volume", L"Громкость", [&is] { return is.hudVolume; }, flag("hudVolume"), L"Вместо индикатора у Пункта управления"),
                toggle("island.keyboard", L"Раскладка клавиатуры и Caps Lock", [&is] { return is.hudKeyboard; }, flag("hudKeyboard")),
                toggle("island.screenshots", L"Снимки экрана", [&is] { return is.screenshots; }, flag("screenshots"), L"Миниатюра после снимка"),
                toggle("island.charging", L"Зарядка и низкий заряд", [&is] { return is.charging; }, flag("charging")),
                toggle("island.privacy", L"Микрофон и камера", [&is] { return is.privacy; }, flag("privacy"), L"Индикатор на острове"),
            },
            L"Что показывать"));
        p.groups.push_back(group({
            toggle("island.downloads", L"Показывать загрузки", [&is] {return is.downloads;}, flag("downloads"),L"Временные файлы браузеров в папке «Загрузки»"),
            toggle("island.speed", L"Скорость загрузки и время до завершения", [&is] {return is.downloadSpeed;},flag("downloadSpeed"),
                   L"Оставшееся время видно, если известен размер файла"),
            toggle("island.recent", L"Недавние загрузки", [&is] {return is.downloadHistory;},flag("downloadHistory"),
                   L"До 12 файлов в памяти до блокировки компьютера или выхода из TahoeShell"),
            toggle("island.steam", L"Загрузки Steam", [&is] {return is.steamDownloads;},flag("steamDownloads"),
                   L"По мере обновления данных в локальных библиотеках Steam"),
        },L"Загрузки"));
        p.groups.push_back(group({
            toggle("island.audioEvents",L"Смена устройства вывода звука",[&is]{return is.audioEvents;},flag("audioEvents")),
            toggle("island.networkEvents",L"Подключение к сети",[&is]{return is.networkEvents;},flag("networkEvents")),
            toggle("island.usbEvents",L"Устройства USB",[&is]{return is.usbEvents;},flag("usbEvents")),
            toggle("island.bluetoothEvents",L"Устройства Bluetooth",[&is]{return is.bluetoothEvents;},flag("bluetoothEvents")),
            toggle("island.gamepadEvents",L"Геймпады",[&is]{return is.gamepadEvents;},flag("gamepadEvents")),
        },L"Подключение и отключение"));
        {
            // Программы, присылавшие уведомления (остров записывает их в island-apps.json): выключенная — без баннеров
            std::vector<Row> rows;
            rows.push_back(toggle("island.preview", L"Показывать текст уведомлений", [&is] { return is.notifyPreview; }, flag("notifyPreview")));
            const Json apps = Json::parse(readFileUtf8(appDataDir() + L"\\island-apps.json"));
            for (const Json& a : apps.items()) {
                const std::wstring aumid = widen(a["aumid"].str("")), name = widen(a["name"].str(""));
                if (aumid.empty()) continue;
                Row row = toggle(
                    "island.app." + narrow(aumid), name,
                    [c, aumid] {
                        for (const auto& b : c.theme().island.notifyBlocked)
                            if (_wcsicmp(b.c_str(), aumid.c_str()) == 0) return false;
                        return true;
                    },
                    [c, aumid](bool on) {
                        Json list = Json::array();
                        for (const auto& b : c.theme().island.notifyBlocked)
                            if (_wcsicmp(b.c_str(), aumid.c_str()) != 0) list.push(Json(narrow(b)));
                        if (!on) list.push(Json(narrow(aumid)));
                        c.setUser("theme.island.notifyBlocked", std::move(list));
                    });
                row.icon = appIcon(L"shell:AppsFolder\\" + aumid, name, {}, aumid);
                rows.push_back(std::move(row));
            }
            p.groups.push_back(group(std::move(rows), L"Уведомления"));
        }
        // Снимок экрана (src/app/CaptureActions.cpp): сочетания — у оболочки, пока она работает; выключили — снова «Ножницы»
        p.groups.push_back(group(
            {
                toggle("island.captureKeys", L"Снимок экрана в острове", [&is] { return is.captureKeys; }, flag("captureKeys"),
                       L"Print Screen и Win+Shift+S — снимок «вживую» вместо «Ножниц»: окно под курсором, область, разметка до снимка. "
                       L"Win+Shift+3 — весь экран сразу, Win+Shift+4 — область, Ctrl+Print Screen — активное окно, Ctrl+Shift+Print Screen — "
                       L"прошлая область"),
                popup("island.captureSaveTo", L"Сохранять снимки в",
                      {opt("screenshots", L"Снимки экрана"), opt("desktop", L"Рабочий стол"), opt("documents", L"Документы"),
                       opt("clipboard", L"Только в буфер обмена")},
                      [&is] { return is.captureSaveTo; }, pick("captureSaveTo")),
                toggle("island.captureCursor", L"Показывать указатель мыши на снимке", [&is] { return is.captureCursor; }, flag("captureCursor")),
                toggle("island.captureLoupe", L"Лупа у курсора", [&is] { return is.captureLoupe; }, flag("captureLoupe"),
                       L"Увеличение и цвет точки, пока выбираете область. C — цвет в буфер обмена"),
                popup("island.capturePrivacy", L"Скрывать личное на снимке",
                      {opt("off", L"Нет"), opt("basic", L"Почты, телефоны и карты"), opt("strict", L"Ещё имена, адреса, коды и пароли"),
                       opt("all", L"Весь текст")},
                      [&is] { return is.capturePrivacy; }, pick("capturePrivacy")),
                popup("island.recordFormat", L"Запись экрана", {opt("mp4", L"MP4 со звуком"), opt("gif", L"GIF без звука")},
                      [&is] { return is.recordFormat; }, pick("recordFormat")),
                toggle("island.recordAudio", L"Звук компьютера в записи", [&is] { return is.recordAudio; }, flag("recordAudio")),
                toggle("island.recordMic", L"Микрофон в записи", [&is] { return is.recordMic; }, flag("recordMic"),
                       L"Голос подмешивается к звуку компьютера"),
            },
            L"Снимок экрана"));
        // Замена окон Windows (platform/SystemOverrides): всё возвращается при выключении, выходе и падении оболочки
        p.groups.push_back(group(
            {
                toggle("island.replaceBanners", L"Уведомления — только в острове", [&is] { return is.replaceBanners; }, flag("replaceBanners"),
                       L"Баннеры Windows у программ выключаются, в Центре уведомлений всё остаётся. Выключили или вышли — как было"),
                toggle("island.replaceVolume", L"Громкость и музыка — только в острове", [&is] { return is.replaceVolumeOsd; }, flag("replaceVolumeOsd"),
                       L"Клавиши громкости и музыки обрабатывает оболочка — индикатор и медиа-панель Windows не появляются"),
                button("island.restoreWindows", L"Окна Windows", L"Восстановить по умолчанию",
                       [c] {
                           c.setUser("theme.island.replaceBanners", Json(false));
                           c.setUser("theme.island.replaceVolumeOsd", Json(false));
                           sysover::restoreAll();
                       },
                       L"Вернуть баннеры уведомлений, индикатор громкости и медиа-панель Windows"),
                button("island.windowsNotifications", L"Уведомления Windows", L"Открыть…", [c] { c.openWindows(L"ms-settings:notifications"); }),
            },
            L"Вместо окон Windows"));
        p.groups.push_back(group(
            {
                toggle("island.shelfPersist", L"Помнить полку после перезапуска", [&is] { return is.shelfPersist; }, flag("shelfPersist")),
                toggle("island.shelfShake", L"Полка рядом с курсором", [&is]{return is.shelfShake;}, flag("shelfShake"),
                       L"При перетаскивании быстро покачайте мышью из стороны в сторону"),
                toggle("island.shelfNotes",L"Принимать текст и ссылки",[&is]{return is.shelfNotes;},flag("shelfNotes"),
                       L"Сохраняются локально, когда вы переносите их на полку"),
                popup("island.shelfLifetime",L"Убирать незакреплённые",
                      {opt("never",L"Никогда"),opt("hour",L"Через час"),opt("day",L"Через сутки"),opt("week",L"Через неделю")},
                      [&is]{return is.shelfLifetime;},pick("shelfLifetime")),
                popup("island.shelfMode", L"Файлы, которые забирают с полки", {opt("copy", L"Копируются"), opt("move", L"Перемещаются")},
                      [&is] { return is.shelfMode; }, pick("shelfMode")),
                info("island.hotkey", L"Раскрыть остров с клавиатуры", is.hotkey.empty() ? std::wstring(L"—") : is.hotkey),
            },
            L"Полка и клавиатура"));
        return p;
    });

    // ───────────── Строка меню (и Пункт управления — в Tahoe он здесь) ─────────────
    r.page("menubar", [](const Ctx& c) {
        const Theme& th = c.theme();
        Page p;
        p.title = L"Строка меню";
        p.toolbarTitleAlways = true;
        p.helpUri = appleHelp(L"mchlad96d366");
        p.groups.push_back(group({
            // [M] s7: первой строкой — автоскрытие (Всегда / На Рабочем столе / Только в режиме полного экрана / Никогда)
            popup("menubar.autohide", L"Автоматически скрывать и показывать строку меню",
                  {opt("always", L"Всегда"), opt("desktop", L"На Рабочем столе"), opt("fullscreen", L"Только в режиме полного экрана"),
                   opt("never", L"Никогда")},
                  [&th] { return th.menuBar.autohide; }, [c](const std::string& v) { c.setUser("theme.menuBar.autohide", Json(v)); }),
            toggle("menubar.background", L"Показывать фон строки меню", [&th] { return th.menuBar.glassBackground; },
                   [c](bool on) { c.setUser("theme.menuBar.background", Json(on ? "glass" : "transparent")); }),
            // [M] s7: сколько программ и документов в «Недавних объектах» меню-логотипа
            popup("menubar.recent", L"Недавние документы, приложения и серверы",
                  {opt("0", L"Нет"), opt("5", L"5"), opt("10", L"10"), opt("15", L"15"), opt("20", L"20"), opt("30", L"30"), opt("50", L"50")},
                  [&th] { return std::to_string(th.menuBar.recentItems); },
                  [c](const std::string& v) { c.setUser("theme.menuBar.recentItems", Json((double)std::stoi(v))); }),
            toggle("menubar.all", L"Строка меню на всех мониторах", [&th] { return th.menuBar.allMonitors; },
                   [c](bool on) { c.setUser("theme.menuBar.allMonitors", Json(on)); }),
            toggle("menubar.keyboardLayout", L"Показывать раскладку клавиатуры", [&th] { return th.menuBar.showKeyboardLayout; },
                   [c](bool on) { c.setUser("theme.menuBar.showKeyboardLayout", Json(on)); }),
            toggle("menubar.privacy", L"Камера и микрофон", [&th] { return th.menuBar.showPrivacy; },
                   [c](bool on) { c.setUser("theme.menuBar.showPrivacy", Json(on)); },
                   L"Зелёная точка при съёмке, оранжевая при записи звука. Работает и без острова."),
            toggle("stats.argus", L"Температура ЦП из Argus", [&th] { return th.controlCenter.stats.useArgus; },
                   [c](bool on) { c.setUser("theme.controlCenter.stats.useArgus", Json(on)); },
                   L"Для «Системы». Нужен запущенный Argus 0.10.1 или новее с доступом для ИИ-клиентов. Этот доступ разрешает читать и другие данные ПК."),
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
                    const Color white = w.windowColor(); // фон окна с оттенком обоев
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
            Row clock = check("clock", L"Часы", {}, {},
                              apple("type:com.apple.controlcenter.clock",
                                    Icon::sym("clock.fill", Color{0.97f, 0.97f, 0.98f, 1}, Color{0.25f, 0.25f, 0.27f, 1}, 0.72f)));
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
                                          c.setUser("theme.menuBar.dateFormat", Json(v == "never" ? (wd ? "ddd" : "") : (wd ? "ddd, d MMM" : "d MMM")));
                                      }));
                rows2.push_back(toggle("clock.weekday", L"Показывать день недели",
                                       [c] { return c.theme().menuBar.dateFormat.find(L"ddd") != std::wstring::npos; },
                                       [c](bool on) {
                                           const bool date = c.theme().menuBar.dateFormat.find(L"MMM") != std::wstring::npos;
                                           c.setUser("theme.menuBar.dateFormat", Json(on ? (date ? "ddd, d MMM" : "ddd") : (date ? "d MMM" : "")));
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
            // [M] s8 (кадры 18750…19620): как у Mac — Spotlight, Wi-Fi, Bluetooth, Аккумулятор, Фокусирование, Повтор экрана,
            // Дисплей, Звук, Исполняется, Быстрое переключение пользователей, Таймер; у пяти — «Показывать во время
            // использования ⌃⌄». Остальные элементы ставятся из галереи («Добавить элементы управления…»), в списке — когда
            // уже в строке меню (чтобы их можно было убрать)
            {
                Row sp = check("mb.spotlight", L"Spotlight", [c] { return c.theme().menuBar.showSpotlight; },
                               [c](bool on) { c.setUser("theme.menuBar.showSpotlight", Json(on)); },
                               apple("SpotlightPreferenceExtension.appex", Icon::sym("magnifyingglass", tint::white, tint::blue, 0.6f)));
                sp.kind = Kind::Check;
                rows.push_back(sp);
            }
            const auto& list = th.menuBar.controls;
            auto controlRow = [&](const ControlInfo& ci) {
                const std::string key = ci.key;
                Icon ic = icon(ci.symbol, tint::gray);
                for (const ControlCategory& cat : controlCategories())
                    if (std::string(cat.key) == ci.category) {
                        ic.tint = cat.tint;
                        ic.glyph = cat.glyph;
                        if (cat.apple) ic.apple = widen(cat.apple);
                    }
                // Значки элементов у Mac [M] s8 (кадры 18750…19620): разделы Настроек и системные типы
                static const std::pair<const char*, const char*> kMacIcons[] = {
                    {"wifi", "Wi-Fi.appex"}, {"bluetooth", "Bluetooth.appex"}, {"battery", "type:com.apple.graphic-icon.battery"},
                    {"focus", "FocusSettingsExtension.appex"}, {"project", "type:com.apple.controlcenter.screenmirroring"},
                    {"nowPlaying", "type:com.apple.controlcenter.nowplaying"},
                    {"display", "DisplaysExt.appex"}, {"sound", "Sound.appex"}, {"userSwitch", "type:com.apple.graphic-icon.account"},
                    {"timer", "type:com.apple.graphic-icon.timer"}, {"airdrop", "AirDropHandoffExtension.appex"},
                    {"keyboardBrightness", "type:com.apple.controlcenter.keyboardbrightness"}};
                for (const auto& [k, spec] : kMacIcons)
                    if (key == k) ic.apple = widen(spec);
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
                if (Controls::hasActiveMode(ci.id)) {
                    row.options = {opt("active", L"Показывать во время использования"), opt("always", L"Всегда показывать")};
                    row.choice = [c, key] {
                        const auto& m = c.theme().menuBar.controlModes;
                        const auto it = m.find(key);
                        return std::string(it != m.end() && it->second == "always" ? "always" : "active");
                    };
                    row.choose = [c, key](const std::string& v) { c.setUser("theme.menuBar.controlModes." + key, Json(v)); };
                }
                if (ci.id == ControlId::Battery) { // [M] s8: «Параметры аккумулятора…» справа
                    row.value = L"Параметры аккумулятора\u2026";
                    row.action = [c] { c.navigate("energy"); };
                }
                return row;
            };
            static const char* kMacOrder[] = {"wifi", "bluetooth", "battery", "focus", "project", "display", "sound", "nowPlaying", "userSwitch", "timer"};
            for (const char* k : kMacOrder)
                if (const ControlInfo* ci = controlInfo(k)) rows.push_back(controlRow(*ci));
            for (const ControlInfo& ci : controlCatalog()) {
                const bool listed = std::any_of(std::begin(kMacOrder), std::end(kMacOrder), [&](const char* k) { return ci.key == std::string(k); });
                if (!listed && std::find(list.begin(), list.end(), ci.key) != list.end()) rows.push_back(controlRow(ci));
            }
            p.groups.push_back(group(rows));
        }
        // [M] s8 (кадры 19350…19500): «Сбросить Пункт управления…» — кнопкой внизу страницы; предупреждение «В результате будут
        // восстановлены заводские настройки Пункта управления.» с «Отменить» и красной «Сбросить»
        p.buttons.push_back(footer(L"Сбросить Пункт управления…", [c] {
            c.alert(L"Сбросить Пункт управления", L"В результате будут восстановлены заводские настройки Пункта управления.",
                    {{L"Отменить", {}, false, true},
                     {L"Сбросить", [c] {
                          Json arr = Json::array();
                          for (const ModuleSlot& s : ControlCenterTheme{}.modules) arr.push(Json(s.id));
                          c.setUser("theme.controlCenter.modules", std::move(arr));
                      },
                      true, false, true}});
        }));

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
                    if (!png.empty()) row.icon = appIcon(png, name);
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
            // Не из macOS: сколько значков в ряду полосы под стрелкой, остальные — рядами ниже
            popup("tray.columns", L"Значков в ряду под стрелкой",
                  {opt("4", L"4"), opt("5", L"5"), opt("6", L"6"), opt("7", L"7"), opt("8", L"8"), opt("10", L"10"), opt("12", L"12")},
                  [&th] { return std::to_string(th.trayPopup.maxColumns); },
                  [c](const std::string& v) { c.setUser("theme.trayPopup.maxColumns", Json((double)std::stoi(v))); }),
        }));
        return p;
    });

    // ───────────── Spotlight ─────────────
    r.page("spotlight", [](const Ctx& c) {
        const Theme& th = c.theme();
        Page p;
        p.title = L"Spotlight";
        p.helpUri = appleHelp(L"mchlp1008");
        p.groups.push_back(group({[&] {
            Row h;
            h.kind = Kind::HeaderRow;
            h.id = "spotlight.header";
            h.title = L"Spotlight";
            h.icon = apple("SpotlightPreferenceExtension.appex", icon("magnifyingglass", tint::blue));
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
        auto choice=[c](const char* key) {
            return [c,name=std::string("theme.spotlight.")+key](bool on) {c.setUser(name,Json(on));};
        };
        p.groups.push_back(group({
            toggle("spotlight.commands",L"Команды и сценарии",[&th]{return th.spotlight.commands;},choice("commands"),
                   L"Введите «команды» или «сценарии» в Spotlight, чтобы посмотреть примеры."),
            toggle("spotlight.smartFiles",L"Поиск по дате и тегам",[&th]{return th.spotlight.smartFiles;},choice("smartFiles"),
                   L"Например, «фото вчера», «последние загрузки» или «#работа»."),
            toggle("spotlight.resultTools",L"Действия с файлами",[&th]{return th.spotlight.resultTools;},choice("resultTools"),
                   L"Просмотр, отправка на полку и теги в контекстном меню."),
            toggle("spotlight.activityHistory",L"История вычислений",[&th]{return th.spotlight.activityHistory;},choice("activityHistory"),
                   L"Ctrl+H показывает до 20 выбранных результатов. Блокировка экрана очищает список.")
        }));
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
            const Kind2 kinds[] = {{"apps", L"Приложения", apple("app:Apps|app:Launchpad", icon("square.grid.2x2.fill", tint::blue, 0.56f)), r.apps},
                                   {"settings", L"Системные настройки", apple("app:System Settings", icon("tahoe.gear", tint::gray)), r.settings},
                                   {"actions", L"Действия", apple("app:Shortcuts", icon("bolt.fill", tint::orange, 0.58f)), r.actions},
                                   {"folders", L"Папки", apple("type:com.apple.graphic-icon.file-sharing", icon("folder.fill", tint::cyan, 0.58f)), r.folders},
                                   {"files", L"Файлы", apple("type:com.apple.storage.settings.doc.fill", icon("doc.fill", tint::gray, 0.58f)), r.files},
                                   {"calc", L"Калькулятор", apple("app:Calculator", icon("plus.forwardslash.minus", tint::orange, 0.58f)), r.calc}};
            // [M] s5: заголовок и пояснение — первой строкой внутри группы, как «Результаты из приложений» у Mac
            Row head = info("spotlight.res", L"Результаты поиска", L"");
            head.desc = L"Выберите, что Spotlight показывает в результатах поиска.";
            std::vector<Row> rows{head};
            for (const Kind2& k : kinds) {
                const std::string key = k.key;
                const bool on = k.on;
                Row row = toggle("spotlight.res." + key, k.title, [on] { return on; },
                                 [c, key](bool v) { c.setUser("theme.spotlight.results." + key, Json(v)); });
                row.icon = k.ic;
                rows.push_back(row);
            }
            p.groups.push_back(group(rows));
        }
        return p;
    });
}

} // namespace tahoe::prefs
