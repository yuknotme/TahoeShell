#include "ui/MenuProvider.h"
#include "finder/FinderLink.h"
#include "finder/BrowserCommands.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/AppleIcons.h"
#include "platform/IconLoader.h"
#include "platform/Launcher.h"
#include "platform/RecentItems.h"
#include "platform/ShellOps.h"
#include "platform/WindowTracker.h"
#include "ui/MenuActions.h"

#include <thread>

namespace tahoe {

namespace {

Json loadJson(const std::wstring& path) {
    bool ok = false;
    std::string text = readFileUtf8(path, &ok);
    if (!ok) return Json();
    std::string err;
    Json j = Json::parse(text, &err);
    if (!err.empty()) TLOG("menus: %s: %s", narrow(path).c_str(), err.c_str());
    return j;
}

std::wstring replaceAll(std::wstring s, const std::wstring& from, const std::wstring& to) {
    for (size_t pos = 0; (pos = s.find(from, pos)) != std::wstring::npos; pos += to.size()) s.replace(pos, from.size(), to);
    return s;
}

std::wstring fileName(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

// «&Файл» → «Файл», «Сохранить\tCtrl+S» → («Сохранить», «Ctrl+S»)
void splitNativeTitle(const std::wstring& raw, std::wstring& title, std::wstring& keys) {
    std::wstring s;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == L'&') {
            if (i + 1 < raw.size() && raw[i + 1] == L'&') { s += L'&'; ++i; }
            continue;
        }
        s += raw[i];
    }
    size_t tab = s.find(L'\t');
    title = tab == std::wstring::npos ? s : s.substr(0, tab);
    keys = tab == std::wstring::npos ? L"" : s.substr(tab + 1);
}

std::wstring userName() {
    wchar_t buf[256];
    DWORD size = (DWORD)std::size(buf);
    return GetUserNameW(buf, &size) ? std::wstring(buf) : std::wstring();
}

void focusTarget(HWND hwnd) {
    if (hwnd && IsWindow(hwnd) && GetForegroundWindow() != hwnd) activateWindow(hwnd);
}

// Роль пункта меню программы, который у Mac живёт в меню программы: «О программе», «Настройки…», «Выход»
enum class Role { None, About, Settings, Quit };

Role roleOf(const std::wstring& title) {
    std::wstring t = toLower(title);
    while (!t.empty() && (t.back() == L'.' || t.back() == L'…' || t.back() == L' ')) t.pop_back();
    auto starts = [&t](const wchar_t* p) { return t.rfind(p, 0) == 0; };
    if (starts(L"about ") || t == L"about" || starts(L"о программе")) return Role::About;
    if (t == L"preferences" || t == L"settings" || t == L"options" || t == L"настройки" || t == L"параметры" ||
        t == L"configure krita" || t == L"настроить krita")
        return Role::Settings;
    if (t == L"exit" || t == L"quit" || starts(L"quit ") || t == L"выход" || t == L"выйти") return Role::Quit;
    return Role::None;
}

bool isHelpTitle(const std::wstring& title) {
    const std::wstring t = toLower(title);
    return t == L"справка" || t == L"help" || t == L"?" || t == L"помощь";
}
bool isWindowTitle(const std::wstring& title) {
    const std::wstring t = toLower(title);
    return t == L"окно" || t == L"window" || t == L"окна" || t == L"windows";
}
bool isEditTitle(const std::wstring& title) {
    const std::wstring t = toLower(title);
    return t == L"правка" || t == L"edit" || t == L"изменить" || t == L"редактирование";
}

// Пункт Win32-меню с такой ролью (на верхнем уровне подменю строки): номер команды и доступность
struct NativeRole {
    UINT id = 0;
    bool found = false, enabled = false;
};
NativeRole findNativeRole(HWND hwnd, Role role) {
    NativeRole r;
    HMENU bar = hwnd ? GetMenu(hwnd) : nullptr;
    if (!bar || !IsMenu(bar)) return r;
    const int n = GetMenuItemCount(bar);
    for (int i = 0; i < n && !r.found; ++i) {
        HMENU sub = GetSubMenu(bar, i);
        if (!sub) continue;
        const int m = GetMenuItemCount(sub);
        for (int k = 0; k < m; ++k) {
            MENUITEMINFOW mii{sizeof(mii)};
            mii.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU;
            if (!GetMenuItemInfoW(sub, k, TRUE, &mii) || (mii.fType & MFT_SEPARATOR) || mii.hSubMenu) continue;
            wchar_t text[256] = {};
            if (GetMenuStringW(sub, k, text, (int)std::size(text), MF_BYPOSITION) <= 0) continue;
            std::wstring title, keys;
            splitNativeTitle(text, title, keys);
            if (roleOf(title) != role) continue;
            r.id = mii.wID;
            r.found = true;
            r.enabled = !(mii.fState & (MFS_DISABLED | MFS_GRAYED));
            break;
        }
    }
    return r;
}

// Окно Chromium (Electron, браузер): своей строки меню наружу не отдаёт
bool electron(HWND hwnd) {
    wchar_t cls[64] = {};
    return hwnd && GetClassNameW(hwnd, cls, (int)std::size(cls)) && wcscmp(cls, L"Chrome_WidgetWin_1") == 0;
}

void postCommand(HWND hwnd, UINT id) {
    focusTarget(hwnd);
    if (!PostMessageW(hwnd, WM_COMMAND, MAKEWPARAM(id, 0), 0)) TLOG("menu: WM_COMMAND %u not delivered (%lu)", id, GetLastError());
}

// Подменю Win32-приложения. Приложение обновляет пункты в WM_INITMENUPOPUP — шлём его перед чтением. Пункты с ролью
// «О программе», «Настройки», «Выход» — уже в меню программы (как у Mac), здесь их нет
std::vector<MenuItem> readNativeMenu(HWND hwnd, HMENU menu, int index, bool mac, bool elevated, bool search) {
    std::vector<MenuItem> items;
    if (search) {
        MenuItem s;
        s.search = true;
        s.icon = "magnifyingglass";
        items.push_back(std::move(s));
    }
    DWORD_PTR res = 0;
    if (!elevated) SendMessageTimeoutW(hwnd, WM_INITMENUPOPUP, (WPARAM)menu, MAKELPARAM(index, FALSE), SMTO_ABORTIFHUNG, 150, &res);
    int count = GetMenuItemCount(menu);
    for (int k = 0; k < count; ++k) {
        MENUITEMINFOW mii{sizeof(mii)};
        mii.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU;
        if (!GetMenuItemInfoW(menu, k, TRUE, &mii)) continue;
        if (mii.fType & MFT_SEPARATOR) {
            if (!items.empty() && !items.back().separator) items.push_back(MenuItem::sep());
            continue;
        }
        wchar_t text[512] = {};
        if (GetMenuStringW(menu, k, text, (int)std::size(text), MF_BYPOSITION) <= 0) continue; // owner-draw без текста
        MenuItem m;
        std::wstring keyText;
        splitNativeTitle(text, m.title, keyText);
        if (!mii.hSubMenu && roleOf(m.title) != Role::None) continue;
        m.raw = true; // меню самой программы — на её языке
        KeyCombo combo = parseKeys(keyText);
        m.shortcut = combo.valid() ? formatShortcut(combo, mac) : keyText;
        // Программа администратора: команду ей не передать (UIPI) — пункты видно, но они серые
        m.enabled = !elevated && !(mii.fState & (MFS_DISABLED | MFS_GRAYED));
        m.checked = (mii.fState & MFS_CHECKED) != 0;
        if (mii.hSubMenu) {
            HMENU sub = mii.hSubMenu;
            m.populate = [hwnd, sub, k, mac, elevated] { return readNativeMenu(hwnd, sub, k, mac, elevated, false); };
        } else {
            UINT id = mii.wID;
            m.action = [hwnd, id] { postCommand(hwnd, id); };
        }
        items.push_back(std::move(m));
    }
    while (!items.empty() && items.back().separator) items.pop_back();
    if (!items.empty() && items.front().separator) items.erase(items.begin());
    for (size_t i = 1; i < items.size(); ++i)
        if (items[i].separator && items[i - 1].separator) items.erase(items.begin() + i--);
    return items;
}

// ── Меню, которое программа отдаёт сама ([M] у Mac строка меню — всегда меню самой программы) ──────────────────
// Программы со своей отрисовкой меню (Lumity — egui) снаружи меню не показывают: ни Win32, ни UI Automation. Такая
// программа публикует меню JSON-ом в общей памяти «Local\TahoeShell.AppMenu.<pid>» (заголовок «TSAM», счётчик —
// нечётный, пока пишется, длина, текст) и ставит окну свойство «TahoeShell.AppMenu»; выбранный пункт уходит ей
// WM_COPYDATA (dwData «TSMC», текст — id пункта). Оболочка держит «Local\TahoeShell.AppMenuHost» (своё окно):
// по нему программа знает, что строка меню здесь, и шлёт «TahoeShell.AppMenuChanged», когда набор меню сменился.
constexpr uint32_t kAppMenuMagic = 'T' | ('S' << 8) | ('A' << 16) | ((uint32_t)'M' << 24);
constexpr ULONG_PTR kAppMenuCommand = 'T' | ('S' << 8) | ('M' << 16) | ((uint32_t)'C' << 24);

// Опубликованное меню окна (свежее — читается при каждом открытии меню); пусто — программа меню не публикует
Json readPublishedMenu(HWND hwnd) {
    if (!hwnd || !GetPropW(hwnd, L"TahoeShell.AppMenu")) return Json();
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    const std::wstring name = L"Local\\TahoeShell.AppMenu." + std::to_wstring(pid);
    HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str());
    if (!h) return Json();
    std::string text;
    if (const uint8_t* base = (const uint8_t*)MapViewOfFile(h, FILE_MAP_READ, 0, 0, 0)) {
        MEMORY_BASIC_INFORMATION mbi{};
        const size_t size = VirtualQuery(base, &mbi, sizeof(mbi)) ? mbi.RegionSize : 0;
        auto u32 = [base](size_t at) { return *(const volatile uint32_t*)(base + at); };
        for (int attempt = 0; attempt < 20 && size >= 12; ++attempt) {
            if (u32(0) != kAppMenuMagic) break;
            const uint32_t seq = u32(4);
            if (seq & 1) { Sleep(1); continue; } // программа как раз пишет
            const uint32_t len = u32(8);
            if (len > size - 12) break;
            text.assign((const char*)base + 12, len);
            if (u32(4) == seq) break;
            text.clear();
        }
        UnmapViewOfFile(base);
    }
    CloseHandle(h);
    if (text.empty()) return Json();
    std::string err;
    Json j = Json::parse(text, &err);
    if (!err.empty() || !j["menus"].isArray()) return Json();
    return j;
}

