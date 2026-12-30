#pragma once
#include "common.h"
#include "core/Config.h"
#include "platform/Monitors.h"
#include "render/Device.h"
#include "render/Surface.h"

namespace tahoe {

class WindowCaptures;

// Видимая часть окна на экране (без невидимых рамок); у свёрнутого — где оно встанет, когда развернут
RECT windowVisibleRect(HWND w, bool minimized);
// Часть crop текстуры src — своей картинкой D2D (копия на GPU: в src дальше пишет захват). «Показать все окна» и окна
// программы над значком Dock (WindowPreview)
ComPtr<ID2D1Bitmap1> croppedBitmap(Device& dev, ID3D11Texture2D* src, const RECT& crop);

// «Показать все окна» (App Exposé) [M] A5, A6, A8 — записи Mac пользователя 29.10.2026 (docs/architecture.md →
// «Показать все окна»). Окно на весь монитор сразу под Dock: обои рабочего стола без затемнения проявляются, и остальные
// окна со строкой меню под ними исчезают; окна программы едут со своих мест в сетку (строки одинаковой высоты, подписи
// под окнами), свёрнутые — маленькими в полосе над Dock. Наведение или стрелки — рамка цвета акцента; щелчок или Return —
// выбранное окно вперёд (только оно; свёрнутое — разворачивается); Esc или щелчок мимо — всё как было. Картинки окон —
// захваты (WindowCaptures), у свёрнутых — кадр, с которым они свернулись (у Dock для обратного «Джинна»)
class AppExpose {
public:
    struct Env {
        Device* dev = nullptr;
        Config* cfg = nullptr;
        WindowCaptures* captures = nullptr;
        std::function<void()> requestFrame;
        // Картинка свёрнутого окна: текстура и где в ней окно (false — нет)
        std::function<bool(HWND, ComPtr<ID3D11Texture2D>&, RECT&)> minimizedPicture;
        std::function<void(bool open)> onOpenChanged; // App: фон стекла без окон, захваты окон программы
        // Фон «только рабочий стол» монитора: текстура и где в ней монитор (nullptr — кадра ещё нет)
        std::function<ComPtr<ID3D11Texture2D>(const MonitorInfo&, RECT& crop)> background;
    };
    void init(Env env);
    void destroy();
    // windows — окна программы (переднее первым); minimized — свёрнутые в порядке их миниатюр в Dock; dock — плашка Dock на
    // экране (пусто — спрятан); dockVisual, dockHit — окна Dock (наше — сразу под ними)
    bool open(const std::vector<HWND>& windows, const std::vector<HWND>& minimized, const MonitorInfo& monitor, const RECT& dock,
              HWND dockVisual, HWND dockHit);
    void reset();
    void cancel(); // как Esc
    bool isOpen() const { return state_ != State::Closed; }
    HWND window() const { return hwnd_; }
    std::vector<HWND> windows() const; // чьи захваты держать, пока открыто
    void framesArrived();              // пришли кадры захватов — картинки окон свежее
    void backgroundChanged();          // пришёл кадр рабочего стола (фон ещё не взят — взять)
    bool tick(double dt);
    void render();
    bool needsRender() const { return state_ != State::Closed && dirty_; }

    // Самопроверка
    struct TestInfo {
        bool shown = false;
        int items = 0, minimized = 0, selected = -1;
        std::vector<RECT> rects; // где окна в раскладке (экран)
        std::vector<HWND> hwnds; // какие это окна
    };
    TestInfo testInfo() const;
    void testKey(UINT vk) { onKey(vk); }
    void testClick(POINT screen);
    void testFileOver(POINT screen) { fileOver(screen); } // файл из Проводника над этой точкой (без настоящей мыши)
    void testFileLeave() { fileLeave(); }

private:
    enum class State { Closed, Waiting, Opening, Open, Closing };
    struct Item {
        HWND hwnd = nullptr;
        bool minimized = false;
        std::wstring title;
        RectF from, to;            // на экране и в раскладке (координаты окна оверлея, px)
        float aspect = 1.4f, natH = 0; // пропорции и высота окна (px)
        ComPtr<ID2D1Bitmap1> bitmap;
        uint64_t frames = 0;       // какой кадр захвата уже в картинке
        ComPtr<IDWriteTextLayout> label;
        float labelW = 0;
    };
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT onMessage(UINT msg, WPARAM wp, LPARAM lp);
    bool ensureWindow();
    void layout();
    bool refreshPicture(Item& it);
    ComPtr<ID2D1Bitmap1> bitmapFrom(ID3D11Texture2D* src, const RECT& crop);
    void takeBackground();
    RectF rectOf(const Item& it, float e) const; // где окно сейчас (e — доля пути к раскладке)
    int itemAt(POINT local) const;
    void onKey(UINT vk);
    void choose(int index);
    void startClose(HWND chosen);
    void finishClose();
    void setSelected(int index);
    // Файл тащат над окнами [M]: держат над окном springLoad.delay и мигание рамки — окно выходит вперёд (как у Mac)
    class DropTarget;
    void fileOver(POINT screen);
    void fileLeave();
    bool springLit() const; // рамка выбранного окна не в «погасшей» половине мигания

    friend struct MissionTestPeer;
    bool testMode_=false;
    Env env_;
    HWND hwnd_ = nullptr;
    Surface surface_;
    State state_ = State::Closed;
    MonitorInfo monitor_;
    RECT dock_{};
    HWND dockVisual_ = nullptr, dockHit_ = nullptr;
    std::vector<Item> items_;
    ComPtr<ID2D1Bitmap1> background_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    double t_ = 0;           // 0…1 — доля входа (выход — обратно к 0)
    double waited_ = 0;
    int selected_ = -1, pressed_ = -1;
    POINT lastMouse_{LONG_MIN, LONG_MIN}; // где курсор был в прошлом WM_MOUSEMOVE (первое — только запомнить)
    HWND chosen_ = nullptr, prevForeground_ = nullptr;
    bool chosenMinimized_ = false, activateAtEnd_ = false;
    bool dirty_ = false;
    bool showPending_ = false; // первый кадр нарисован скрытым — показать окно после него
    DropTarget* dropTarget_ = nullptr;
    int springItem_ = -1;      // окно, над которым держат файл
    double springTime_ = 0;    // сколько держат, с
};

} // namespace tahoe
