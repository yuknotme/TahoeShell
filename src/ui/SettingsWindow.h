#pragma once
#include "core/Json.h"
#include "design/Design.h"
#include "platform/TrayHost.h"
#include "ui/GlassPopup.h"
#include "ui/SmoothScroll.h"
#include "ui/MenuModel.h"
#include "ui/TrayIconImage.h"

namespace tahoe {

// Настройки TahoeShell в стиле «Системных настроек» Tahoe: обычное окно со светофором, плавающая боковая
// панель с поиском и цветными значками разделов, «назад/вперёд» и заголовок раздела, сгруппированные строки
// (переключатели, ползунки, кнопки выбора, флажки, кнопки). Размеры — theme.settings, изменения — в user.json.
class SettingsWindow : public GlassPopup {
public:
    SettingsWindow() {
        windowMode = true;
        dismissOnOutsideClick = false;
        windowTitle = L"Настройки TahoeShell";
    }
    std::function<void(const std::string& path, Json value)> onChange;
    std::function<bool()> autostartGet;
    std::function<void(bool)> autostartSet;
    std::function<void()> onQuit, onOpenConfigFolder;
    std::function<void()> onEditControls; // галерея «Изменить элементы управления»
    // Меню кнопки выбора (как NSPopUpButton): пункты и левый верхний угол меню на экране.
    // Не задано — кнопка выбора просто переключает на следующий вариант
    std::function<void(std::vector<MenuItem> items, POINT anchor)> onPopupMenu;
    // Значки трея: в разделе «Строка меню» — список с переключателями «в строке меню» (как «Разрешить в строке меню»
    // в настройках Tahoe). Выключенные — в полосе под шевроном
    TrayHost* tray = nullptr;
    std::function<bool(const TrayIcon&)> isTrayPinned;
    std::function<void(const TrayIcon&, bool pinned)> onTrayPin;
    void trayChanged(); // значки появились или пропали — обновить список

    enum class PaneId { Dock, MenuBar, ControlCenter, Appearance, General, About };
    // Открыть по центру монитора (уже открытое — вывести вперёд) на нужном разделе
    void openCentered(const MonitorInfo& monitor, PaneId pane = PaneId::Dock);

    // Самопроверка
    void testSelectPane(int pane);
    int paneCount() const { return (int)panes_.size(); }
    PaneId currentPane() const { return panes_.empty() ? PaneId::Dock : panes_[pane_].id; }
    int testSearch(const std::wstring& query); // сколько разделов осталось в боковой панели
    bool testCanGoBack() const { return !back_.empty(); }
    void testGoBack() { goBack(); }
    // Открыть меню кнопки выбора по подписи строки текущего раздела; false — такой строки нет
    bool testOpenPopup(const std::wstring& label);

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    bool onKeyMsg(UINT msg, WPARAM wp) override;
    bool tickContent(double dt) override;
    void onActivated(bool active) override;

private:
    enum class RowKind { Switch, Slider, Segmented, Popup, Check, Button, Info, Text };
    struct Row {
        RowKind kind = RowKind::Info;
        std::wstring label;
        std::string path;                       // ключ в user.json ("theme.dock.iconSize"); "autostart" — автозапуск
        std::wstring section;                   // заголовок раздела над группой (у первой строки группы)
        bool group = false;                     // строка начинает новую группу
        std::function<bool()> on;               // переключатель, флажок: текущее значение
        Json onValue = Json(true), offValue = Json(false);
        std::function<void(bool)> toggle;       // своё действие вместо записи path (флажки модулей)
        uint64_t trayUid = 0;                   // строка значка трея: его картинка слева от подписи
        std::function<float()> number;          // ползунок
        float minV = 0, maxV = 1;
        std::function<std::string()> choice;    // сегменты, кнопка выбора
        std::vector<std::pair<std::string, std::wstring>> options;
        std::function<void()> action;           // кнопка
        std::wstring value;                     // сведение справа / надпись кнопки / текст описания
        std::string icon;                       // значок строки-флажка: SF Symbol, "bluetooth" — руна
        Color iconTint{};
        // Раскладка (px, координаты содержимого без прокрутки)
        RectF rect, control;
        bool first = false, last = false;       // края группы
        Spring knob{0};                         // положение «таблетки» переключателя
        bool knobInit = false;
    };
    struct Pane {
        PaneId id;
        std::wstring title;
        const char* glyph;
        Color tint;
        bool newGroup = false;                  // в боковой панели — с отступом от предыдущего раздела
        std::vector<Row> rows;
    };
    struct Item {
        int pane;
        RectF rect;
    };

    void buildPanes();
    void layout();
    void selectPane(int index, bool remember = true);
    void goBack();
    void goForward();
    std::vector<int> visiblePanes() const;
    void setQuery(std::wstring q);
    void toggleZoom();
    void commit(Row& r, Json value);
    void openPopup(Row& r);
    std::string ccListPath() const;
    void ensureFormats();

    // Рисование
    void drawSidebar(ID2D1DeviceContext* d2d, float a);
    void drawHeader(ID2D1DeviceContext* d2d, float a);
    void drawRows(ID2D1DeviceContext* d2d, float a);
    void drawRowIcon(ID2D1DeviceContext* d2d, const std::string& icon, Color tint, RectF r, float a);
    void fillShape(ID2D1DeviceContext* d2d, RectF r, float radius, Color c, int corners = 15);
    ID2D1SolidColorBrush* col(Color c, float a);

    // Попадания (px, координаты содержимого)
    int rowAt(float x, float y) const;
    int itemAt(float x, float y) const;
    int trafficAt(float x, float y) const;
    RectF trafficRect() const;
    RectF backRect() const;
    RectF forwardRect() const;
    RectF searchClearRect() const;

    std::vector<Pane> panes_;
    std::vector<Item> items_;
    int pane_ = 0;
    std::vector<int> back_, forward_;
    float width_ = 0, height_ = 0;
    RectF sidebar_, search_, nav_;
    SmoothScroll scroll_;     // плавная прокрутка раздела, px
    float contentH_ = 0;

    // Ввод
    int dragRow_ = -1;
    float dragValue_ = 0;
    int pressRow_ = -1;
    int pressNav_ = 0;                 // −1 назад, 1 вперёд
    bool movingWindow_ = false;
    POINT moveStart_{};
    bool trafficHover_ = false;
    int trafficPress_ = -1;
    bool active_ = true;
    bool searchFocused_ = false;
    std::wstring query_;
    double caretT_ = 0;
    bool caretOn_ = true;
    bool zoomed_ = false;
    RECT unzoomed_{};

    ComPtr<ID2D1PathGeometry> squircle_; // единичный сквиркл значков разделов
    std::map<uint64_t, ComPtr<ID2D1Bitmap>> trayBitmaps_; // картинки значков трея по serial
    void appendTrayRows(std::vector<Row>& rows);
    void drawTrayIcon(ID2D1DeviceContext* d2d, uint64_t uid, RectF r, float a);
    ComPtr<IDWriteTextFormat> desc_;     // описание с переносом строк
    float descSize_ = 0;
    Font body_, bodyRight_, bodyCenter_, title_, section_, sidebarText_;
};

} // namespace tahoe