// Выбранный пункт — программе (её окно и так активно: окна меню оболочки фокус не берут)
void sendAppCommand(HWND hwnd, const std::string& id) {
    if (!IsWindow(hwnd) || id.empty()) return;
    focusTarget(hwnd);
    COPYDATASTRUCT cds{kAppMenuCommand, (DWORD)id.size(), (PVOID)id.data()};
    DWORD_PTR res = 0;
    SendMessageTimeoutW(hwnd, WM_COPYDATA, 0, (LPARAM)&cds, SMTO_ABORTIFHUNG | SMTO_NORMAL, 1000, &res);
}

std::vector<MenuItem> publishedItems(HWND hwnd, const Json& items, bool mac, bool search) {
    std::vector<MenuItem> out;
    if (search) {
        MenuItem s;
        s.search = true;
        s.icon = "magnifyingglass";
        out.push_back(std::move(s));
    }
    for (const Json& j : items.items()) {
        if (j["separator"].boolean()) {
            if (!out.empty() && !out.back().separator) out.push_back(MenuItem::sep());
            continue;
        }
        MenuItem m;
        m.title = widen(j["title"].str(""));
        if (m.title.empty()) continue;
        const bool sub = j["items"].isArray() && j["items"].size() > 0;
        if (!sub && roleOf(m.title) != Role::None) continue; // [M] «О программе», «Настройки», «Выход» — в меню программы
        m.raw = true; // меню самой программы — на её языке
        const std::wstring keys = widen(j["shortcut"].str(""));
        const KeyCombo combo = parseKeys(keys);
        m.shortcut = combo.valid() ? formatShortcut(combo, mac) : keys;
        m.enabled = j["enabled"].boolean(true);
        m.checked = j["checked"].boolean(false);
        if (sub) {
            m.children = publishedItems(hwnd, j["items"], mac, false);
        } else {
            const std::string id = j["id"].str("");
            if (id.empty()) m.enabled = false;
            m.action = [hwnd, id] { sendAppCommand(hwnd, id); };
        }
        out.push_back(std::move(m));
    }
    while (!out.empty() && out.back().separator) out.pop_back();
    if (!out.empty() && out.front().separator) out.erase(out.begin());
    return out;
}

// Пункт опубликованного меню с ролью «О программе» / «Настройки» / «Выход» (на любом уровне)
struct PublishedRole {
    std::string id;
    bool found = false, enabled = false;
};
PublishedRole findPublishedRole(const Json& items, Role role) {
    for (const Json& j : items.items()) {
        if (j["items"].isArray() && j["items"].size() > 0) {
            PublishedRole r = findPublishedRole(j["items"], role);
            if (r.found) return r;
            continue;
        }
        if (j["separator"].boolean() || roleOf(widen(j["title"].str(""))) != role) continue;
        return PublishedRole{j["id"].str(""), true, j["enabled"].boolean(true)};
    }
    return {};
}

HANDLE g_appMenuHost = nullptr;

std::wstring pathKey(const uiamenu::Path& path) {
    std::wstring k;
    for (auto& s : path) k += (k.empty() ? L"" : L"›") + s.name;
    return k;
}

// Команда оболочки над объектом — как пункт его меню Windows («pintohome» — «Закрепить на панели быстрого доступа»)
void verb(const std::wstring& parsing, const char* name) {
    ComPtr<IShellItem> item;
    ComPtr<IContextMenu> cm;
    if (FAILED(SHCreateItemFromParsingName(parsing.c_str(), nullptr, IID_PPV_ARGS(&item))) ||
        FAILED(item->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&cm))))
        return;
    HMENU menu = CreatePopupMenu();
    cm->QueryContextMenu(menu, 0, 1, 0x7FFF, CMF_NORMAL);
    CMINVOKECOMMANDINFOEX ici{sizeof(ici)};
    ici.lpVerb = name;
    ici.nShow = SW_SHOWNORMAL;
    if (FAILED(cm->InvokeCommand((CMINVOKECOMMANDINFO*)&ici))) TLOG("menu: verb %s failed", name);
    DestroyMenu(menu);
}

