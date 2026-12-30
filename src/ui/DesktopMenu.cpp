#include "ui/DesktopMenu.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "platform/ShellOps.h"
#include "ui/MenuActions.h"
#include "ui/MenuBar.h"
#include "ui/MenuController.h"

#include <appmodel.h>

#include <thread>

namespace tahoe {

namespace {

// «3 объекта», «5 объектов»
std::wstring objects(size_t n) { return lang::plural((long long)n, L"объект", L"объекта", L"объектов", L"Item", L"Items"); }

bool widgetsInstalled() {
    UINT32 count = 0, len = 0;
    const LONG r = GetPackagesByPackageFamily(L"MicrosoftWindows.Client.WebExperience_cw5n1h2txyewy", &count, nullptr, &len, nullptr);
    return (r == ERROR_SUCCESS || r == ERROR_INSUFFICIENT_BUFFER) && count > 0;
}

// Поток с COM ждёт, не замирая: его очередь сообщений должна крутиться (межпроцессный COM, окна оболочки)
void pumpSleep(DWORD ms) {
    const ULONGLONG end = GetTickCount64() + ms;
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        if (now >= end) return;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, (DWORD)(end - now), QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) { // выход потока — вернуть в очередь, иначе цикл потока его не увидит
                PostQuitMessage((int)m.wParam);
                return;
            }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
}

// Рабочий стол Проводника недоступен (Проводник перезапускается) — клик отдаём Windows, как был. Наш хук нажатия
// от программ пропускает
void replayToWindows(bool keyboard) {
    INPUT in[2]{};
    if (keyboard) {
        in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wVk = in[1].ki.wVk = VK_APPS;
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    } else {
        // SendInput — «физические» кнопки: при поменянных кнопках (для левшей) правая — это левая
        const bool swap = GetSystemMetrics(SM_SWAPBUTTON) != 0;
        in[0].type = in[1].type = INPUT_MOUSE;
        in[0].mi.dwExtraInfo=in[1].mi.dwExtraInfo=kTahoePointerReplay;
        in[0].mi.dwFlags = swap ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_RIGHTDOWN;
        in[1].mi.dwFlags = swap ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_RIGHTUP;
    }
    SendInput(2, in, sizeof(INPUT));
}

// Сделать рабочий стол активным (для переименования — ввод пойдёт в его поле). Windows не даёт фоновому процессу
// забирать фокус; известный обход — зажать Alt на время SetForegroundWindow: отпускание Alt придёт уже рабочему
// столу, а прежнее окно увидит только нажатие (меню по Alt открывается на отпускании — не откроется)
void activateDesktop(const desk::Windows& w) {
    if (!w.top || GetForegroundWindow() == w.top) return;
    if (SetForegroundWindow(w.top)) return;
    INPUT in[2]{};
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wVk = in[1].ki.wVk = VK_MENU;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &in[0], sizeof(INPUT));
    SetForegroundWindow(w.top);
    SendInput(1, &in[1], sizeof(INPUT));
}

// Убрать «&» (подсказки клавиш Windows), «&&» → «&»; после табуляции — сочетание клавиш
void cleanText(const std::wstring& raw, std::wstring& title, std::wstring& shortcut) {
    std::wstring t = raw;
    const size_t tab = t.find(L'\t');
    if (tab != std::wstring::npos) {
        shortcut = t.substr(tab + 1);
        t = t.substr(0, tab);
    }
    title.clear();
    for (size_t i = 0; i < t.size(); ++i) {
        if (t[i] == L'&') {
            if (i + 1 < t.size() && t[i + 1] == L'&') title += L'&', ++i;
            continue;
        }
        title += t[i];
    }
}

} // namespace

void DesktopMenu::init(const Env& env) {
    env_ = env;
    desk_.onExit = [this] { viewD_ = desk::View(); };
    native_.onExit = [this] {
        ncm_.Reset();
        if (nmenu_) DestroyMenu(nmenu_);
        nmenu_ = nullptr;
        viewN_ = desk::View();
    };
    desk_.start();
    native_.start();
}

void DesktopMenu::shutdown() {
    desk_.stop();
    native_.stop();
}

void DesktopMenu::postUi(std::function<void()> fn) {
    auto* p = new std::function<void()>(std::move(fn));
    if (!PostMessageW(env_.appWindow, WM_APP_DESKTOP, 0, reinterpret_cast<LPARAM>(p))) delete p;
}

void DesktopMenu::onWorker(LPARAM data) {
    std::unique_ptr<std::function<void()>> fn(reinterpret_cast<std::function<void()>*>(data));
    if (fn && *fn) (*fn)();
}

// ───────────────────────────── правый клик ─────────────────────────────

