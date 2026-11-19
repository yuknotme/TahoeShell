#pragma once
#include "core/Spring.h"
#include "design/Design.h"
#include "platform/IconLoader.h"
#include "ui/GlassPopup.h"

namespace tahoe {

class WindowCaptures;

// Курсор идёт к прямоугольнику r наискосок [≈ подменю Mac, «menu aim»]: p — внутри треугольника с вершиной apex (откуда пошёл)
// и основанием — ближним к нему краем r (у Dock внизу — нижним, сбоку — обращённым к Dock), шире r на slack с каждой
// стороны, и к этому краю он приблизился хотя бы на minStep. dist — сколько ещё до края (≤ 0 — уже на его уровне)
bool aimsAt(POINT apex, POINT p, const RECT& r, DockEdge edge, float slack, float minStep, float* dist = nullptr);

// Окна программы над значком Dock при наведении (theme.dock.windowPreviews = "hover"). У Mac такого нет (окна — в меню
// значка и «Показать все окна»), поэтому сделано из того, что в оболочке уже есть: стекло и ячейки — как у переключателя
// программ (Alt+Tab), картинки окон — как в «Показать все окна» (захват окна, скруглённые углы, тень), «×» — как у
// закреплённого снимка. Ячейка под курсором осветляет стекло, картинка подрастает; щелчок — окно вперёд (свёрнутое
// разворачивается), «×» — закрыть окно.
// Окно панели — полоса над Dock целиком, а стекло в ней — своей формой: к соседнему значку панель переезжает и меняет
// размер пружиной (как подпись Dock), а не прыгает. Открывает Dock (курсор задержался на значке); закрывается сама, когда
// курсор ушёл и со значка, и с панели.
class WindowPreview : public GlassPopup {
public:
    // Откуда картинки: захваты окон и кадр, с которым окно свернулось в Dock (для обратного «Джинна»)
    void setSources(WindowCaptures* captures, std::function<bool(HWND, ComPtr<ID3D11Texture2D>&, RECT&)> minimizedPicture) {
        captures_ = captures;
        minimizedPicture_ = std::move(minimizedPicture);
    }
    // anchor — середина края значка, обращённого от края экрана (как у стопки); открыта — переезжает к нему
    void open(const std::vector<HWND>& windows, const std::wstring& appName, const IconImage& icon, POINT anchor,
              const MonitorInfo& monitor, Backdrop* backdrop, DockEdge edge);
    // Курсор над значком, для которого открыта панель (Dock), — пока он там или над панелью, она не закрывается
    void setDockHover(bool on);
    const std::vector<HWND>& windows() const { return shownWindows_; }
    std::vector<HWND> liveWindows() const; // чьи захваты держать, пока открыта (не свёрнутые)
    void framesArrived();                   // пришли кадры захватов — картинки окон свежее
    RECT screenRect() const;                // где стекло на экране (куда оно едет); закрыта — пусто

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    bool hasOverGlass() const override { return true; }
    void drawOverGlass(ID2D1DeviceContext* d2d, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    void onTimer(UINT_PTR id) override;
    bool tickContent(double dt) override;
    void onHide() override;

private:
    struct Card {
        HWND hwnd = nullptr;
        std::wstring title;
        bool minimized = false;
        float aspect = 1.6f;          // ширина к высоте окна
        ComPtr<ID2D1Bitmap1> bitmap;  // картинка окна (нет — карточка цвета окон со значком программы)
        uint64_t frames = 0;          // какой кадр захвата уже в картинке
        Spring lift{0};               // 0…1 — подрастает под курсором
        RectF cell, picture;          // в координатах панели (её левый верхний угол — 0, 0), px
    };
    struct Geometry {
        float x = 0, y = 0, w = 0, h = 0;
    };
    void layout();                           // ячейки и целевой размер панели
    Geometry target() const;                 // где панель должна стоять в полосе (px)
    RectF glassRect(float appear) const;     // стекло сейчас (с появлением), координаты содержимого
    D2D1_POINT_2F panelOrigin() const;       // левый верхний угол раскладки ячеек сейчас
    D2D1::Matrix3x2F appearTransform(float appear) const;
    bool refreshPicture(Card& c);
    int cardAt(POINT p) const;
    RectF closeRect(const Card& c) const;    // в координатах панели
    void scheduleClose();
    void closeWindow(int index);

    WindowCaptures* captures_ = nullptr;
    std::function<bool(HWND, ComPtr<ID3D11Texture2D>&, RECT&)> minimizedPicture_;
    std::vector<Card> cards_;
    std::vector<HWND> shownWindows_;
    std::wstring appName_;
    ComPtr<ID2D1Bitmap> icon_;
    IconImage iconImage_;
    bool iconDirty_ = false;
    POINT anchor_{};
    Backdrop* previewBackdrop_ = nullptr; // фон стекла, с которым открыта (пересборка после «закрыть окно»)
    DockEdge edge_ = DockEdge::Bottom;
    RECT band_{};                 // полоса над Dock на экране — окно панели
    float layoutW_ = 0, layoutH_ = 0; // размер панели по раскладке (px)
    float k_ = 1;                 // не поместилось — всё мельче
    Spring gx_{0}, gy_{0}, gw_{0}, gh_{0}; // стекло в полосе: переезд и смена размера
    Spring fade_{1};              // содержимое (окна другой программы проявляются)
    int hover_ = -1, pressed_ = -1;
    bool closeHover_ = false, closePressed_ = false;
    bool dockHover_ = false, selfHover_ = false;
    ULONGLONG lastRefresh_ = 0;
    POINT closeFrom_{};           // где был курсор, когда пошёл отсчёт закрытия (идёт к панели — подождать)
    ULONGLONG closeSince_ = 0;    // с какого времени панель ждёт закрытия
    bool closePending_ = false;
    bool refreshQueued_ = false;
    Font label_;
    static constexpr UINT_PTR kTimerClose = 1, kTimerRefresh = 2;
};

} // namespace tahoe
