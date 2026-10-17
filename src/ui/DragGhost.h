#pragma once
#include "core/Config.h"
#include "core/Spring.h"
#include "render/Surface.h"

namespace tahoe {

// Иконка «в руке» при перетаскивании из Dock + облачко «пуф» при удалении.
// Отдельное окно поверх всего, прозрачное для мыши: иконка может уйти за пределы Dock.
class DragGhost {
public:
    void init(Device& dev, Config& cfg, std::function<void()> requestFrame);
    void destroy();

    void begin(ComPtr<ID2D1Bitmap1> tile, float tileSizePx, POINT screenCenter, float scale);
    void move(POINT screenCenter);
    void setRemoveLabel(bool show);
    void end();                     // иконка вернулась в Dock
    void poof(POINT screenCenter);  // иконку выбросили

    bool active() const { return visible_; }
    bool tick(double dt);
    void render();

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    void ensureWindow(int size);
    void place(POINT center);

    Device* dev_ = nullptr;
    Config* cfg_ = nullptr;
    std::function<void()> requestFrame_;
    HWND hwnd_ = nullptr;
    Surface surface_;
    int size_ = 0;
    float scale_ = 1;
    ComPtr<ID2D1Bitmap1> tile_;
    float tilePx_ = 0;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<IDWriteTextFormat> labelFormat_;
    bool visible_ = false;
    bool dragging_ = false;
    bool label_ = false;
    Spring labelA_{0};
    double poofTime_ = -1;          // < 0 — облачка нет
    bool dirty_ = false;
};

} // namespace tahoe