// Пункт с ролью среди пунктов меню (не подменю); −1 — нет
int findRole(const std::vector<uiamenu::Item>& items, Role role) {
    for (size_t k = 0; k < items.size(); ++k) {
        std::wstring title, keys;
        splitNativeTitle(items[k].title, title, keys);
        if (!items[k].submenu && roleOf(title) == role) return (int)k;
    }
    return -1;
}

// Читать меню программы с i-го по одному (в потоке UI Automation), пока не найдётся пункт с ролью, — нажать его
void searchRole(HWND hwnd, std::shared_ptr<const std::vector<uiamenu::Item>> titles, size_t i, Role role, std::function<void()> notFound) {
    if (i >= titles->size()) {
        if (notFound) notFound();
        return;
    }
    const uiamenu::Path path{uiamenu::Step{(int)i, (*titles)[i].title}};
    uiamenu::Reader::get().read(hwnd, path, [hwnd, titles, i, role, notFound, path](std::vector<uiamenu::Item> items) {
        if (int k = findRole(items, role); k >= 0) {
            uiamenu::Path p = path;
            p.push_back(uiamenu::Step{k, items[k].title});
            uiamenu::Reader::get().invoke(hwnd, p);
            return;
        }
        searchRole(hwnd, titles, i + 1, role, notFound);
    });
}

} // namespace

void MenuProvider::load(const std::wstring& configDir, const Config* cfg, WindowTracker* tracker) {
    cfg_ = cfg;
    tracker_ = tracker;
    std::wstring dir = configDir + L"\\menus";
    system_ = loadJson(dir + L"\\system.json");
    default_ = loadJson(dir + L"\\default.json");
    profiles_.clear();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*.json").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring name = toLower(fd.cFileName);
        if (name == L"system.json" || name == L"default.json") continue;
        Json j = loadJson(dir + L"\\" + fd.cFileName);
        if (!j.isObject()) continue;
        Profile p;
        for (auto& m : j["match"].items()) p.match.push_back(toLower(widen(m.str())));
        p.name = widen(j["name"].str(""));
        p.finder = j["finder"].boolean(false);
        p.menus = j["menus"];
        profiles_.push_back(std::move(p));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    TLOG("menus: %zu profiles", profiles_.size());
}

const MenuProvider::Profile* MenuProvider::profileFor(const AppIdentity& app) const {
    std::wstring exe = toLower(fileName(app.exePath));
    std::wstring aumid = toLower(app.aumid);
    for (auto& p : profiles_)
        for (auto& m : p.match)
            if ((!exe.empty() && m == exe) || (!aumid.empty() && m == aumid)) return &p;
    return nullptr;
}

std::wstring MenuProvider::profileName(const AppIdentity& app) const {
    if(!_wcsicmp(app.aumid.c_str(),L"TahoeShell.Finder")) return L"Finder";
    const Profile* p = profileFor(app);
    return p ? p->name : std::wstring();
}

std::wstring MenuProvider::substitute(std::wstring s, const AppContext& ctx) const {
    // Шаблон переводим до подстановки: «О программе «@app»» → «About @app» (готовую строку таблица уже не узнает)
    if (s.find(L'@') != std::wstring::npos) s = lang::tr(s);
    s = replaceAll(std::move(s), L"@app", ctx.name);
    return replaceAll(std::move(s), L"@user", userName());
}

std::wstring MenuProvider::shortcutText(const std::wstring& keys) const {
    if (keys.empty()) return {};
    KeyCombo k = parseKeys(keys);
    return k.valid() ? formatShortcut(k, cfg_->theme().menu.macShortcuts) : keys;
}

void MenuProvider::postUi(std::function<void()> fn) const {
    auto* f = new std::function<void()>(std::move(fn));
    if (!ui_ || !PostMessageW(ui_, WM_APP_DESKTOP, 0, reinterpret_cast<LPARAM>(f))) delete f;
}

std::function<void(std::function<void(std::vector<MenuItem>)>)> MenuProvider::recentItemsMenu() const {
    const size_t count = (size_t)std::max(0, cfg_->theme().menuBar.recentItems);
    const uint64_t cleared = (uint64_t)(cfg_->theme().menuBar.recentClearedAt * 1e7);
    const HWND ui = ui_;
    const auto setUser = setUser_;
    const appleicons::Style style = appleicons::styleFrom(cfg_->theme().iconAppearance, cfg_->isDark());
    return [count, cleared, ui, setUser, style](std::function<void(std::vector<MenuItem>)> deliver) {
        // Журнал запусков, ярлыки «Недавних» и значки — в своём потоке (оболочка отвечает не мгновенно)
        std::thread([count, cleared, ui, setUser, deliver, style] {
            const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            const RecentLists lists = readRecentItems(count, cleared);
            std::vector<MenuItem> items;
            auto add = [&items, style](const std::vector<RecentItem>& list, const wchar_t* title, bool docs) {
                if (list.empty()) return;
                if (!items.empty()) items.push_back(MenuItem::sep());
                items.push_back(MenuItem::section(title));
                for (const RecentItem& r : list) {
                    MenuItem m;
                    m.title = r.name;
                    m.raw = true; // имя программы или документа
                    // Программа с двойником на Mac — значок Apple из выгрузки, как в Dock
                    std::wstring apple;
                    if (!docs) {
                        const bool aumid = r.launch.rfind(L"aumid:", 0) == 0;
                        apple = appleicons::forWindowsApp(r.name, aumid ? std::wstring() : r.launch, aumid ? r.launch : std::wstring(), style, 32);
                    }
                    IconImage icon = IconLoader::loadNow(apple.empty() ? r.launch : apple, 32, {});
                    if (icon.valid()) {
                        auto img = std::make_shared<MenuImage>();
                        img->width = icon.width;
                        img->height = icon.height;
                        img->bgra = std::move(icon.pixels);
                        m.image = std::move(img);
                    }
                    const std::wstring launch = r.launch;
                    if (docs) m.action = [launch] { openShellPath(launch); };
                    else m.action = [launch] { launchApp(launch, {}); };
                    items.push_back(std::move(m));
                }
            };
            add(lists.apps, L"Программы", false);
            add(lists.docs, L"Документы", true);
            const bool any = !items.empty();
            if (!any) {
                MenuItem none;
                none.title = L"Нет недавних объектов";
                none.enabled = false;
                items.push_back(std::move(none));
            }
            items.push_back(MenuItem::sep());
            // «Очистить меню»: файлы Windows не трогаем — запоминаем момент, раньше которого объекты не показываются
            MenuItem clear;
            clear.title = L"Очистить меню";
            clear.enabled = any && (bool)setUser;
            clear.action = [setUser] {
                if (setUser) setUser("theme.menuBar.recentClearedAt", Json((double)fileTimeNow() / 1e7));
            };
            items.push_back(std::move(clear));
            if (SUCCEEDED(co)) CoUninitialize();
            auto* fn = new std::function<void()>([deliver, items = std::move(items)] { deliver(items); });
            if (!PostMessageW(ui, WM_APP_DESKTOP, 0, reinterpret_cast<LPARAM>(fn))) delete fn;
        }).detach();
    };
}