void DesktopMenu::iconAt(POINT pt, std::function<void(bool icon)> done) {
    desk_.post([this, pt, done] {
        const bool icon = viewD_.attach() && viewD_.hitTest(pt).index >= 0;
        postUi([done, icon] { done(icon); });
    }, "icon at");
}

namespace {
DesktopMenu* g_watched = nullptr; // для таймера сторожа (TIMERPROC без своих данных); меню рабочего стола одно
constexpr UINT_PTR kWatchTimer = 0x7D35;

const char* stageName(int s) {
    switch (s) {
    case 0: return "queued for the desktop thread";
    case 1: return "asking Explorer";
    case 2: return "reading the icons";
    case 3: return "sent to the interface thread";
    default: return "?";
    }
}
} // namespace

void DesktopMenu::rightClick(POINT pt, bool keyboard) {
    const uint64_t serial = ++serial_;
    // Сторож: меню этого клика не открылось за kNoMenuMs — клик отдаётся Windows (её меню), а не пропадает
    pending_ = Pending{serial, pt, keyboard, GetTickCount64()};
    stage_ = 0;
    g_watched = this;
    SetTimer(env_.appWindow, kWatchTimer, kNoMenuMs, &DesktopMenu::watchTimer);
    if (testContext) {
        Context c;
        c.serial = serial;
        c.point = pt;
        if (!testContext(c)) return; // «рабочий стол не отвечает» — ответа нет, сработает сторож
        if (c.items.empty()) { // меню Windows фона — настоящее (только читается): проверка «Меню Windows ›»
            std::lock_guard lock(nmutex_);
            nclick_ = serial;
            nindexes_.clear();
        }
        postUi([this, c] {
            if (c.serial == serial_) openMenu(c);
        });
        return;
    }
    desk_.post([this, serial, pt, keyboard] {
        if (serial != serial_) return; // уже щёлкнули ещё раз (или сторож отдал клик Windows) — этот клик не нужен
        const ULONGLONG t0 = GetTickCount64();
        stage_ = 1;
        Context c;
        c.serial = serial;
        c.point = pt;
        c.ok = viewD_.attach();
        if (c.ok) {
            stage_ = 2;
            // Окна рабочего стола — в журнал, когда сменились (первый клик, Проводник перезапущен, живые обои)
            if (viewD_.windows().list != loggedList_) {
                loggedList_ = viewD_.windows().list;
                TLOG("desktop: %s", desk::describeWindows(viewD_.windows()).c_str());
            }
            // Как в Windows и Finder: щелчок заканчивает переименование (имя сохраняется) и делает рабочий стол
            // активным — клавиши дальше (Delete, Enter, F2) идут ему, а не окну, что было перед ним
            viewD_.commitRename();
            activateDesktop(viewD_.windows());
            std::vector<int> sel = viewD_.selection();
            std::string how = "menu key";
            if (keyboard) {
                // Клавиша меню — для выделенного: меню у первого выделенного значка
                if (!sel.empty()) {
                    const RECT r = viewD_.itemRect(sel.front());
                    if (r.right > r.left) c.point = POINT{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
                }
            } else {
                // Как Windows: щелчок по значку вне выделения выделяет только его, по выделенному — оставляет
                // выделение, по пустому месту — снимает его
                const desk::Hit hit = viewD_.hitTest(pt);
                how = hit.describe();
                if (hit.index >= 0) {
                    if (std::find(sel.begin(), sel.end(), hit.index) == sel.end()) {
                        viewD_.select(hit.index, false);
                        sel = {hit.index};
                    }
                } else {
                    if (!sel.empty()) viewD_.deselectAll();
                    sel.clear();
                }
            }
            for (int i : sel) c.items.push_back(viewD_.item(i));
            c.view = viewD_.info();
            c.owner = viewD_.windows().top;
            // Что под щелчком и как нашли — по этой строке видно, почему меню оказалось не тем (второй ПК: «Свойства»
            // открывали рабочий стол — меню фона вместо меню значка)
            std::wstring first;
            if (!c.items.empty()) first = L", first '" + c.items.front().name + L"'" + (c.items.front().path.empty() ? L" (no path)" : L"");
            TLOG("desktop: right click at %ld,%ld: %s; %zu selected%s in %llu ms", pt.x, pt.y, how.c_str(), c.items.size(), narrow(first).c_str(),
                 GetTickCount64() - t0);
            // Меню Windows для этих значков соберётся, только если понадобится
            std::lock_guard lock(nmutex_);
            nclick_ = serial;
            nindexes_ = sel;
        }
        c.desktopPath = desk::desktopPath();
        c.clipboardFiles = shellops::clipboardHasFiles();
        c.widgets = widgetsInstalled();
        stage_ = 3;
        postUi([this, c, keyboard] {
            if (c.serial != serial_) return; // уже щёлкнули ещё раз или сторож уже отдал клик Windows
            if (!c.ok) {
                TLOG("desktop: Explorer desktop not found, click goes to Windows");
                giveToWindows(keyboard);
                return;
            }
            openMenu(c);
        });
    }, "right click");
}

void DesktopMenu::openMenu(const Context& c) {
    if (!c.ok || !env_.menus || !env_.placeAt) return;
    const bool watched = pending_.serial == c.serial, keyboard = pending_.keyboard;
    if (watched) {
        pending_ = {};
        KillTimer(env_.appWindow, kWatchTimer);
    }
    MonitorInfo monitor;
    Backdrop* backdrop = nullptr;
    // Монитор под щелчком, даже если на нём нет строки меню (строка меню только на главном): прежде меню вставало на
    // мониторе первой строки меню — у края другого экрана, а у щелчка не было ничего
    if (!env_.placeAt(c.point, monitor, backdrop)) {
        TLOG("desktop: no monitor for the menu at %ld,%ld, click goes to Windows", c.point.x, c.point.y);
        if (watched) giveToWindows(keyboard);
        return;
    }
    TLOG("desktop: menu for %zu item(s) at %ld,%ld", c.items.size(), c.point.x, c.point.y);
    // Как контекстное меню macOS: левый верхний угол — у курсора; не влезает вправо — правый верхний
    env_.menus->openAt(build(c), c.point, monitor, backdrop, MenuPlace::Below, c.point.x);
}

void CALLBACK DesktopMenu::watchTimer(HWND hwnd, UINT, UINT_PTR id, DWORD) {
    KillTimer(hwnd, id);
    if (g_watched) g_watched->watchFired();
}

void DesktopMenu::watchFired() {
    const Pending p = pending_;
    pending_ = {};
    if (!p.serial || p.serial != serial_) return; // меню открылось или уже щёлкнули ещё раз (у того свой сторож)
    ++serial_; // ответ, если всё-таки придёт, не нужен: меню будет Windows
    ++watchFired_;
    TLOG("desktop: no menu %llu ms after the right click (%s; %s), click goes to Windows", GetTickCount64() - p.at, stageName(stage_),
         desk_.describe().c_str());
    // Курсор ушёл от места щелчка — повторять щелчок там, где он теперь, нельзя: он пришёлся бы другому окну
    POINT cur{};
    GetCursorPos(&cur);
    const bool moved = std::abs(cur.x - p.point.x) > GetSystemMetrics(SM_CXDRAG) * 2 || std::abs(cur.y - p.point.y) > GetSystemMetrics(SM_CYDRAG) * 2;
    if (!p.keyboard && moved && !testReplay) {
        TLOG("desktop: the cursor has moved away, the click is dropped");
        return;
    }
    giveToWindows(p.keyboard);
}

void DesktopMenu::giveToWindows(bool keyboard) {
    if (testReplay) return testReplay(keyboard);
    replayToWindows(keyboard);
}

void DesktopMenu::passedToWindows(int reason) {
    // Хук сразу отдал правый клик Windows: показывать наше меню было некому
    if (reason == 1) TLOG("desktop: right click went to Windows: the interface thread is not answering");
    else TLOG("desktop: right click went to Windows: %s", desk_.describe().c_str());
}

// ───────────────────────────── состав меню ─────────────────────────────

std::vector<MenuItem> DesktopMenu::build(const Context& c) {
    std::vector<MenuItem> m;
    auto item = [](std::wstring title, std::string icon, std::function<void()> act, bool enabled = true) {
        MenuItem it;
        it.title = std::move(title);
        it.icon = std::move(icon);
        it.action = std::move(act);
        it.enabled = enabled;
        return it;
    };
    auto submenu = [](std::wstring title, std::string icon, std::vector<MenuItem> children) {
        MenuItem it;
        it.title = std::move(title);
        it.icon = std::move(icon);
        it.children = std::move(children);
        return it;
    };
    const POINT at = c.point;
    const uint64_t serial = c.serial;
    const HWND owner = c.owner;
    using desk::SortKey;

    if (c.items.empty()) {
        // ── фон рабочего стола [M] rec17 ──
        m.push_back(item(L"Новая папка", "folder.badge.plus", [this, at] { newFolder(at); }));
        m.push_back(MenuItem::sep());
        m.push_back(item(L"Свойства", "info.circle", [this, p = c.desktopPath] {
            if (onGetInfo) onGetInfo(p);
        }));
        if (c.clipboardFiles)
            m.push_back(item(L"Вставить", "doc.on.clipboard", [this, dir = c.desktopPath, owner] {
                runOp([dir, owner] { shellops::paste(dir, owner); });
            }));
        m.push_back(item(L"Сменить обои…", "", [] { openShellPath(L"ms-settings:personalization-background"); }));
        // «Виджеты» Windows — Win+W (панель виджетов, там же их добавляют и убирают)
        if(boardOptions) {
            auto extra=boardOptions();
            m.insert(m.end(),extra.begin(),extra.end());
        }
        if (c.widgets) m.push_back(item(L"Виджеты Windows…", "", [] { sendKeys(parseKeys(L"Win+W")); }));
        m.push_back(MenuItem::sep());
        // «Сортировать» — порядок держится (автоупорядочивание Windows); «не выбрано» — значки где положили
        std::vector<MenuItem> sort;
        MenuItem none = item(L"не выбрано", "", [this] { setSort(SortKey::None, false); });
        none.checked = !c.view.autoArrange;
        sort.push_back(none);
        sort.push_back(MenuItem::sep());
        MenuItem grid = item(L"привязывать к сетке", "", [this, on = !c.view.snapToGrid] { setSnapToGrid(on); });
        grid.checked = c.view.snapToGrid;
        sort.push_back(grid);
        sort.push_back(MenuItem::sep());
        for (SortKey k : {SortKey::Name, SortKey::Kind, SortKey::DateOpened, SortKey::DateModified, SortKey::DateCreated, SortKey::Size}) {
            MenuItem s = item(desk::sortKeyTitle(k), "", [this, k] { setSort(k, true); });
            s.checked = c.view.autoArrange && c.view.sort == k;
            sort.push_back(s);
        }
        m.push_back(submenu(L"Сортировать", "arrow.up.arrow.down", std::move(sort)));
        // «Очистить» — значки встают в ближайшие ячейки сетки; при сортировке им и так некуда деться
        m.push_back(item(L"Очистить", "square.grid.3x3", [this] { cleanUp(); }, !c.view.autoArrange));
        // «Расставить» — разложить по порядку один раз (дальше значки можно двигать)
        std::vector<MenuItem> arrange;
        for (SortKey k : {SortKey::Name, SortKey::Kind, SortKey::DateModified, SortKey::DateCreated, SortKey::Size})
            arrange.push_back(item(desk::sortKeyTitle(k), "", [this, k] { setSort(k, false); }));
        MenuItem arr = submenu(L"Расставить", "", std::move(arrange));
        arr.enabled = !c.view.autoArrange;
        m.push_back(arr);
        m.push_back(item(L"Показать параметры вида", "gearshape", [this] {
            if (onViewOptions) onViewOptions();
        }));
    } else {
        // ── значки [M] rec17 ──
        const desk::Item& f = c.items.front();
        const bool multi = c.items.size() > 1;
        bool allFs = true, anyFolder = false, allFiles = true, allRename = true;
        std::vector<std::wstring> paths, parsing;
        std::vector<int> indexes;
        for (const desk::Item& it : c.items) {
            allFs &= it.fileSystem && !it.path.empty();
            allRename &= it.canRename;
            indexes.push_back(it.index);
            anyFolder |= it.folder;
            allFiles &= !it.folder && it.fileSystem;
            paths.push_back(it.path);
            parsing.push_back(it.parsing.empty() ? it.path : it.parsing);
        }
        const bool recycleBin = !multi && f.parsing == L"::{645FF040-5081-101B-9F08-00AA002F954E}";
        m.push_back(item(L"Открыть", "arrow.up.forward.app", [this, parsing] { runOp([parsing] { shellops::open(parsing); }); }));
        if (!multi && f.link && allFs)
            m.push_back(item(L"Показать оригинал", "", [this, p = f.path] { runOp([p] { shellops::showOriginal(p); }); }));
        if (!multi && allFiles && !f.link) {
            // «Открыть в программе» — рекомендованные Windows программы для этого типа и «Другая…»
            MenuItem with;
            with.title = L"Открыть в программе";
            with.populate = [this, p = f.path, owner] {
                std::vector<MenuItem> apps;
                const auto list = shellops::openWithApps(p);
                for (size_t i = 0; i < list.size(); ++i) {
                    MenuItem a;
                    a.title = list[i].name + (list[i].isDefault ? L" " + lang::tr(L"(по умолчанию)") : std::wstring());
                    a.action = [this, p, i] { runOp([p, i] { shellops::openWith(p, (int)i); }); };
                    if (list[i].isDefault) apps.insert(apps.begin(), a);
                    else apps.push_back(a);
                }
                if (!apps.empty()) apps.push_back(MenuItem::sep());
                MenuItem other;
                other.title = L"Другая программа…";
                other.action = [this, p, owner] { runOp([p, owner] { shellops::openWithDialog(p, owner); }); };
                apps.push_back(other);
                return apps;
            };
            m.push_back(with);
        }
        if (allFs)
            m.push_back(item(L"Переместить в Корзину", "trash", [this, paths, owner] { runOp([paths, owner] { shellops::trash(paths, owner); }); }));
        if (recycleBin) m.push_back(item(L"Очистить Корзину…", "trash", [this, owner] { runOp([owner] { shellops::emptyRecycleBin(owner); }); }));
        m.push_back(MenuItem::sep());
        m.push_back(item(L"Свойства", "info.circle", [this, parsing] {
            if (!onGetInfo) return;
            for (size_t i = 0; i < parsing.size() && i < 8; ++i) onGetInfo(parsing[i]); // как Finder — окно на каждый
        }));
        // «Переименовать» — имя правится прямо под значком, как у Finder. Несколько — как F2 Проводника: одно имя всем с
        // номерами «Имя (1)», «Имя (2)»… (у Finder — окно «Переименовать объекты»; у Windows такого окна нет)
        if (allRename) {
            MenuItem ren = item(multi ? lang::trf(L"Переименовать {0}…", {objects(c.items.size())}) : L"Переименовать", "pencil",
                                [this, indexes] { rename(indexes); });
            ren.raw = multi; // уже переведено, внутри — число
            m.push_back(std::move(ren));
        }
        if (allFs) {
            const std::wstring zipTitle = multi ? lang::trf(L"Сжать {0}", {objects(c.items.size())}) : lang::trf(L"Сжать файл {0}", {lang::quoted(f.name)});
            MenuItem zip = item(zipTitle, "doc.zipper", [this, paths] {
                runOp([this, paths] {
                    const std::wstring zip = shellops::compress(paths);
                    if (!zip.empty()) postUi([this, zip] { selectAfter({zip}); });
                });
            });
            zip.raw = true; // уже переведено, внутри — имя файла
            m.push_back(std::move(zip));
            m.push_back(item(L"Дублировать", "plus.square.on.square", [this, paths, owner] {
                runOp([this, paths, owner] {
                    auto out = shellops::duplicate(paths, owner);
                    if (!out.empty()) postUi([this, out] { selectAfter(out); });
                });
            }));
            m.push_back(item(multi ? L"Создать псевдонимы" : L"Создать псевдоним", "arrowshape.turn.up.right", [this, paths] {
                runOp([this, paths] {
                    auto out = shellops::makeAliases(paths);
                    if (!out.empty()) postUi([this, out] { selectAfter(out); });
                });
            }));
        }
        m.push_back(item(multi ? lang::trf(L"Быстрый просмотр ({0})", {std::to_wstring(c.items.size())}) : lang::tr(L"Быстрый просмотр"), "eye", [this, parsing] {
            if (onQuickLook) onQuickLook(parsing);
        }));
        m.push_back(MenuItem::sep());
        if (allFs) {
            m.push_back(item(multi ? lang::trf(L"Скопировать {0}", {objects(c.items.size())}) : lang::tr(L"Скопировать"), "doc.on.doc",
                             [this, paths] { runOp([paths] { shellops::copyToClipboard(paths, false); }); }));
            // В Finder вырезать нельзя (перемещают вставкой с ⌥) — в Windows это привычное действие, оставляем
            m.push_back(item(L"Вырезать", "scissors", [this, paths] { runOp([paths] { shellops::copyToClipboard(paths, true); }); }));
        }
        // «Поделиться» Windows работает с файлами (не папками) — тот же пункт, что в меню Windows
        if (allFiles)
            m.push_back(item(L"Поделиться…", "square.and.arrow.up", [this, serial, at] {
                invokeNativeText(serial, {L"Share", L"Поделиться", L"Отправить"}, at);
            }));
        if (!multi && f.folder && allFs) {
            m.push_back(MenuItem::sep());
            // Tahoe: «Настроить папку…» — цвет и значок папки; у Windows то же — вкладка «Настройка» её свойств
            m.push_back(item(L"Настроить папку…", "tag", [this, p = f.path, owner] {
                runOp([p, owner] { shellops::properties(p, owner, shellops::uiPageName(L"Customize").c_str()); });
            }));
        }
        // «Быстрые действия» — что Windows умеет с этим типом
        std::vector<MenuItem> quick;
        if (allFs) quick.push_back(item(L"Скопировать путь", "", [this, paths] { runOp([paths] { shellops::copyPathsAsText(paths); }); }));
        if (!multi && allFiles && shellops::isImage(f.path))
            quick.push_back(item(L"Сделать обоями рабочего стола", "", [this, p = f.path] { runOp([p] { shellops::setWallpaper(p); }); }));
        if (!multi && allFiles && shellops::isExecutable(f.path))
            quick.push_back(item(L"Запустить от имени администратора", "", [this, p = f.path] { runOp([p] { shellops::runAsAdmin(p); }); }));
        // «Извлечь все…» — мастер Windows (пункт её меню); если ZIP открывает WinRAR или 7-Zip, их пункты — в
        // «Меню Windows»
        if (!multi && allFiles && shellops::isZip(f.path) && shellops::zipFoldersEnabled())
            quick.push_back(item(L"Извлечь все…", "", [this, serial, at] { invokeNativeText(serial, {L"Extract All…", L"Извлечь все…"}, at); }));
        if (!quick.empty()) {
            m.push_back(MenuItem::sep());
            m.push_back(submenu(L"Быстрые действия", "", std::move(quick)));
        }
        if (!multi && f.folder && allFs) {
            m.push_back(MenuItem::sep());
            m.push_back(item(L"Новая вкладка терминала по адресу папки", "", [this, p = f.path] { runOp([p] { shellops::terminal(p, true); }); }));
            m.push_back(item(L"Новый терминал по адресу папки", "", [this, p = f.path] { runOp([p] { shellops::terminal(p, false); }); }));
        }
    }
    // Всё меню Windows (сторонние пункты — 7-Zip, «Отправить», «Создать», «Закрепить»…), как «Показать
    // дополнительные параметры» Windows 11, — коротким «Меню Windows»: длинное название раздвигало меню шире, чем у
    // Finder [M] rec18. Собирается при наведении (у значка с WinRAR, 7-Zip — до ~1 с)
    m.push_back(MenuItem::sep());
    MenuItem more;
    more.title = L"Меню Windows";
    more.populateAsync = [this, serial, at](std::function<void(std::vector<MenuItem>)> deliver) {
        requestNative(serial, [this, serial, at, deliver](const std::vector<NativeItem>& tree) {
            std::vector<MenuItem> items;
            if (tree.empty()) {
                MenuItem none;
                none.title = L"Меню Windows недоступно";
                none.enabled = false;
                items.push_back(none);
            } else {
                items = convert(tree, serial, at);
            }
            postUi([deliver, items] { deliver(items); });
        });
    };
    m.push_back(more);
    return m;
}

// ───────────────────────────── меню Windows ─────────────────────────────

std::vector<DesktopMenu::NativeItem> DesktopMenu::readMenu(IContextMenu* cm, HMENU menu, int depth) {
    std::vector<NativeItem> out;
    ComPtr<IContextMenu3> cm3;
    cm->QueryInterface(IID_PPV_ARGS(&cm3));
    const int n = GetMenuItemCount(menu);
    for (int i = 0; i < n; ++i) {
        wchar_t text[512]{};
        MENUITEMINFOW mi{sizeof(mi)};
        mi.fMask = MIIM_FTYPE | MIIM_ID | MIIM_STRING | MIIM_SUBMENU | MIIM_STATE;
        mi.dwTypeData = text;
        mi.cch = 511;
        if (!GetMenuItemInfoW(menu, i, TRUE, &mi)) continue;
        NativeItem it;
        if (mi.fType & MFT_SEPARATOR) {
            if (!out.empty() && !out.back().separator) {
                it.separator = true;
                out.push_back(it);
            }
            continue;
        }
        cleanText(text, it.text, it.shortcut);
        if (it.text.empty()) continue; // рисует сам себя (owner-draw) — подписи нет, показать нечего
        it.disabled = (mi.fState & MFS_DISABLED) != 0;
        it.checked = (mi.fState & MFS_CHECKED) != 0;
        if (mi.hSubMenu) {
            // Подменю («Отправить», «Открыть с помощью») расширения заполняют при открытии — просим заполнить сейчас
            LRESULT res = 0;
            if (cm3) cm3->HandleMenuMsg2(WM_INITMENUPOPUP, (WPARAM)mi.hSubMenu, MAKELPARAM(i, FALSE), &res);
            if (depth < 4) it.children = readMenu(cm, mi.hSubMenu, depth + 1);
            if (it.children.empty()) continue;
        } else {
            it.id = mi.wID;
        }
        out.push_back(std::move(it));
    }
    while (!out.empty() && out.back().separator) out.pop_back();
    return out;
}

void DesktopMenu::buildNative(uint64_t serial, std::vector<int> indexes) {
    {
        std::lock_guard lock(nmutex_);
        nserial_ = serial;
        nready_ = false;
        ntree_.clear();
    }
    ncm_.Reset();
    if (nmenu_) DestroyMenu(nmenu_);
    nmenu_ = nullptr;
    std::vector<NativeItem> tree;
    if (viewN_.attach()) {
        ncm_ = viewN_.contextMenu(indexes);
        if (ncm_) {
            nmenu_ = CreatePopupMenu();
            const ULONGLONG t0 = GetTickCount64();
            // У выделенного значка какое-то из расширений отвечает ошибкой (E_INVALIDARG), хотя пункты уже вставлены, —
            // берём то, что в меню (проверено: 33 пункта при ошибке)
            const HRESULT hr = ncm_->QueryContextMenu(nmenu_, 0, 1, 0x7FFF, CMF_NORMAL);
            if (GetMenuItemCount(nmenu_) > 0) tree = readMenu(ncm_.Get(), nmenu_, 0);
            TLOG("desktop: Windows menu %zu item(s) in %llu ms (hr 0x%08lx)", tree.size(), GetTickCount64() - t0, (unsigned long)hr);
        }
    }
    {
        std::lock_guard lock(nmutex_);
        if (nserial_ == serial) {
            ntree_ = std::move(tree);
            nready_ = true;
        }
    }
    ncv_.notify_all();
}

std::vector<MenuItem> DesktopMenu::convert(const std::vector<NativeItem>& src, uint64_t serial, POINT at) {
    std::vector<MenuItem> out;
    for (const NativeItem& n : src) {
        if (n.separator) {
            out.push_back(MenuItem::sep());
            continue;
        }
        MenuItem it;
        it.title = n.text;
        it.shortcut = n.shortcut;
        it.enabled = !n.disabled;
        it.checked = n.checked;
        if (!n.children.empty()) it.children = convert(n.children, serial, at);
        else it.action = [this, serial, id = n.id, at] { invokeNative(serial, id, at); };
        out.push_back(std::move(it));
    }
    return out;
}

void DesktopMenu::requestNative(uint64_t serial, std::function<void(const std::vector<NativeItem>&)> done) {
    native_.post([this, serial, done] {
        static const std::vector<NativeItem> none;
        if (serial != serial_) return done(none); // меню уже другое — его подменю никто не ждёт
        if (!(nserial_ == serial && nready_)) {
            std::vector<int> indexes;
            {
                std::lock_guard lock(nmutex_);
                if (nclick_ != serial) return done(none);
                indexes = nindexes_;
            }
            buildNative(serial, indexes);
        }
        done(nserial_ == serial ? ntree_ : none);
    });
}

void DesktopMenu::invokeNative(uint64_t serial, UINT id, POINT at) {
    native_.post([this, serial, id, at] {
        if (serial != nserial_ || !ncm_ || id == 0) return;
        CMINVOKECOMMANDINFOEX ici{sizeof(ici)};
        ici.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
        if (GetKeyState(VK_CONTROL) < 0) ici.fMask |= CMIC_MASK_CONTROL_DOWN;
        if (GetKeyState(VK_SHIFT) < 0) ici.fMask |= CMIC_MASK_SHIFT_DOWN;
        ici.hwnd = viewN_.windows().top;
        ici.lpVerb = MAKEINTRESOURCEA(id - 1);
        ici.lpVerbW = MAKEINTRESOURCEW(id - 1);
        ici.nShow = SW_SHOWNORMAL;
        ici.ptInvoke = at;
        const HRESULT hr = ncm_->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&ici));
        TLOG("desktop: Windows menu command %u -> 0x%08lx", id, (unsigned long)hr);
    });
}

