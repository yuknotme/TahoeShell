#pragma once
#include "platform/DesktopShell.h"
#include "platform/IconLoader.h"
#include "platform/SerialJobs.h"
#include "core/Spring.h"
#include "ui/MenuModel.h"
#include "ui/Slider.h"
#include "ui/TahoeWindow.h"

namespace tahoe {

// «Параметры вида» рабочего стола [M] rec17: панель «Рабочий стол» (только «закрыть», мелкий заголовок).
// Работает то, что у рабочего стола Windows есть: «Сортировать» (кнопка выбора), «Размер значка» (ползунок 16–256,
// подпись «48 × 48»), «Привязывать к сетке», «Показывать значки рабочего стола». Меняется сразу, как в Finder
class ViewOptionsWindow : public TahoeWindow {
public:
    ViewOptionsWindow() {
        panel_ = true;
        title_ = L"Рабочий стол";
        windowTitle = L"Параметры вида";
    }
    // Изменения — в поток рабочего стола (ui/DesktopMenu)
    std::function<void(desk::SortKey)> onSort;
    std::function<void(int px)> onIconSize;
    std::function<void(bool)> onSnap;
    std::function<void(bool hidden)> onIconsHidden;
    // Меню кнопки выбора: пункты и левый верхний угол (экран)
    std::function<void(std::vector<MenuItem> items, POINT anchor)> onPopupMenu;

    void openNear(const MonitorInfo& monitor, POINT at);
    void setInfo(const desk::ViewInfo& vi); // текущие настройки рабочего стола
    // Самопроверка ползунка «Размер значка»: полоса (pt содержимого), размер значка и стекло ручки
    RectF testSlider() const { return RectF{slider_.x / scale(), slider_.y / scale(), slider_.w / scale(), slider_.h / scale()}; }
    int testIconSize() const { return iconSize_; }
    float testKnobGlass() const { return (float)knobGlass_.value(); }

protected:
    void drawBody(ID2D1DeviceContext* d2d, float a) override;
    bool bodyMouse(UINT msg, POINT p) override;
    bool bodyTick(double dt) override;
    void onCaptureLost() override;

private:
    void layout();
    SliderTrack knobTrack() const; // центр ручки ходит по всей полосе (деления — под ним)
    void dragSlider(float x, bool press);
    desk::ViewInfo info_;
    int iconSize_ = 48;
    RectF sortBox_, slider_, snapBox_, iconsBox_;
    SliderDrag drag_;           // общая логика ползунков (ui/Slider.h): за ручку — без прыжка, пока держат — под курсором
    Spring knobGlass_{0};       // зажатая ручка — стекло (motion.slider.knobGlass)
    int pressed_ = -1;          // 0 — «Сортировать», 2 — «сетка», 3 — «значки»
    double sendWait_ = 0;       // ползунок: размер уходит рабочему столу не чаще 10 раз в секунду
    bool sendPending_ = false;
    ComPtr<ID2D1Bitmap> docSmall_, docBig_;
};

// «Быстрый просмотр» (Quick Look): окно с превью Windows (картинка, видео, PDF, документ — что умеют её обработчики
// эскизов), иначе — крупный значок; под ним тип и размер. Esc, пробел, Ctrl+W — закрыть; «Открыть» — программой
class QuickLookWindow : public TahoeWindow {
public:
    QuickLookWindow() {
        windowTitle = L"Быстрый просмотр";
        titleRaw_ = true; // заголовок — имя файла
    }
    void setAppWindow(HWND app) { std::lock_guard lock(requests_->mutex); requests_->notify=app; }
    void openFor(std::vector<std::wstring> parsing, const MonitorInfo& monitor, IconLoader* photos = nullptr, std::wstring photoName = {}, std::wstring note = {});
    void deliver();
    void stopJobs();
    ~QuickLookWindow() { stopJobs(); }
    void releaseIfClosed();
    bool testImage() const { return image_.Get() != nullptr; }

protected:
    void drawBody(ID2D1DeviceContext* d2d, float a) override;
    bool bodyMouse(UINT msg, POINT p) override;
    bool bodyKey(UINT msg, WPARAM wp) override;

private:
    friend struct QuickLookTestPeer;
    void load();
    void newRequest();
    struct Result {
        uint64_t gen=0;
        int px=0;
        ULONGLONG bytes=0;
        IconImage image;
        std::wstring name,type;
    };
    struct Requests {
        std::mutex mutex;
        std::atomic<uint64_t> generation=0;
        HWND notify=nullptr;
        std::optional<Result> ready;
        bool posted=false;
    };
    struct Cached {
        size_t index,bytes;
        int px;
        std::wstring title,info;
        ComPtr<ID2D1Bitmap> image;
    };
    std::shared_ptr<Requests> requests_=std::make_shared<Requests>();
    SerialJobs work_,openJobs_;
    std::deque<Cached> cache_;
    size_t retained_=0;
    std::vector<std::wstring> items_;
    size_t index_ = 0;
    bool shelfPhoto_=false;
    std::wstring photoName_,note_;
    ComPtr<IDWriteTextLayout> noteLayout_;
    float noteScroll_=0,noteMax_=0,noteWidth_=0;
    std::wstring info_;
    ComPtr<ID2D1Bitmap> image_;
    RectF openBox_, prevBox_, nextBox_;
    int pressed_ = -1;
};

} // namespace tahoe