// ───────────────────────────── Finder ─────────────────────────────

bool MenuProvider::finderNeeds(const std::string& need, const AppContext& ctx) const {
    const bool known = finderFor_ == ctx.hwnd && finderState_.ok;
    const finder::State& st = finderState_;
    if (need == "window") return ctx.hwnd != nullptr;
    if (need == "desktop") return ctx.hwnd == nullptr;
    // Состояние окна ещё не пришло — пункт доступен (через миг придёт настоящее)
    if (need == "selection") return !known || !st.selection.empty();
    if (need == "selection-one") return !known || st.selection.size() == 1;
    if (need == "files") return !known || !st.selectionPaths.empty();
    if (need == "folder-selected") return !known || (st.selection.size() == 1 && st.selectionFolder);
    if (need == "link-selected") return !known || (st.selection.size() == 1 && st.selectionLink);
    if (need == "folder-on-disk") return !known || !st.folderPath.empty();
    return true;
}

std::function<void()> MenuProvider::finderAction(const std::string& op, const AppContext& ctx) const {
    const HWND hwnd = ctx.hwnd; // nullptr — рабочий стол
    const FinderHooks hooks = finderHooks_;
    auto ui = [this](std::function<void()> fn) { postUi(std::move(fn)); };
    // Действие над свежим состоянием окна — в потоке Проводника
    auto withState = [hwnd](std::function<void(const finder::State&)> fn) {
        return [hwnd, fn] { finder::state(hwnd, [fn](finder::State st) { if (st.ok) fn(st); }); };
    };
    if (op == "view-icons") return [hwnd] { finder::setView(hwnd, finder::ViewMode::Icons); };
    if (op == "view-list") return [hwnd] { finder::setView(hwnd, finder::ViewMode::List); };
    if (op == "view-columns") return [hwnd] { finder::setView(hwnd, finder::ViewMode::Columns); };
    if (op == "view-gallery") return [hwnd] { finder::setView(hwnd, finder::ViewMode::Gallery); };
    struct SortOp { const char* name; desk::SortKey key; };
    static const SortOp sorts[] = {{"sort-none", desk::SortKey::None},           {"sort-name", desk::SortKey::Name},
                                   {"sort-kind", desk::SortKey::Kind},           {"sort-opened", desk::SortKey::DateOpened},
                                   {"sort-modified", desk::SortKey::DateModified}, {"sort-created", desk::SortKey::DateCreated},
                                   {"sort-size", desk::SortKey::Size}};
    for (const SortOp& s : sorts)
        if (op == s.name) {
            const desk::SortKey key = s.key;
            return [hwnd, key] { finder::setSort(hwnd, key); };
        }
    if (op == "get-info")
        return withState([ui, hooks](const finder::State& st) {
            // [M] ⌘I без выделения — свойства открытой папки
            const std::wstring target = st.selection.empty() ? st.folder : st.selection.front();
            if (!target.empty() && hooks.getInfo) ui([hooks, target] { hooks.getInfo(target); });
        });
    if (op == "quick-look")
        return withState([ui, hooks](const finder::State& st) {
            if (!st.selection.empty() && hooks.quickLook) ui([hooks, sel = st.selection] { hooks.quickLook(sel); });
        });
    if (op == "duplicate") return withState([hwnd](const finder::State& st) { shellops::duplicate(st.selectionPaths, hwnd); });
    if (op == "alias") return withState([](const finder::State& st) { shellops::makeAliases(st.selectionPaths); });
    if (op == "compress") return withState([](const finder::State& st) { shellops::compress(st.selectionPaths); });
    if (op == "trash") return withState([hwnd](const finder::State& st) { shellops::trash(st.selectionPaths, hwnd); });
    if (op == "show-original")
        return withState([](const finder::State& st) {
            if (!st.selectionPaths.empty()) shellops::showOriginal(st.selectionPaths.front());
        });
    if (op == "add-sidebar")
        return withState([](const finder::State& st) {
            // [M] «Добавить в боковое меню» — «Закрепить на панели быстрого доступа» Проводника (его же команда)
            const std::wstring target = st.selection.size() == 1 && st.selectionFolder ? st.selection.front() : st.folder;
            if (!target.empty()) verb(target, "pintohome");
        });
    if (op == "copy-path") return withState([](const finder::State& st) {
        shellops::copyPathsAsText(st.selectionPaths.empty() ? std::vector<std::wstring>{st.folderPath} : st.selectionPaths);
    });
    if (op == "terminal") return withState([](const finder::State& st) {
        const std::wstring folder = st.selection.size() == 1 && st.selectionFolder && !st.selectionPaths.empty() ? st.selectionPaths.front()
                                                                                                                   : st.folderPath;
        if (!folder.empty()) shellops::terminal(folder, false);
    });
    if (op == "view-options") return [hooks] { if (hooks.viewOptions) hooks.viewOptions(); };
    if (op == "clean-up") return [hooks] { if (hooks.cleanUp) hooks.cleanUp(); };
    if (op == "empty-trash") return [hwnd] { finder::post([hwnd] { shellops::emptyRecycleBin(hwnd); }); };
    TLOG("menu: unknown finder op %s", op.c_str());
    return nullptr;
}

// ───────────────────────────── пункты из профилей ─────────────────────────────

