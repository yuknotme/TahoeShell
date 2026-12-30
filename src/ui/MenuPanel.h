#pragma once
#include "core/Config.h"
#include "core/Spring.h"
#include "design/Design.h"
#include "platform/Monitors.h"
#include "render/Backdrop.h"
#include "render/ColorProfile.h"
#include "render/GlassRenderer.h"
#include "render/Surface.h"
#include "ui/MenuModel.h"

#include <map>

namespace tahoe {

// Одна выпадающая панель меню (Liquid Glass). Окно полностью прозрачно для мыши:
// вводом во время открытого меню занимается MenuController через глобальные хуки.
class MenuPanel {
public:
    struct Env {
        Device* dev = nullptr;
        Config* cfg = nullptr;
        GlassRenderer* glass = nullptr;
        std::function<void()> requestFrame;
    };

    void init(const Env& env);
    void destroy();

    // anchor — левый верхний угол панели (экранные пиксели). Если справа не помещается —
    // панель ставится правым краем к flipRightX (для подменю — левый край родительского пункта).
    // place: Above — anchor — середина нижнего края панели (меню над иконкой Dock внизу); Right / Left — середина левого
    // / правого края (меню сбоку от иконки Dock слева / справа)
    void open(std::vector<MenuItem> items, POINT anchor, int flipRightX, const MonitorInfo& monitor, Backdrop* backdrop,
              MenuPlace place = MenuPlace::Below,bool submenu=false);
    // Пункты пришли позже («Загрузка…» → настоящие): та же панель на том же месте, без нового появления
    void replace(std::vector<MenuItem> items, POINT anchor, int flipRightX);
    void close(bool animated);
    bool isOpen() const { return open_; }
    bool visible() const { return open_ || opacity_.value() > 0.002; }

    bool contains(POINT screen) const { return PtInRect(&content_, screen) != FALSE; }
    int itemAt(POINT screen) const;
    int highlight() const { return highlight_; }
    void setHighlight(int index);
    int moveHighlight(int direction); // клавиатура: следующий доступный пункт
    // Набор букв (type-select): первый доступный пункт, чьё название (как оно показано) начинается с prefix, без учёта
    // регистра; −1 — такого нет
    int findPrefix(const std::wstring& prefix) const;
    int count() const { return (int)items_.size(); }
    MenuItem& item(int index) { return items_[index]; }
    RECT itemScreenRect(int index) const;
    const RECT& contentRect() const { return content_; }

    // Мигание выбранного пункта (как в macOS), затем done()
    void blink(std::function<void()> done);
    bool blinking() const { return (bool)blinkDone_; }

    bool tick(double dt);
    bool needsRender() const { return dirty_; }
    void render();

    // Захваты мониторов пересоздаются при смене мониторов — забываем старые указатели
    void forgetBackdrops() { regions_.clear(); backdrop_ = nullptr; }
    void requestSnapshot(std::wstring path, std::function<void()> done) { snapshotPath_ = std::move(path); snapshotDone_ = std::move(done); markDirty(); }

private:
    friend struct SurfaceTestPeer;
    struct Row {
        float y = 0, h = 0;
        ComPtr<IDWriteTextLayout> title, shortcut;
    };
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    void ensureWindow();
    void layoutRows();
    void markDirty();
    float pt(float v) const { return v * scale_; }

    Env env_;
    HWND hwnd_ = nullptr;
    Surface surface_;
    ColorLayer colorLayer_;   // содержимое (текст, значки, подсветка) — в цветах монитора, как у macOS
    Backdrop* backdrop_ = nullptr;
    std::map<Backdrop*, int> regions_;
    MonitorInfo monitor_;
    float scale_ = 1;
    float margin_ = 0;         // поле окна под тень, px
    RECT window_{}, content_{}; // экранные координаты
    std::vector<MenuItem> items_;
    std::vector<Row> rows_;
    float width_ = 0, height_ = 0;
    Font font_, headerFont_;
    bool hasIcons_ = false;          // есть ли в меню значки (тогда текст правее, по колонке значков)
    float textX_ = 0;
    float capY_ = 0;                 // середина заглавных относительно середины строки, px
    ComPtr<ID2D1SolidColorBrush> brush_;
    std::map<const MenuImage*, ComPtr<ID2D1Bitmap>> images_; // значки-картинки пунктов (на время, пока пункты те же)
    ID2D1Bitmap* imageFor(ID2D1DeviceContext* d2d, const MenuImage& img);
    int highlight_ = -1;
    bool open_ = false;
    friend struct SurfaceTestPeer;
    Spring opacity_{0};
    motion::Menu motionStyle_=motion::Menu::Fade;
    float pivotX_=0,pivotY_=0;
    int side_=1;
    bool submenu_=false;
    void conceal();
    std::function<void()> blinkDone_;
    double blinkTime_ = 0;
    bool dirty_ = false;
    bool showPending_ = false; // окно — на экран со своим первым кадром (см. open)
    std::wstring snapshotPath_;
    std::function<void()> snapshotDone_;
};

} // namespace tahoe
