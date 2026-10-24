#include "ui/MenuProvider.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/AppleIcons.h"
#include "platform/Launcher.h"
#include "platform/WindowTracker.h"
#include "ui/MenuActions.h"
#include "platform/IconLoader.h"
#include "platform/RecentItems.h"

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

std::vector<MenuItem> MenuProvider::buildItems(const Json& items, const AppContext& ctx) const {
    std::vector<MenuItem> out;
    for (auto& j : items.items()) {
        if (j.isString()) {
            if (j.str() == "-") {
                out.push_back(MenuItem::sep());
            } else if (j.str() == "@windows" && tracker_) {
                // Окна активного приложения, текущее — с галочкой
                std::wstring key = ctx.app.key();
                for (auto& w : tracker_->windows()) {
                    if (w.app.key() != key) continue;
                    wchar_t title[256] = {};
                    GetWindowTextW(w.hwnd, title, (int)std::size(title));
                    MenuItem m;
                    m.title = title[0] ? title : ctx.name;
                    m.raw = true; // заголовок окна
                    m.checked = w.hwnd == ctx.hwnd;
                    HWND target = w.hwnd;
                    m.action = [target] { activateWindow(target); };
                    out.push_back(std::move(m));
                }
                if (!out.empty() && out.back().separator) out.pop_back();
            }
            continue;
        }
        if (!j.isObject()) continue;
        MenuItem m;
        // Пункты меню из config/menus — переводом «меню|…»: «Отменить» в меню — Undo, а не Cancel. Где одна строка в разных
        // меню по-английски разная («Увеличить»: в «Виде» — Zoom In, в «Окне» — Zoom), у пункта свой "en"
        m.title = substitute(lang::en() && j["en"].isString() ? widen(j["en"].str()) : lang::trc(L"меню", widen(j["title"].str(""))), ctx);
        m.raw = true; // уже переведено (trc), имя программы подставлено — второй раз через таблицу не нужно
        m.enabled = j["enabled"].boolean(true);
        if (j["icon"].isString()) {
            m.icon = j["icon"].str();
        }
        std::wstring keys = widen(j["keys"].str(""));
        std::wstring shown = widen(j["shortcut"].str(""));
        m.shortcut = shortcutText(shown.empty() ? keys : shown);
        if (j["items"].isArray()) m.children = buildItems(j["items"], ctx);
        if (j["recent"].boolean(false)) {
            // «Недавние документы, приложения и серверы: Нет» — пункт есть, но недоступен, как у Mac
            m.enabled = cfg_->theme().menuBar.recentItems > 0 && ui_;
            if (m.enabled) m.populateAsync = recentItemsMenu();
            out.push_back(std::move(m));
            continue;
        }
        HWND target = ctx.hwnd;
        if (!keys.empty()) {
            KeyCombo combo = parseKeys(keys);
            m.action = [combo, target] {
                focusTarget(target);
                sendKeys(combo);
            };
        } else if (j["open"].isString()) {
            std::wstring path = widen(j["open"].str());
            std::wstring args = widen(j["args"].str(""));
            m.action = [path, args] { launchApp(path, args); };
        } else if (j["action"].isString()) {
            std::string name = j["action"].str();
            WindowTracker* tracker = tracker_;
            m.action = [name, target, tracker] { runBuiltinAction(name, target, tracker); };
        } else if (m.children.empty()) {
            m.enabled = false;
        }
        out.push_back(std::move(m));
    }
    while (!out.empty() && out.back().separator) out.pop_back();
    return out;
}

MenuTitle MenuProvider::makeTitle(const Json& menu, const AppContext& ctx) const {
    MenuTitle t;
    std::wstring title = widen(menu["title"].str(""));
    if (title == L"@logo") {
        t.logo = true;
        t.title = cfg_->theme().menuBar.logoGlyph;
    } else if (title == L"@app") {
        t.bold = true;
        t.title = ctx.name;
    } else {
        t.title = substitute(lang::trc(L"меню", title), ctx);
    }
    Json items = menu["items"];
    t.build = [this, items, ctx] { return buildItems(items, ctx); };
    return t;
}

namespace {

// Чтение подменю Win32-приложения. Приложение обновляет пункты в WM_INITMENUPOPUP — шлём его перед чтением.
std::vector<MenuItem> readNativeMenu(HWND hwnd, HMENU menu, int index, bool mac) {
    std::vector<MenuItem> items;
    DWORD_PTR res = 0;
    SendMessageTimeoutW(hwnd, WM_INITMENUPOPUP, (WPARAM)menu, MAKELPARAM(index, FALSE), SMTO_ABORTIFHUNG, 150, &res);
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
        m.raw = true; // меню самой программы — на её языке
        KeyCombo combo = parseKeys(keyText);
        m.shortcut = combo.valid() ? formatShortcut(combo, mac) : keyText;
        m.enabled = !(mii.fState & (MFS_DISABLED | MFS_GRAYED));
        m.checked = (mii.fState & MFS_CHECKED) != 0;
        if (mii.hSubMenu) {
            HMENU sub = mii.hSubMenu;
            m.populate = [hwnd, sub, k, mac] { return readNativeMenu(hwnd, sub, k, mac); };
        } else {
            UINT id = mii.wID;
            m.action = [hwnd, id] {
                focusTarget(hwnd);
                PostMessageW(hwnd, WM_COMMAND, MAKEWPARAM(id, 0), 0);
            };
        }
        items.push_back(std::move(m));
    }
    while (!items.empty() && items.back().separator) items.pop_back();
    return items;
}

} // namespace

std::vector<MenuTitle> MenuProvider::nativeMenus(const AppContext& ctx) const {
    std::vector<MenuTitle> out;
    if (!ctx.hwnd) return out;
    HMENU bar = GetMenu(ctx.hwnd);
    if (!bar || !IsMenu(bar)) return out;
    const bool mac = cfg_->theme().menu.macShortcuts;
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
        t.build = [hwnd, sub, i, mac] { return readNativeMenu(hwnd, sub, i, mac); };
        out.push_back(std::move(t));
    }
    return out;
}

std::vector<MenuTitle> MenuProvider::build(const AppContext& ctx) const {
    std::vector<MenuTitle> out;
    if (system_["menus"].size() > 0) out.push_back(makeTitle(system_["menus"][0], ctx));

    if (const Profile* p = profileFor(ctx.app)) {
        for (auto& m : p->menus.items()) out.push_back(makeTitle(m, ctx));
        return out;
    }
    const Json& defaults = default_["menus"];
    auto native = nativeMenus(ctx);
    if (!native.empty()) {
        // Своё меню приложения (жирное имя) + настоящие меню программы + «Окно», если его нет
        for (auto& m : defaults.items())
            if (m["title"].str("") == "@app") out.push_back(makeTitle(m, ctx));
        bool hasWindow = false;
        for (auto& t : native) {
            std::wstring low = toLower(t.title);
            if (low == L"окно" || low == L"window") hasWindow = true;
        }
        size_t insertAt = native.size();
        for (size_t i = 0; i < native.size(); ++i) {
            std::wstring low = toLower(native[i].title);
            if (low == L"справка" || low == L"help" || low == L"?") insertAt = i;
        }
        std::vector<MenuTitle> merged = native;
        if (!hasWindow)
            for (auto& m : defaults.items())
                if (m["title"].str("") == "Окно") merged.insert(merged.begin() + insertAt, makeTitle(m, ctx));
        for (auto& t : merged) out.push_back(std::move(t));
        return out;
    }
    for (auto& m : defaults.items()) out.push_back(makeTitle(m, ctx));
    return out;
}

} // namespace tahoe