MenuItem MenuProvider::buildItem(const Json& j, const AppContext& ctx) const {
    MenuItem m;
    // Пункты меню из config/menus — переводом «меню|…»: «Отменить» в меню — Undo, а не Cancel. Где одна строка в разных
    // меню по-английски разная («Увеличить»: в «Виде» — Zoom In, в «Окне» — Zoom), у пункта свой "en"
    m.title = substitute(lang::en() && j["en"].isString() ? widen(j["en"].str()) : lang::trc(L"меню", widen(j["title"].str(""))), ctx);
    m.raw = true; // уже переведено (trc), имя программы подставлено — второй раз через таблицу не нужно
    m.enabled = j["enabled"].boolean(true);
    if (j["icon"].isString()) m.icon = j["icon"].str();
    std::wstring keys = widen(j["keys"].str(""));
    std::wstring shown = widen(j["shortcut"].str(""));
    m.shortcut = shortcutText(shown.empty() ? keys : shown);
    if (j["items"].isArray()) m.children = buildItems(j["items"], ctx);
    if (j["recent"].boolean(false)) {
        // «Недавние документы, приложения и серверы: Нет» — пункт есть, но недоступен, как у Mac
        m.enabled = cfg_->theme().menuBar.recentItems > 0 && ui_;
        if (m.enabled) m.populateAsync = recentItemsMenu();
        return m;
    }
    HWND target = ctx.hwnd;
    if (!keys.empty()) {
        KeyCombo combo = parseKeys(keys);
        m.action = [combo, target] {
            focusTarget(target);
            sendKeys(combo);
        };
        if (ctx.elevated) m.enabled = false; // нажатия программе администратора не доходят (UIPI)
    } else if (j["url"].isString()) {
        // Адрес внутри браузера («chrome://settings»): новая вкладка, адрес, Enter — как набрал бы человек
        const std::wstring url = widen(j["url"].str());
        m.action = [url, target] {
            focusTarget(target);
            sendKeys(parseKeys(L"Ctrl+T"));
            Sleep(120); // вкладка открывается не мгновенно: строка адреса получает фокус чуть позже
            sendText(url + L"\n");
        };
        if (ctx.elevated) m.enabled = false;
    } else if (j["exec"].isString()) {
        // Своя программа с аргументами (zen.exe about:preferences — открывается в уже запущенной)
        const std::wstring exe = ctx.app.exePath, args = widen(j["exec"].str());
        m.enabled = !exe.empty();
        m.action = [exe, args] { launchApp(exe, args); };
    } else if (j["open"].isString()) {
        std::wstring path = widen(j["open"].str());
        std::wstring args = widen(j["args"].str(""));
        m.action = [path, args] { launchApp(path, args); };
    } else if (j["go"].isString()) {
        // «Переход» Finder: папка — в том же окне Проводника (рабочий стол — новое окно)
        const std::wstring path = widen(j["go"].str());
        m.action = [target, path] { finder::navigate(target, path); };
    } else if (j["finder"].isString()) {
        const std::string op = j["finder"].str();
        if (op == "open-with") {
            // «Открыть в программе ›»: программы для первого выделенного файла — из Windows, в потоке Проводника
            m.action = nullptr;
            m.populateAsync = [this, target](std::function<void(std::vector<MenuItem>)> deliver) {
                finder::state(target, [this, target, deliver](finder::State st) {
                    std::vector<MenuItem> items;
                    const std::wstring path = st.selectionPaths.empty() ? std::wstring() : st.selectionPaths.front();
                    if (!path.empty()) {
                        const auto apps = shellops::openWithApps(path);
                        for (size_t i = 0; i < apps.size(); ++i) {
                            MenuItem a;
                            a.title = apps[i].isDefault ? lang::trf(L"{0} (по умолчанию)", {apps[i].name}) : apps[i].name;
                            a.raw = true;
                            const int index = (int)i;
                            a.action = [path, index] { finder::post([path, index] { shellops::openWith(path, index); }); };
                            items.push_back(std::move(a));
                            if (apps[i].isDefault && apps.size() > 1) items.push_back(MenuItem::sep());
                        }
                        if (!items.empty() && !items.back().separator) items.push_back(MenuItem::sep());
                        MenuItem other;
                        other.title = L"Другое…";
                        other.action = [path, target] { finder::post([path, target] { shellops::openWithDialog(path, target); }); };
                        items.push_back(std::move(other));
                    }
                    postUi([deliver, items = std::move(items)] { deliver(items); });
                });
            };
        } else {
            m.action = finderAction(op, ctx);
            if (!m.action) m.enabled = false;
        }
    } else if (j["action"].isString()) {
        std::string name = j["action"].str();
        WindowTracker* tracker = tracker_;
        if (name == "app-settings" || name == "about-app" || name == "quit-app") {
            // Как у Mac: «О программе», «Настройки…», «Завершить» — команды самой программы, если в её меню такие есть
            const Role role = name == "app-settings" ? Role::Settings : name == "about-app" ? Role::About : Role::Quit;
            const NativeRole nr = findNativeRole(target, role);
            PublishedRole pr;
            if (!ctx.elevated) {
                const Json pub = readPublishedMenu(target);
                for (const Json& menu : pub["menus"].items())
                    if (!pr.found) pr = findPublishedRole(menu["items"], role);
            }
            if (pr.found) {
                // Меню, которое программа отдаёт сама: её же пункт
                const std::string id = pr.id;
                m.enabled = pr.enabled && !id.empty();
                m.action = [target, id] { sendAppCommand(target, id); };
            } else if (nr.found && !ctx.elevated) {
                const UINT id = nr.id;
                m.enabled = nr.enabled;
                m.action = [target, id] { postCommand(target, id); };
            } else if (role == Role::Settings && electron(target) && !ctx.elevated) {
                // Программы на Electron (VS Code, Obsidian, Claude, Slack…) переносят ⌘, с Mac как Ctrl+,
                const KeyCombo combo = parseKeys(L"Ctrl+,");
                m.shortcut = shortcutText(L"Ctrl+,");
                m.action = [combo, target] {
                    focusTarget(target);
                    sendKeys(combo);
                };
            } else if (auto it = uia_.find(target); it != uia_.end() && !it->second.probe.titles.empty()) {
                // Меню через UI Automation: команда программы ищется в её меню при нажатии; «О программе» и «Завершить»
                // без такой команды — свои (свойства файла программы, закрыть её окна)
                std::function<void()> own;
                if (role != Role::Settings) own = [name, target, tracker] { runBuiltinAction(name, target, tracker); };
                // Все меню программы уже читались, а «Настроек» в них нет — пункт серый
                bool all = true, found = false;
                for (size_t i = 0; i < it->second.probe.titles.size(); ++i) {
                    auto c = it->second.items.find(pathKey({uiamenu::Step{(int)i, it->second.probe.titles[i].title}}));
                    if (c == it->second.items.end()) all = false;
                    else found |= findRole(c->second, role) >= 0;
                }
                if (role == Role::Settings && all && !found) m.enabled = false;
                const int r = (int)role;
                m.action = [this, target, r, own] { uiaRole(target, r, own); };
            } else if (role == Role::Settings) {
                m.enabled = false; // у программы нет такой команды, видной снаружи — серый, как у Mac без настроек
            } else {
                m.enabled = builtinActionAvailable(name, target, tracker);
                m.action = [name, target, tracker] { runBuiltinAction(name, target, tracker); };
            }
        } else {
            m.enabled = m.enabled && builtinActionAvailable(name, target, tracker);
            m.action = [name, target, tracker] { runBuiltinAction(name, target, tracker); };
        }
    } else if (m.children.empty()) {
        m.enabled = false;
    }
    // Когда пункт доступен (иначе серый, как у Mac): "needs": "clipboard" | "window" | "selection" | …
    if (j["needs"].isString()) {
        const std::string need = j["needs"].str();
        if (need == "clipboard") m.enabled = m.enabled && CountClipboardFormats() > 0;
        else m.enabled = m.enabled && finderNeeds(need, ctx);
    }
    // Галочка у текущего вида и сортировки окна Проводника: "checked": "view:list", "sort:name"
    if (j["checked"].isString() && finderFor_ == ctx.hwnd && finderState_.ok) {
        const std::string c = j["checked"].str();
        const finder::State& st = finderState_;
        static const std::pair<const char*, finder::ViewMode> views[] = {{"view:icons", finder::ViewMode::Icons},
                                                                          {"view:list", finder::ViewMode::List},
                                                                          {"view:columns", finder::ViewMode::Columns},
                                                                          {"view:gallery", finder::ViewMode::Gallery}};
        for (auto& v : views)
            if (c == v.first) m.checked = st.view == v.second;
        static const std::pair<const char*, desk::SortKey> sorts[] = {
            {"sort:none", desk::SortKey::None},       {"sort:name", desk::SortKey::Name},
            {"sort:kind", desk::SortKey::Kind},       {"sort:opened", desk::SortKey::DateOpened},
            {"sort:modified", desk::SortKey::DateModified}, {"sort:created", desk::SortKey::DateCreated},
            {"sort:size", desk::SortKey::Size}};
        for (auto& s : sorts)
            if (c == s.first) m.checked = st.sort == s.second;
    }
    return m;
}

