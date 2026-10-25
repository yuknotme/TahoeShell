#pragma once
#include "ui/GlassPopup.h"

namespace tahoe {

// Переключатель программ Tahoe (Alt+Tab ≈ Cmd+Tab) [M] rec23-cmd-tab.mov: стеклянная панель по центру экрана, значки
// запущенных программ в порядке недавнего использования; у выбранной — светлый сквиркл под значком и подпись. Панель
// появляется сразу (быстрое Alt+Tab переключает без неё), выбор перескакивает без анимации, после выбора панель гаснет
// за ~0.2 с. Клавиши приходят из хука (platform/InputHooks: пока держат Alt — Tab, стрелки, Esc, Q, H наши), мышь —
// выбор наведением, нажатие открывает
class AppSwitcher : public GlassPopup {
public:
    struct App {
        std::wstring name;               // подпись (имена программ — как есть)
        std::vector<HWND> windows;       // окна в z-порядке (верхнее первое); у Finder без окон — пусто
        ComPtr<ID2D1Bitmap1> tile;       // значок, как в Dock: плитка в sRGB, сквиркл — по её центру
        bool finder = false;
    };
    AppSwitcher();
    // Alt+Tab (dir = +1) или Alt+Shift+Tab (−1): начать выбор, а если он уже идёт — сдвинуть выбранную
    void begin(std::vector<App> apps, const MonitorInfo& monitor, Backdrop* backdrop, int dir);
    void step(int dir);
    // Отпустили Alt (activate) или нажали Esc: выбор закончен, панель гаснет
    void finish(bool activate);
    // Окна поменялись, пока идёт выбор (Q закрыл программу): новый список, выбранная остаётся, если она ещё есть
    void refresh(std::vector<App> apps);
    bool choosing() const { return state_ != State::Idle; }
    const App* selected() const { return sel_ >= 0 && sel_ < (int)apps_.size() ? &apps_[sel_] : nullptr; }
    const std::vector<App>& apps() const { return apps_; }
    int selection() const { return sel_; }
    // Размер сквиркла значков в px для монитора (Dock строит плитки этого размера)
    float squircleFor(const MonitorInfo& monitor, size_t count) const;
    std::function<void(const App&)> onActivate;

    // Самопроверка
    bool panelShown() const { return state_ == State::Shown; }
    float panelOpacity() const { return (float)fadeOpacity(); }
    RectF testCellRect(int i) const;   // pt, координаты содержимого

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    bool hasOverGlass() const override { return true; }
    void drawOverGlass(ID2D1DeviceContext* d2d, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    bool tickContent(double dt) override;

private:
    enum class State { Idle, Pending, Shown };
    float fit(const MonitorInfo& monitor, size_t count) const; // доля размера ячейки: много программ — значки меньше
    void showPanel();
    RectF cellRect(int i) const;       // px, координаты содержимого
    int cellAt(POINT local) const;
    double fadeOpacity() const;

    State state_ = State::Idle;
    std::vector<App> apps_;
    int sel_ = 0;
    MonitorInfo target_;
    Backdrop* backdrop_ = nullptr;
    double pendingFor_ = 0;
    bool fading_ = false;
    double fadeT_ = 0;
    float k_ = 1;                      // доля размера ячейки (fit)
    POINT mouse_{-100000, -100000};    // где был курсор: выбор наведением — только когда мышь двигают
    int pressCell_ = -1;
};

} // namespace tahoe