const DesktopMenu::NativeItem* DesktopMenu::findText(const std::vector<NativeItem>& items, const std::vector<std::wstring>& texts) {
    // «...» и «…» — одно и то же (у разных расширений по-разному)
    auto norm = [](std::wstring s) {
        for (size_t p; (p = s.find(L"...")) != std::wstring::npos;) s.replace(p, 3, L"…");
        return s;
    };
    for (const NativeItem& n : items) {
        for (const std::wstring& t : texts)
            if (!n.separator && n.id && _wcsicmp(norm(n.text).c_str(), norm(t).c_str()) == 0) return &n;
    }
    return nullptr;
}

void DesktopMenu::invokeNativeText(uint64_t serial, std::vector<std::wstring> texts, POINT at) {
    // Меню Windows для этого клика — собрать, если ещё нет, и нажать в нём пункт с таким названием
    requestNative(serial, [this, serial, texts, at](const std::vector<NativeItem>& tree) {
        const NativeItem* n = findText(tree, texts);
        if (n) invokeNative(serial, n->id, at);
        else TLOG("desktop: no Windows menu item for that action");
    });
}

int DesktopMenu::testNativeBackground(DWORD timeoutMs) {
    const uint64_t serial = ++serial_;
    {
        std::lock_guard lock(nmutex_);
        nclick_ = serial;
        nindexes_.clear();
    }
    native_.post([this, serial] { buildNative(serial, {}); });
    std::unique_lock lock(nmutex_);
    if (!ncv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return nserial_ == serial && nready_; })) return -1;
    return (int)ntree_.size();
}