std::vector<MenuItem> MenuProvider::buildItems(const Json& items, const AppContext& ctx) const {
    std::vector<MenuItem> out;
    for (auto& j : items.items()) {
        if (j.isString()) {
            if (j.str() == "-") {
                if (!out.empty() && !out.back().separator) out.push_back(MenuItem::sep());
            } else if (j.str() == "@search") {
                // [M] поле поиска вверху «Справки»
                MenuItem s;
                s.search = true;
                s.icon = "magnifyingglass";
                out.push_back(std::move(s));
            } else if (j.str() == "@windows" && tracker_) {
                // Окна активного приложения [M] A9: по порядку создания, у каждого значок окна, текущее — с галочкой,
                // свёрнутые — с ромбом
                std::wstring key = ctx.app.key();
                std::vector<TrackedWindow> list;
                for (auto& w : tracker_->windows())
                    if (w.app.key() == key) list.push_back(w);
                std::stable_sort(list.begin(), list.end(), [](const TrackedWindow& a, const TrackedWindow& b) { return a.created < b.created; });
                for (auto& w : list) {
                    wchar_t title[256] = {};
                    GetWindowTextW(w.hwnd, title, (int)std::size(title));
                    MenuItem m;
                    m.title = title[0] ? title : ctx.name;
                    m.raw = true; // заголовок окна
                    m.titleIcon = "macwindow";
                    m.checked = w.hwnd == ctx.hwnd;
                    m.diamond = !m.checked && w.minimized;
                    HWND target = w.hwnd;
                    m.action = [target] { activateWindow(target); };
                    out.push_back(std::move(m));
                }
            }
            continue;
        }
        if (!j.isObject()) continue;
        out.push_back(buildItem(j, ctx));
    }
    while (!out.empty() && out.back().separator) out.pop_back();
    return out;
}

MenuTitle MenuProvider::makeTitle(const Json& menu, const AppContext& ctx, bool finder) const {
    MenuTitle t;
    std::wstring title = widen(menu["title"].str(""));
    if (title == L"@logo") {
        t.logo = true;
        t.title = cfg_->theme().menuBar.logoGlyph;
    } else if (title == L"@app") {
        t.bold = true;
        t.title = ctx.name;
    } else {
        t.title = substitute(lang::en() && menu["en"].isString() ? widen(menu["en"].str()) : lang::trc(L"меню", title), ctx);
    }
    Json items = menu["items"];
    t.build = [this, items, ctx] { return buildItems(items, ctx); };
    if (finder) {
        // Меню Finder зависят от окна (выделено ли что-то, какой вид): открывается с прошлым состоянием, свежее — через миг
        t.buildAsync = [this, items, ctx](std::function<void(std::vector<MenuItem>)> deliver) {
            finder::state(ctx.hwnd, [this, items, ctx, deliver](finder::State st) {
                postUi([this, items, ctx, deliver, st = std::move(st)] {
                    finderState_ = st;
                    finderFor_ = ctx.hwnd;
                    deliver(buildItems(items, ctx));
                });
            });
        };
    }
    return t;
}

// ───────────────────────────── меню самой программы ─────────────────────────────

std::vector<MenuTitle> MenuProvider::nativeMenus(const AppContext& ctx) const {
    std::vector<MenuTitle> out;
    if (!ctx.hwnd) return out;
    HMENU bar = GetMenu(ctx.hwnd);
    if (!bar || !IsMenu(bar)) return out;
    const bool mac = cfg_->theme().menu.macShortcuts;
    const bool elevated = ctx.elevated;
    HWND hwnd = ctx.hwnd;
    int n = GetMenuItemCount(bar);
    for (int i = 0; i < n; ++i) {
        wchar_t buf[256] = {};
        if (GetMenuStringW(bar, i, buf, (int)std::size(buf), MF_BYPOSITION) <= 0) continue;
        HMENU sub = GetSubMenu(bar, i);
        if (!sub) continue;
        MenuTitle t;
        std::wstring keys;
        splitNativeTitle(buf, t.title, keys);
        if (t.title.empty()) continue;
        const bool help = isHelpTitle(t.title);
        t.build = [hwnd, sub, i, mac, elevated, help] { return readNativeMenu(hwnd, sub, i, mac, elevated, help); };
        out.push_back(std::move(t));
    }
    return out;
}

std::vector<MenuItem> MenuProvider::fromUia(HWND hwnd, const uiamenu::Path& path, const std::vector<uiamenu::Item>& items, bool help) const {
    std::vector<MenuItem> out;
    if (help) {
        MenuItem s;
        s.search = true;
        s.icon = "magnifyingglass";
        out.push_back(std::move(s));
    }
    const bool mac = cfg_->theme().menu.macShortcuts;
    for (size_t i = 0; i < items.size(); ++i) {
        const uiamenu::Item& it = items[i];
        if (it.separator) {
            if (!out.empty() && !out.back().separator) out.push_back(MenuItem::sep());
            continue;
        }
        if (it.title.empty()) continue;
        MenuItem m;
        std::wstring keyText;
        splitNativeTitle(it.title, m.title, keyText); // Qt пишет сочетание прямо в название через Tab
        if (!it.submenu && roleOf(m.title) != Role::None) continue; // [M] «О программе», «Настройки», «Выход» — в меню программы
        if (keyText.empty()) keyText = it.accel;
        m.raw = true;
        const KeyCombo combo = parseKeys(keyText);
        m.shortcut = combo.valid() ? formatShortcut(combo, mac) : keyText;
        m.enabled = it.enabled;
        m.checked = it.checked;
        uiamenu::Path sub = path;
        sub.push_back(uiamenu::Step{(int)i, it.title});
        if (it.submenu) {
            m.populateAsync = [this, hwnd, sub](std::function<void(std::vector<MenuItem>)> deliver) {
                uiamenu::Reader::get().read(hwnd, sub, [this, hwnd, sub, deliver](std::vector<uiamenu::Item> items) {
                    postUi([this, hwnd, sub, deliver, items = std::move(items)] {
                        uia_[hwnd].items[pathKey(sub)] = items;
                        deliver(fromUia(hwnd, sub, items, false));
                    });
                });
            };
        } else {
            m.action = [hwnd, sub] {
                focusTarget(hwnd);
                uiamenu::Reader::get().invoke(hwnd, sub);
            };
        }
        out.push_back(std::move(m));
    }
    while (!out.empty() && out.back().separator) out.pop_back();
    return out;
}

