#pragma once
#include "core/Config.h"
#include "core/Json.h"
#include "platform/AppIdentity.h"
#include "ui/MenuModel.h"

namespace tahoe {

class WindowTracker;

struct AppContext {
    HWND hwnd = nullptr;
    AppIdentity app;
    std::wstring name;   // имя приложения в строке меню (жирным)
};

// Собирает заголовки строки меню для активного приложения:
//   1) профиль из config/menus/<имя>.json (match по имени exe или AUMID);
//   2) настоящее Win32-меню приложения (GetMenu) + меню приложения и «Окно» из default.json;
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
    std::vector<MenuTitle> build(const AppContext& ctx) const;
    // Имя из профиля (например, explorer.exe → Finder); пусто — если профиля нет
    std::wstring profileName(const AppIdentity& app) const;

private:
    struct Profile {
        std::vector<std::wstring> match; // нижний регистр: имена exe или AUMID
        std::wstring name;
        Json menus;
    };
    const Profile* profileFor(const AppIdentity& app) const;
    MenuTitle makeTitle(const Json& menu, const AppContext& ctx) const;
    std::vector<MenuItem> buildItems(const Json& items, const AppContext& ctx) const;
    std::vector<MenuTitle> nativeMenus(const AppContext& ctx) const;
    std::wstring substitute(std::wstring s, const AppContext& ctx) const;
    std::wstring shortcutText(const std::wstring& keys) const;
    // «Недавние объекты» (как у macOS): программы и документы с значками — собираются в фоновом потоке при наведении
    std::function<void(std::function<void(std::vector<MenuItem>)>)> recentItemsMenu() const;
    HWND ui_ = nullptr;
    std::function<void(const std::string&, Json)> setUser_;

    const Config* cfg_ = nullptr;
    WindowTracker* tracker_ = nullptr;
    Json system_, default_;
    std::vector<Profile> profiles_;
};

} // namespace tahoe