// ───────────────────────────── действия ─────────────────────────────

void DesktopMenu::runOp(std::function<void()> op) {
    // Отдельный поток с COM: копирование большой папки или окно подтверждения не держат ни интерфейс, ни меню
    std::thread([op = std::move(op)] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        OleInitialize(nullptr);
        op();
        OleUninitialize();
        CoUninitialize();
    }).detach();
}

void DesktopMenu::viewOp(std::function<void(desk::View&)> op) {
    runOp([op = std::move(op)] {
        desk::View view; // свои прокси Проводника: они привязаны к потоку и уходят до CoUninitialize
        if (view.attach()) op(view);
    });
}

void DesktopMenu::newFolder(POINT at) {
    viewOp([at](desk::View& view) {
        const std::wstring path = shellops::newFolder(desk::desktopPath());
        if (path.empty()) return;
        // Значок появляется, когда Проводник разберёт уведомление; ждём его (до ~1.5 с), ставим туда, где щёлкнули,
        // и включаем ввод имени — как «Новая папка» в Finder
        for (int i = 0; i < 40; ++i) {
            if (!view.attach()) return;
            if (PITEMID_CHILD p = view.pidlOf(path)) {
                const bool placed = view.positionPidl(p, at);
                if (placed) {
                    activateDesktop(view.windows());
                    view.renamePidl(p);
                }
                CoTaskMemFree(p);
                if (placed) return;
            }
            pumpSleep(40);
        }
    });
}