std::vector<MenuTitle> MenuProvider::uiaMenus(const AppContext& ctx) const {
    std::vector<MenuTitle> out;
    const HWND hwnd = ctx.hwnd;
    if (!uiamenu::Reader::worthAsking(hwnd)) return out;
    if (uia_.size() > 64)
        for (auto it = uia_.begin(); it != uia_.end();) it = IsWindow(it->first) ? std::next(it) : uia_.erase(it);
    UiaEntry& e = uia_[hwnd];
    // Спросить окно (раз; без строки меню — снова не чаще раза в 5 с: программа могла ещё загружаться)
    const ULONGLONG now = GetTickCount64();
    if (!e.asked || (e.answered && e.probe.titles.empty() && e.probe.commands.empty() && now - e.askedAt > 5000)) {
        e.asked = true;
        e.askedAt = now;
        uiamenu::Reader::get().probe(hwnd, [this, hwnd](uiamenu::Probe p) {
            postUi([this, hwnd, p = std::move(p)] {
                UiaEntry& ent = uia_[hwnd];
                if (p.skipped) {
                    // Опрос сняли из очереди (быстро переключили окна): окно не спрошено — спросим при следующей сборке
                    // его меню; если оно сейчас впереди — сразу
                    if (!ent.answered) ent.asked = false;
                    if (refresh_) refresh_(hwnd);
                    return;
                }
                const bool changed = !ent.answered || ent.probe.titles.size() != p.titles.size() || ent.probe.commands.size() != p.commands.size();
                ent.answered = true;
                ent.probe = p;
                if (changed && (!p.titles.empty() || !p.commands.empty()) && refresh_) refresh_(hwnd);
            });
        });
    }
    if (!e.answered) return out;
    for (size_t i = 0; i < e.probe.titles.size(); ++i) {
        const uiamenu::Item& ti = e.probe.titles[i];
        MenuTitle t;
        std::wstring keys;
        splitNativeTitle(ti.title, t.title, keys);
        const uiamenu::Path path{uiamenu::Step{(int)i, ti.title}};
        const bool help = isHelpTitle(t.title);
        // Пункты — те, что видели в прошлый раз (или «Загрузка…»), настоящие — из другого потока
        t.build = [this, hwnd, path, help] {
            auto& cache = uia_[hwnd].items;
            auto it = cache.find(pathKey(path));
            if (it != cache.end()) return fromUia(hwnd, path, it->second, help);
            MenuItem wait;
            wait.title = L"Загрузка…";
            wait.enabled = false;
            return std::vector<MenuItem>{wait};
        };
        t.buildAsync = [this, hwnd, path, help](std::function<void(std::vector<MenuItem>)> deliver) {
            uiamenu::Reader::get().read(hwnd, path, [this, hwnd, path, help, deliver](std::vector<uiamenu::Item> items) {
                postUi([this, hwnd, path, help, deliver, items = std::move(items)] {
                    uia_[hwnd].items[pathKey(path)] = items;
                    deliver(fromUia(hwnd, path, items, help));
                });
            });
        };
        out.push_back(std::move(t));
    }
    if (out.empty() && !e.probe.commands.empty()) {
        // Строки меню нет, но программа назвала сочетания своих кнопок (WinUI, UWP) — меню «Команды» из них
        MenuTitle t;
        t.title = lang::tr(L"Команды");
        const auto commands = e.probe.commands;
        const bool mac = cfg_->theme().menu.macShortcuts;
        t.build = [hwnd, commands, mac] {
            std::vector<MenuItem> items;
            for (const auto& c : commands) {
                MenuItem m;
                m.title = c.title;
                m.raw = true;
                const KeyCombo combo = parseKeys(c.accel);
                m.shortcut = combo.valid() ? formatShortcut(combo, mac) : c.accel;
                m.enabled = c.enabled && combo.valid();
                m.action = [hwnd, combo] {
                    focusTarget(hwnd);
                    sendKeys(combo);
                };
                items.push_back(std::move(m));
            }
            return items;
        };
        out.push_back(std::move(t));
    }
    return out;
}

void MenuProvider::uiaRole(HWND hwnd, int role, std::function<void()> fallback) const {
    // Сначала — в уже прочитанных меню; нет — читаем меню программы по одному, пока не найдём пункт с этой ролью
    // («Настройки», «О программе», «Выход»); не нашли — fallback (в потоке интерфейса)
    auto& e = uia_[hwnd];
    for (size_t i = 0; i < e.probe.titles.size(); ++i) {
        const uiamenu::Path path{uiamenu::Step{(int)i, e.probe.titles[i].title}};
        auto it = e.items.find(pathKey(path));
        if (it == e.items.end()) continue;
        if (int k = findRole(it->second, (Role)role); k >= 0) {
            uiamenu::Path p = path;
            p.push_back(uiamenu::Step{k, it->second[k].title});
            uiamenu::Reader::get().invoke(hwnd, p);
            return;
        }
    }
    auto titles = std::make_shared<const std::vector<uiamenu::Item>>(e.probe.titles);
    auto done = [this, fallback] {
        if (fallback) postUi(fallback);
    };
    searchRole(hwnd, titles, 0, (Role)role, done);
}

std::vector<MenuTitle> MenuProvider::mergeAppMenus(std::vector<MenuTitle> own, const AppContext& ctx) const {
    std::vector<MenuTitle> out;
    const Json& defaults = default_["menus"];
    auto standard = [&](const char* title) -> std::optional<MenuTitle> {
        for (auto& m : defaults.items())
            if (m["title"].str("") == title) return makeTitle(m, ctx);
        return std::nullopt;
    };
    if (auto app = standard("@app")) out.push_back(std::move(*app));
    bool hasEdit = false, hasWindow = false;
    size_t helpAt = own.size();
    for (size_t i = 0; i < own.size(); ++i) {
        hasEdit |= isEditTitle(own[i].title);
        hasWindow |= isWindowTitle(own[i].title);
        if (isHelpTitle(own[i].title)) helpAt = i;
    }
    // [M] у каждой программы Mac есть «Правка» (после «Файла») и «Окно» (перед «Справкой»)
    if (!hasWindow)
        if (auto w = standard("Окно")) own.insert(own.begin() + helpAt, std::move(*w));
    if (!hasEdit)
        if (auto e = standard("Правка")) own.insert(own.begin() + std::min<size_t>(1, own.size()), std::move(*e));
    bool hasHelp = false;
    for (auto& t : own) hasHelp |= isHelpTitle(t.title);
    if (!hasHelp)
        if (auto h = standard("Справка")) own.push_back(std::move(*h));
    for (auto& t : own) out.push_back(std::move(t));
    return out;
}

