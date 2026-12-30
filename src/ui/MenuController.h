#pragma once
#include "ui/MenuPanel.h"

namespace tahoe {

class MenuBar;

// Ведёт открытое меню: стек панелей (корень + подменю), переключение заголовков наведением,
// клавиатура, закрытие по клику мимо. Пока меню открыто, ставятся низкоуровневые хуки мыши
// и клавиатуры — наши окна не активируются, и активное приложение остаётся активным (как в macOS).
class MenuController {
public:
    void init(const MenuPanel::Env& env);
    void destroy();
    // Где меню может стоять на мониторе (как visibleFrame у Mac): рабочая область на момент открытия и выше Dock, пока
    // он виден. Без него — рабочая область из MonitorInfo
    std::function<RECT(const MonitorInfo&)> workArea;
    // Перед открытием меню: обновить то, что видит его стекло (окна под меню, своё окно на новом месте)
    std::function<void()> beforeOpen;
    // Меню закрылись (все уровни)
    std::function<void()> afterClose;

    void openFromBar(MenuBar* bar, int titleIndex);
    // Открыть произвольное меню у точки (контекстные меню Dock и т.п.). flipRightX ≠ INT_MIN — не влезает вправо: правый край
    // меню встаёт сюда (контекстное меню у курсора — по другую сторону курсора, как в macOS)
    void openAt(std::vector<MenuItem> items, POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop, MenuPlace place = MenuPlace::Below,
                int flipRightX = INT_MIN);
    // Меню только что открыто нажатием кнопки мыши в точке press (кнопка выбора, как NSPopUpButton [M]): отпустили быстро,
    // не сдвинув мышь, — щелчок, меню остаётся открытым; повели или подержали — отпускание выбирает пункт под курсором,
    // а мимо пунктов закрывает меню без выбора
    void armPressRelease(POINT press);
    // Самопроверка: клавиша как от пользователя; глубина открытых панелей
    void testKey(DWORD vk) { if (depth_ > 0) onKey(vk); }
    void testType(const std::wstring& text); // набрать в поле поиска открытого меню («Справка»)
    int depth() const { return depth_; }
    MenuPanel* panelAt(int level) { return level < depth_ ? panels_[level].get() : nullptr; }
    void closeAll(bool animated);
    bool tracking() const { return tracking_; }
    MenuBar* bar() const { return bar_; }
    int barIndex() const { return barIndex_; }
    // События из потока хуков (App пересылает WM_APP_HOOK_MOUSE / WM_APP_HOOK_KEY)
    void onHookMouse(WPARAM msg, POINT pt, bool opener=false);
    void onHookKey(DWORD vk);

    bool tick(double dt);
    bool needsRender() const;
    void render();
    void forgetBackdrops();
    void requestSnapshot(std::wstring path, std::function<void()> done, int level = 0);

private:
    bool onMouse(WPARAM msg, POINT pt);
    bool onKey(DWORD vk);
    void startTracking();
    void stopTracking();
    void openRoot(std::vector<MenuItem> items, POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop, MenuPlace place = MenuPlace::Below,
                  int flipRightX = INT_MIN);
    void openSubmenu(int level, int index);
    // Подменю пункта index уровня level с готовыми пунктами; replace — пункты «пришли позже»: та же панель на том же
    // месте, без нового появления
    void showSubmenu(int level, int index, std::vector<MenuItem> children, bool replace);
    void asyncArrived(uint64_t token, std::vector<MenuItem> items);
    // Поле поиска (MenuItem::search) в верхней панели: буквы, Backspace, Esc — в поле; false — клавиша не для поля
    bool searchKey(DWORD vk);
    void updateSearch();
    void indexMenus(); // все пункты всех меню строки — для поиска (один раз за открытие)
    void truncate(int level); // закрыть панели глубже level
    void activate(int level, int index);
    MenuPanel& panel(int level);
    int deepestAt(POINT pt) const;
    int openedFromIndex(int level) const;

    MenuPanel::Env env_;
    std::vector<std::unique_ptr<MenuPanel>> panels_;
    int depth_ = 0;                 // сколько панелей открыто
    MenuBar* bar_ = nullptr;
    int barIndex_ = -1;
    bool tracking_ = false;
    POINT downPt_{};
    double openedAt_ = 0, now_ = 0;
    bool mouseDownInside_ = false;
    // Меню открыто нажатием (armPressRelease): где и когда нажали — до отпускания
    bool pressArmed_ = false;
    POINT pressPt_{};
    ULONGLONG pressAt_ = 0;
    // Набор букв в открытом меню (type-select): что набрано и когда последняя буква
    std::wstring typed_;
    double typedAt_ = -1e9;
    // Отложенное открытие подменю при наведении
    int pendingLevel_ = -1, pendingIndex_ = -1;
    double pendingTime_ = 0;
    MonitorInfo monitor_;
    Backdrop* backdrop_ = nullptr;
    std::vector<int> openedFrom_;    // какой пункт уровня l открыл подменю уровня l+1
    // Подменю, чьи пункты придут позже (MenuItem::populateAsync): чьё ждём, с какого времени, показано ли «Загрузка…»
    struct AsyncSub {
        int level = -1, index = -1;
        uint64_t token = 0;
        double since = 0;
        bool placeholder = false;
    };
    AsyncSub async_;
    uint64_t asyncToken_ = 0;
    uint64_t rootToken_ = 0; // меню строки, чьи пункты придут позже (MenuTitle::buildAsync): какое ждём
    // Поиск по пунктам меню («Справка»): в какой панели поле, набранное, пункты панели без поиска, найденное
    struct SearchEntry {
        MenuItem item;
        std::wstring where; // меню, где пункт («Файл», «Вид › Сортировать»)
        std::wstring low;   // название в нижнем регистре — для сравнения
    };
    int searchLevel_ = -1;
    std::wstring searchQuery_;
    std::vector<MenuItem> searchBase_;
    std::vector<SearchEntry> searchIndex_;
    bool searchIndexed_ = false;
};

} // namespace tahoe