void DesktopMenu::rename(std::vector<int> indexes) {
    desk_.post([this, indexes] {
        if (indexes.empty() || !viewD_.attach()) return;
        // Ввод с клавиатуры — полю имени: рабочий стол — активное окно
        activateDesktop(viewD_.windows());
        const bool ok = indexes.size() == 1 ? viewD_.rename(indexes.front()) : viewD_.renameSelection();
        TLOG("desktop: rename of %zu item(s) %s", indexes.size(), ok ? "started" : "did not start");
    }, "rename");
}

void DesktopMenu::selectAfter(std::vector<std::wstring> paths) {
    // Новые значки (копии, архив, псевдонимы) — выделить, когда Проводник их покажет
    viewOp([paths](desk::View& view) {
        for (int i = 0; i < 30; ++i) {
            if (!view.attach()) return;
            std::vector<PITEMID_CHILD> pidls;
            for (const auto& p : paths)
                if (PITEMID_CHILD c = view.pidlOf(p)) pidls.push_back(c);
            const bool all = pidls.size() == paths.size();
            if (all) view.selectPidls(pidls);
            for (auto c : pidls) CoTaskMemFree(c);
            if (all) return;
            pumpSleep(50);
        }
    });
}

void DesktopMenu::setSort(desk::SortKey key, bool keep) {
    desk_.post([this, key, keep] {
        if (viewD_.attach()) viewD_.setSort(key, keep);
    }, "sort");
}

void DesktopMenu::setAutoArrange(bool on) {
    desk_.post([this, on] {
        if (viewD_.attach()) viewD_.setAutoArrange(on);
    }, "auto arrange");
}

void DesktopMenu::setSnapToGrid(bool on) {
    desk_.post([this, on] {
        if (viewD_.attach()) viewD_.setSnapToGrid(on);
    }, "snap to grid");
}

void DesktopMenu::setIconSize(int px) {
    desk_.post([this, px] {
        if (viewD_.attach()) viewD_.setIconSize(px);
    }, "icon size");
}

void DesktopMenu::setIconsHidden(bool hidden) {
    desk_.post([this, hidden] {
        if (viewD_.attach()) viewD_.setIconsHidden(hidden);
    }, "hide icons");
}

void DesktopMenu::cleanUp() {
    desk_.post([this] {
        if (viewD_.attach()) viewD_.cleanUp();
    }, "clean up");
}

void DesktopMenu::viewInfo(std::function<void(desk::ViewInfo)> done) {
    desk_.post([this, done] {
        const desk::ViewInfo vi = viewD_.attach() ? viewD_.info() : desk::ViewInfo{};
        postUi([done, vi] { done(vi); });
    }, "view info");
}

} // namespace tahoe