std::vector<MenuTitle> MenuProvider::build(const AppContext& source) const {
    AppContext ctx = source;
    ctx.elevated = ctx.hwnd && isElevatedWindow(ctx.hwnd);
    std::vector<MenuTitle> out;
    // Меню, которое программа отдаёт сама, — её имя жирным (как она себя называет) и её меню
    const Json pub = ctx.elevated ? Json() : readPublishedMenu(ctx.hwnd);
    if (pub["menus"].size() > 0 && !pub["app"].str("").empty()) ctx.name = widen(pub["app"].str());
    if (system_["menus"].size() > 0) out.push_back(makeTitle(system_["menus"][0], ctx));
    if(!ctx.elevated && ctx.hwnd && !_wcsicmp(ctx.app.aumid.c_str(),L"TahoeShell.Finder") && finder::isBrowserWindow(ctx.hwnd)) {
        ctx.name=L"Finder";
        using F=finder::Command;
        struct Item {F op;const wchar_t* label;const wchar_t* shortcut=L"";};
        std::vector<MenuTitle> titles;
        auto menu=[&](const wchar_t* label,std::vector<Item> commands) {
            MenuTitle t;t.title=lang::tr(label);
            DWORD owner=0;GetWindowThreadProcessId(ctx.hwnd,&owner);
            t.build=[this,h=ctx.hwnd,owner,commands=std::move(commands)] {
                std::vector<MenuItem> rows;
                const auto flags=UINT(ULONG_PTR(GetPropW(h,finder::kBrowserFlags)));
                for(auto cmd:commands) {
                    if(!cmd.label) {rows.push_back(MenuItem::sep());continue;}
                    MenuItem row;
                    row.title=cmd.label;row.shortcut=shortcutText(cmd.shortcut);
                    row.checked=finder::checked(cmd.op,flags);
                    row.enabled=finder::enabled(cmd.op,flags);
                    row.action=[h,owner,op=cmd.op] {
                        DWORD pid=0;
                        if(GetWindowThreadProcessId(h,&pid) && pid==owner && finder::isBrowserWindow(h))
                            PostMessageW(h,finder::kBrowserCommand,WPARAM(op),0);
                    };
                    rows.push_back(std::move(row));
                }
                return rows;
            };
            titles.push_back(std::move(t));
        };
        Item sep{F{},nullptr};
        menu(L"Файл",{{F::NewWindow,L"Новое окно",L"Ctrl+N"},{F::NewTab,L"Новая вкладка",L"Ctrl+T"},
            {F::ReopenTab,L"Вернуть закрытую вкладку",L"Ctrl+Shift+T"},sep,
            {F::Folder,L"Новая папка…",L"Ctrl+Shift+N"},{F::Rename,L"Переименовать…",L"F2"},
            {F::Pack,L"Сжать в ZIP…",L"Ctrl+K"},{F::Inspect,L"Посмотреть содержимое ZIP"},
            {F::Trash,L"Переместить в Корзину…",L"Del"},{F::Transfer,L"Ход операции…"},sep,
            {F::Preview,L"Быстрый просмотр",L"Space"},{F::Properties,L"Свойства",L"Ctrl+I"},
            {F::Explorer,L"Открыть в Проводнике"},sep,{F::CloseTab,L"Закрыть вкладку",L"Ctrl+W"}});
        menu(L"Вид",{{F::Icons,L"Значки",L"Ctrl+1"},{F::List,L"Список",L"Ctrl+2"},{F::Columns,L"Колонки",L"Ctrl+3"},
            {F::Gallery,L"Галерея",L"Ctrl+4"},sep,{F::Hidden,L"Показать скрытые файлы",L"Ctrl+Shift+."},
            {F::Refresh,L"Обновить",L"F5"}});
        menu(L"Переход",{{F::Back,L"Назад",L"Alt+Left"},{F::Forward,L"Вперёд",L"Alt+Right"},
            {F::Up,L"На уровень выше",L"Alt+Up"},sep,{F::Next,L"Следующая вкладка",L"Ctrl+Tab"},
            {F::Previous,L"Предыдущая вкладка",L"Ctrl+Shift+Tab"},sep,{F::Recent,L"Недавние"},
            {F::Search,L"Поиск",L"Ctrl+F"},{F::Address,L"Перейти к папке…",L"Ctrl+L"}});
        for(auto& t:mergeAppMenus(std::move(titles),ctx)) out.push_back(std::move(t));
        return out;
    }
    if (pub["menus"].size() > 0) {
        std::vector<MenuTitle> own;
        const HWND hwnd = ctx.hwnd;
        const bool mac = cfg_->theme().menu.macShortcuts;
        for (const Json& menu : pub["menus"].items()) {
            MenuTitle t;
            t.title = widen(menu["title"].str(""));
            if (t.title.empty()) continue;
            const bool help = isHelpTitle(t.title);
            const std::string title = menu["title"].str();
            // Пункты — заново при открытии (доступность, галочки, «Отменить: …» — как сейчас в программе)
            t.build = [hwnd, title, mac, help] {
                const Json now = readPublishedMenu(hwnd);
                for (const Json& m : now["menus"].items())
                    if (m["title"].str("") == title) return publishedItems(hwnd, m["items"], mac, help);
                return std::vector<MenuItem>{};
            };
            own.push_back(std::move(t));
        }
        if (!own.empty()) {
            for (auto& t : mergeAppMenus(std::move(own), ctx)) out.push_back(std::move(t));
            return out;
        }
    }

    if (const Profile* p = profileFor(ctx.app)) {
        if (p->finder && finderFor_ != ctx.hwnd) {
            // Другое окно Проводника: прежнее состояние не годится; свежее — заранее, к первому открытию меню
            finderState_ = finder::State{};
            finderFor_ = ctx.hwnd;
            const HWND hwnd = ctx.hwnd;
            finder::state(hwnd, [this, hwnd](finder::State st) {
                postUi([this, hwnd, st = std::move(st)] {
                    if (finderFor_ == hwnd) finderState_ = st;
                });
            });
        }
        for (auto& m : p->menus.items()) {
            // {"use": "Окно"} — меню из стандартного набора (default.json) как есть
            const Json* src = &m;
            if (m["use"].isString())
                for (auto& d : default_["menus"].items())
                    if (d["title"].str("") == m["use"].str()) src = &d;
            out.push_back(makeTitle(*src, ctx, p->finder));
        }
        return out;
    }
    std::vector<MenuTitle> own = nativeMenus(ctx);
    bool commandsOnly = false; // у программы нет строки меню — только «Команды» из её кнопок
    if (own.empty()) {
        own = uiaMenus(ctx);
        auto it = uia_.find(ctx.hwnd);
        commandsOnly = !own.empty() && it != uia_.end() && it->second.probe.titles.empty();
    }
    if (!own.empty() && !commandsOnly) {
        for (auto& t : mergeAppMenus(std::move(own), ctx)) out.push_back(std::move(t));
        return out;
    }
    // Стандартный набор; «Команды» (кнопки программы с сочетаниями) — перед «Окном»
    for (auto& m : default_["menus"].items()) {
        if (commandsOnly && m["title"].str("") == "Окно") out.push_back(std::move(own.front()));
        out.push_back(makeTitle(m, ctx));
    }
    return out;
}

void MenuProvider::startAppMenuHost(HWND notify) {
    if (g_appMenuHost || !notify) return;
    // Своё окно — программам, публикующим меню: «набор меню сменился» шлётся ему
    g_appMenuHost = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 16, L"Local\\TahoeShell.AppMenuHost");
    if (!g_appMenuHost) return;
    if (void* v = MapViewOfFile(g_appMenuHost, FILE_MAP_WRITE, 0, 0, 16)) {
        *(volatile uint64_t*)v = (uint64_t)(uintptr_t)notify;
        UnmapViewOfFile(v);
    }
}

UINT MenuProvider::appMenuChangedMessage() {
    static const UINT msg = RegisterWindowMessageW(L"TahoeShell.AppMenuChanged");
    return msg;
}

void MenuProvider::refreshWindow(HWND hwnd) const {
    if (refresh_) refresh_(hwnd);
}

} // namespace tahoe
