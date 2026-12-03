#pragma once
#include "core/Config.h"
#include "core/Json.h"
#include "platform/AppIdentity.h"
#include "platform/FinderWindow.h"
#include "platform/UiaMenus.h"
#include "ui/MenuModel.h"

#include <map>

namespace tahoe {

class WindowTracker;

struct AppContext {
    HWND hwnd = nullptr;
    AppIdentity app;
    std::wstring name;   // имя приложения в строке меню (жирным)
    bool elevated = false; // окно программы администратора: нажатия и сообщения из оболочки до него не доходят (UIPI)
};

// Собирает заголовки строки меню для активного приложения:
//   1) профиль из config/menus/<имя>.json (match по имени exe или AUMID);
//   2) настоящее Win32-меню приложения (GetMenu) или строка меню через UI Automation (Qt, WPF, WinUI) — с меню
//      программы, «Правкой» и «Окном» из default.json, как у Mac: «О программе», «Настройки…» и «Выход» программы
//      переезжают в меню программы;
//   3) стандартный набор default.json.
// Первый заголовок — всегда меню-логотип из system.json.
class MenuProvider {
public:
    void load(const std::wstring& configDir, const Config* cfg, WindowTracker* tracker);
    // Окно потока интерфейса (фоновые потоки присылают ему готовые подменю — WM_APP_DESKTOP) и запись user.json:
    // для «Недавних объектов» меню-логотипа
    void setHost(HWND uiWindow, std::function<void(const std::string&, Json)> setUser) {
        ui_ = uiWindow;
        setUser_ = std::move(setUser);
    }
    // Строка меню окна стала известна позже (UI Automation ответил) — заголовки для hwnd пора собрать заново
    void setRefresh(std::function<void(HWND)> fn) { refresh_ = std::move(fn); }
    // Меню, которое программа отдаёт сама (Lumity): общая память «Local\TahoeShell.AppMenuHost» с окном notify — по
    // ней программа знает, что строка меню есть; сообщение «набор меню окна сменился» (wParam — окно программы)
    static void startAppMenuHost(HWND notify);
    static UINT appMenuChangedMessage();
    void refreshWindow(HWND hwnd) const;
    // Окна оболочки, которые открывают пункты Finder (в потоке интерфейса)
    struct FinderHooks {
        std::function<void(const std::wstring& parsing)> getInfo;              // «Свойства» (наше окно, как у Mac)
        std::function<void(const std::vector<std::wstring>& parsing)> quickLook; // «Быстрый просмотр»
        std::function<void()> viewOptions;                                      // «Показать параметры вида» (рабочий стол)
        std::function<void()> cleanUp;                                         // «Очистить» (рабочий стол)
    };
    void setFinderHooks(FinderHooks h) { finderHooks_ = std::move(h); }
    std::vector<MenuTitle> build(const AppContext& ctx) const;
    // Имя из профиля (например, explorer.exe → Finder); пусто — если профиля нет
    std::wstring profileName(const AppIdentity& app) const;

private:
    struct Profile {
        std::vector<std::wstring> match; // нижний регистр: имена exe или AUMID
        std::wstring name;
        bool finder = false;             // меню Finder: пункты зависят от окна Проводника (папка, выделенное, вид)
        Json menus;
    };
    // Строка меню программы, прочитанная через UI Automation (по окну), и пункты уже открывавшихся меню
    struct UiaEntry {
        bool asked = false, answered = false;
        ULONGLONG askedAt = 0;
        uiamenu::Probe probe;
        std::map<std::wstring, std::vector<uiamenu::Item>> items; // путь («Файл», «Файл›Экспорт») → пункты
    };
    const Profile* profileFor(const AppIdentity& app) const;
    MenuTitle makeTitle(const Json& menu, const AppContext& ctx, bool finder = false) const;
    std::vector<MenuItem> buildItems(const Json& items, const AppContext& ctx) const;
    MenuItem buildItem(const Json& j, const AppContext& ctx) const;
    std::vector<MenuTitle> nativeMenus(const AppContext& ctx) const;
    std::vector<MenuTitle> uiaMenus(const AppContext& ctx) const;
    std::vector<MenuItem> fromUia(HWND hwnd, const uiamenu::Path& path, const std::vector<uiamenu::Item>& items, bool help) const;
    // Своё меню программы и стандартные «Правка», «Окно», «Справка» вокруг меню самой программы
    std::vector<MenuTitle> mergeAppMenus(std::vector<MenuTitle> own, const AppContext& ctx) const;
    std::wstring substitute(std::wstring s, const AppContext& ctx) const;
    std::wstring shortcutText(const std::wstring& keys) const;
    void postUi(std::function<void()> fn) const;
    // Пункт Finder: действие над окном Проводника (или рабочим столом) и выделенным в нём
    std::function<void()> finderAction(const std::string& op, const AppContext& ctx) const;
    bool finderNeeds(const std::string& need, const AppContext& ctx) const;
    // «Настройки…», «О программе», «Завершить» программы с меню через UI Automation: найти такой пункт в её меню и нажать;
    // нет такого — fallback (role — Role из MenuProvider.cpp)
    void uiaRole(HWND hwnd, int role, std::function<void()> fallback) const;
    // «Недавние объекты» (как у macOS): программы и документы с значками — собираются в фоновом потоке при наведении
    std::function<void(std::function<void(std::vector<MenuItem>)>)> recentItemsMenu() const;
    HWND ui_ = nullptr;
    std::function<void(const std::string&, Json)> setUser_;
    std::function<void(HWND)> refresh_;
    FinderHooks finderHooks_;

    const Config* cfg_ = nullptr;
    WindowTracker* tracker_ = nullptr;
    Json system_, default_;
    std::vector<Profile> profiles_;
    mutable std::map<HWND, UiaEntry> uia_;
    // Последнее известное состояние окна Проводника (обновляется при каждом открытии меню Finder)
    mutable finder::State finderState_;
    mutable HWND finderFor_ = (HWND)-1;
};

} // namespace tahoe
