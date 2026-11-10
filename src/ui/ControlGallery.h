#pragma once
#include "render/AppleIconDraw.h"
#include "ui/ControlPainter.h"
#include "ui/Controls.h"
#include "ui/GlassPopup.h"
#include "ui/SmoothScroll.h"
#include "ui/TextEdit.h"

namespace tahoe {

// Галерея «Изменить элементы управления» Tahoe [M] (Mac пользователя, rec13/rec14): стеклянное окно без заголовка.
// Слева — поиск и разделы (цветные значки, «Все элементы управления» сверху), справа — разделы с элементами
// настоящего размера Пункта управления и подписями, сверху «Предложения». У элемента под курсором — зелёный «+»:
// меню «Добавить в Пункт управления / в строку меню»; элемент можно и перетащить в Пункт управления.
// Внизу — подсказка и «Готово». Окно поверх всех, с клавиатурой (поиск сразу в фокусе); стоит по центру экрана —
// [M] rec15/16: его не двигают (заголовка нет). Прокрутка плавная.
class ControlGallery : public GlassPopup {
public:
    ControlGallery() {
        takesFocus = true;
        hideOnDeactivate = false;
        windowTitle = L"Изменить элементы управления";
    }
    void setControls(const Controls* c) { controls_ = c; }
    std::function<ID2D1Bitmap*()> artwork;                     // обложка «Исполняется» (её держит Пункт управления)
    // «+» у элемента: меню «Добавить в Пункт управления / в строку меню» с левым верхним углом в anchor (экран)
    std::function<void(ControlId, ControlSize, POINT anchor)> onAddMenu;
    // Перетаскивание элемента из галереи: экранные координаты курсора
    enum class Drag { Begin, Move, Drop, Cancel };
    std::function<void(Drag, ControlId, ControlSize, POINT)> onDrag;
    std::function<void()> onDone;                              // «Готово» или Esc

    // Открыть по центру монитора (по горизонтали) и чуть выше середины, как окна macOS
    void openOn(const MonitorInfo& monitor, Backdrop* backdrop);
    void refresh() { invalidate(); }                          // состояния элементов сменились

    // Самопроверка
    int testSearch(const std::wstring& query);  // сколько элементов осталось
    void testSelectCategory(int index);         // −1 — «Все элементы управления»
    int testItemCount() const { return (int)items_.size(); }
    int testSectionCount() const { return (int)sections_.size(); }
    // Центр элемента в галерее (pt от левого верхнего угла окна, с учётом прокрутки); false — его нет на экране
    bool testItemCenter(ControlId id, float& xPt, float& yPt) const;
    void testScroll(float pt);                  // прокрутить содержимое (сразу)
    void testWheel(int delta);                  // колесо над содержимым (плавно)
    float testScrollShown() const { return scroll_.value() / scale(); } // видимая прокрутка, pt
    float testScrollTarget() const { return scroll_.target() / scale(); }
    bool testLightTiles() const { return lightTiles_; }
    RECT testRect() const { return contentRect(); }

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    LPCWSTR cursorAt(POINT local) override;
    bool onKeyMsg(UINT msg, WPARAM wp) override;
    bool tickContent(double dt) override;
    void onActivated(bool active) override;
    void onTimer(UINT_PTR id) override;

private:
    struct Item {
        ControlId id;
        ControlSize size;
        RectF tile;                       // px, координаты содержимого без прокрутки
        std::vector<std::wstring> caption;
        float captionX = 0, captionW = 0; // середина и ширина подписи
    };
    struct Section {
        std::wstring title;
        float baseline = 0;               // px, без прокрутки
        float divider = -1;               // линия под разделом (−1 — нет)
    };
    struct SideItem {
        int category = -1;                // −1 — «Все элементы управления»
        RectF rect;                       // px, без прокрутки боковой панели
    };

    void layout();
    bool matches(const ControlInfo& c, const std::wstring& q) const;
    void setQuery(std::wstring q);
    void edited(TextEdit::Result r); // поле поиска изменилось (или сдвинулся курсор)
    void updateBlink();              // курсор мигает, пока поиск в фокусе и окно активно
    void selectCategory(int category);
    void clampScroll();
    void wheel(int delta, bool sidebar); // колесо: плавно прокрутить содержимое или боковую панель
    float contentViewBottom() const;      // низ видимой части содержимого (верх нижней панели), px
    RectF searchRect() const;
    RectF clearRect() const;
    RectF doneRect() const;
    RectF badgeRect(const Item& it) const; // «+», px окна (с прокруткой)
    RectF itemTile(const Item& it) const;  // плитка с прокруткой, px окна
    int itemAt(float x, float y) const;
    int sideItemAt(float x, float y) const;
    void forgetItems(); // перед сменой списка элементов: сбросить номера «под курсором», «с плюсом», «нажат»
    bool contentScrollbar(RectF& track, RectF& knob) const;
    bool sidebarScrollbar(RectF& track, RectF& knob) const;
    void drawSidebar(ID2D1DeviceContext* d2d, float a);
    void drawItems(ID2D1DeviceContext* d2d, float a);
    void drawBar(ID2D1DeviceContext* d2d, float a);
    void drawCategoryIcon(ID2D1DeviceContext* d2d, int category, RectF r, float a);
    Color label() const;

    const Controls* controls_ = nullptr;
    float width_ = 0, height_ = 0;
    std::vector<Item> items_;
    std::vector<Section> sections_;
    std::vector<SideItem> side_;
    float contentH_ = 0, sideH_ = 0;      // высота содержимого и списка разделов, px
    SmoothScroll scroll_, sideScroll_;    // содержимое и боковая панель, px
    int category_ = -1;                   // выбранный раздел, −1 — все
    std::wstring query_;
    TextEdit edit_;                       // поле поиска (курсор, выделение); query_ — то, что уже ищется
    bool selectingText_ = false;          // протягивают выделение в поле
    bool searchFocused_ = true;
    bool active_ = true;
    CaretBlink blink_;
    static constexpr UINT_PTR kCaretTimer = 1;
    bool lightTiles_ = true;              // белое содержимое плиток

    int hover_ = -1;                      // элемент под курсором («+» у него)
    Spring badgeT_{0};
    int badgeFor_ = -1;
    int sideHover_ = -1;
    int press_ = -1;                      // нажатый элемент (ещё не тянут)
    bool pressBadge_ = false;
    bool dragging_ = false;
    POINT pressAt_{};
    bool donePressed_ = false;
    int scrollDrag_ = 0;                  // 1 — бегунок содержимого, 2 — боковой панели
    float scrollGrab_ = 0;
    ComPtr<ID2D1PathGeometry> squircle_;
    PngCache appleIcons_; // значки Apple разделов (выгрузка с Mac)
};

} // namespace tahoe
