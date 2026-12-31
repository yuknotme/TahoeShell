#pragma once
#include "platform/IconLoader.h"
#include "render/Device.h"

namespace tahoe {

// Окно оболочки из двух окон (ui/GlassPopup в режиме окна: «Разметка», «Свойства»): у окна ввода картинки нет, она — у
// визуального окна; свойство окна ввода с этим именем — визуальное окно, его и снимает захват
constexpr wchar_t kVisualWindowProp[] = L"TahoeShell.VisualWindow";
// …и на сколько px его картинка шире самого окна с каждой стороны (поле под тень): «Джинн» и миниатюра берут окно без поля
constexpr wchar_t kVisualMarginProp[] = L"TahoeShell.VisualMargin";
// …и форма его углов: радиус (px × 100) и показатель суперэллипса (× 100) — «Джинн» обрезает картинку по ней (иначе из-за
// угла выглядывает тень окна, она в кадре захвата есть)
constexpr wchar_t kCornerRadiusProp[] = L"TahoeShell.CornerRadius";
constexpr wchar_t kCornerExponentProp[] = L"TahoeShell.CornerExponent";
// Видимая рамка окна на экране: DWMWA_EXTENDED_FRAME_BOUNDS (без невидимых рамок Windows), у окна оболочки — без поля под тень
RECT visibleFrame(HWND hwnd, const RECT& windowRect);

// Захват одного окна (Windows.Graphics.Capture, CreateForWindow): кадры приходят только когда окно
// перерисовывается, текстура живёт на GPU. Нужен там, где стекло должно видеть окна под панелями,
// а захват всего экрана увидел бы и сами панели (они видны на скриншотах), и для миниатюры окна,
// которое сворачивается в Dock (в момент сворачивания окно с экрана уже снято).
void retireCapture(std::function<void()> job);

class WindowCapture {
public:
    explicit WindowCapture(HWND hwnd = nullptr);
    ~WindowCapture();
    // minIntervalMs > 0 — не получать кадры чаще (Windows 11 24H2+). Можно звать в любом потоке (WindowCaptures — в фоне);
    // пока не вернулся, к захвату не обращаться: итог — startResult()
    bool start(Device& dev, HWND hwnd, HWND notify, WPARAM tag, int minIntervalMs = 0) {
        return startOn(dev.dxgi.Get(),hwnd,notify,tag,minIntervalMs);
    }
    void retire() { *retired_=true; }
    int startResult() const { return startResult_.load(); } // 0 — ещё запускается, 1 — идёт, −1 — не вышло
    // Не вышло, потому что окно оболочки ещё ждёт свой первый кадр (визуальное окно скрыто, GlassPopup): это не ошибка —
    // снимать, когда окно выйдет на экран (WindowCaptures::retry)
    bool sourceHidden() const { return sourceHidden_.load(); }
    void stop();
    HWND window() const { return hwnd_; }
    // В UI-потоке: забрать свежий кадр из пула; true — текстура обновилась
    bool fetch();
    ID3D11Texture2D* texture() const; // последний кадр (nullptr — ещё нет)
    SIZE size() const;                // размер содержимого кадра
    // Где кадр на экране: левый верхний угол — у видимой части окна (DWMWA_EXTENDED_FRAME_BOUNDS) со сдвигом shift().
    // У обычного окна сдвига нет, у развёрнутого — бывает (captureOrigin в WindowCapture.cpp). Считается, когда сменился
    // размер кадра: окно развернули или вернули
    POINT shift() const { return shift_; }
    uint64_t frameCount() const { return frames_; }
    ULONGLONG lastFrameAt() const { return lastFrameAt_; } // когда забран последний кадр (GetTickCount64)
    // Что изменилось в окне с последнего clearDirty() (экранные координаты); allDirty — система не сообщает
    const std::vector<RECT>& dirty() const { return dirty_; }
    bool allDirty() const { return allDirty_; }
    void clearDirty() { dirty_.clear(); allDirty_ = false; }
    // Размер кадра сменился (окно развернули, прилепили к краю): заодно сменилось и его место на экране
    bool takeResized() {
        const bool r = resized_;
        resized_ = false;
        return r;
    }

private:
    friend class WindowCaptures;
    bool startOn(IDXGIDevice* dev, HWND hwnd, HWND notify, WPARAM tag, int minIntervalMs);
    bool begin(IDXGIDevice* dev, HWND hwnd, HWND notify, WPARAM tag, int minIntervalMs);
    std::shared_ptr<std::atomic<bool>> retired_=std::make_shared<std::atomic<bool>>(false);
    void updateShift();

    struct Impl;
    std::unique_ptr<Impl> impl_;
    HWND hwnd_ = nullptr;
    std::atomic<int> startResult_{0};
    std::atomic<bool> sourceHidden_{false};
    POINT shift_{};
    SIZE shiftFor_{}; // для кадра какого размера посчитан сдвиг
    uint64_t frames_ = 0;
    ULONGLONG lastFrameAt_ = 0;
    // A growth frame may have ContentSize larger than its old surface. If
    // Recreate doesn't repaint static content, refresh without a blank gap.
    ULONGLONG clippedAt_=0, retryAt_=0, replacementDeadline_=0;
    int interval_=0;
    std::vector<RECT> dirty_;
    bool allDirty_ = false;
    bool resized_ = false;
};

// Набор захватов окон, общий для всех мониторов: создаются по требованию, лишние закрываются.
//
// [M] Запуск и остановка захвата (CreateForWindow, StartCapture, Close) обращаются к системе, и пока поток
// ждёт ответа, COM (поток — STA) прокачивает сообщения: приходят события окон, кадры, shell hook.
// Если запускать и останавливать прямо по ходу дела, тот же код входит сам в себя: один захват
// останавливался дважды, и Close() второй раз ждал блокировку, которую держал первый, — TahoeShell
// зависал при каждом сворачивании (Zen Browser). Поэтому want()/prune() только ставят в очередь,
// а настоящая работа идёт в service() — по сообщению, по одному захвату, без повторного входа. Сами вызовы в систему —
// в фоновых потоках (WindowCapture.cpp, CaptureWorker): service() отдаёт им запуск и забирает запущенные (starting_).
class WindowCaptures {
public:
    static constexpr WPARAM kFrames = 0;  // WM_APP_WINCAPTURE: пришли кадры
    static constexpr WPARAM kService = 1; // WM_APP_WINCAPTURE: есть что запустить или остановить
    static constexpr ULONGLONG kGraceMs = 1500; // ненужный захват живёт ещё столько (кадр для сворачивания) — с того мига, как стал не нужен

    ~WindowCaptures() { stopAll(); }
    void suspend(bool on);
    void conserve(bool on) {conserve_=on;}
    uint64_t estimatedBytes() const;
    size_t queued() const {return pending_.size()+starting_.size();}
    void init(Device& dev, HWND notify, UINT_PTR pruneTimer = 0);
    // Список потребителей мог измениться. Одноразовый будильник, а не опрос окон.
    void requestPrune(UINT delayMs = 1);
    bool takePruneTimer(UINT_PTR id);
    // Захват этого окна нужен: запустится в service(), если его ещё нет
    void want(HWND hwnd, int minIntervalMs = 0);
    WindowCapture* get(HWND hwnd) const; // уже идущий захват (nullptr — ещё нет)
    void prune(const std::vector<HWND>& keep); // захваты окон не из списка — на остановку (после kGraceMs)
    void release(HWND hwnd);                   // захват этого окна больше не нужен — на остановку сразу
    // Окно оболочки вышло на экран со своим первым кадром (GlassPopup::onPictureShown): если его захват был нужен и не
    // запустился, пока окно ждало кадр, — запустить сейчас, без паузы после неудачи. [M] Иначе «Разметка», свёрнутая в первые
    // секунды после открытия, уходила в Dock без «Джинна»: «no captured frame yet» (повтор ждал следующего события окон)
    void retry(HWND hwnd);
    void service();                            // по WM_APP_WINCAPTURE(kService)
    bool fetchAll();                           // по WM_APP_WINCAPTURE(kFrames); true — есть новые кадры
    void clearDirty();                         // после того как все потребители учли свежие кадры
    bool takeResized();                        // какое-то окно сменило размер с прошлого вызова
    void stopAll();
    size_t count() const { return captures_.size(); }
    std::function<void()> onStarted;           // запустился новый захват — фон стоит пересобрать
    // Последний кадр окна в память, уменьшенный до maxSide px по большей стороне (миниатюра для Dock).
    // visible — видимая часть окна на экране (без невидимых рамок), windowRect — его полный прямоугольник, part — какую
    // часть окна взять (экранные координаты, внутри visible)
    bool readback(HWND hwnd, const RECT& windowRect, const RECT& visible, const RECT& part, int maxSide, IconImage& out);
    // Копия последнего кадра окна (текстура на GPU) и где в её пикселях часть окна part
    ComPtr<ID3D11Texture2D> stillFrame(HWND hwnd,const RECT& window,const RECT& visible) const;
    // Pass an empty out for a snapshot. A non-empty out explicitly offers a private, writable
    // standby texture. A changed size, mip chain or device always gets a fresh texture.
    bool copyFrame(HWND hwnd, const RECT& windowRect, const RECT& visible, const RECT& part, ComPtr<ID3D11Texture2D>& out, RECT& crop);
    // Последний кадр окна — один сплошной цвет (сетка 10×8 точек): окно только что развернули, а программа ещё рисует
    // пустой фон (Steam — чёрный ~70 мс)
    bool frameLooksBlank(HWND hwnd);
    // Сетка cols×rows средних цветов части part окна (экранные координаты) в его последнем кадре — textureGrid
    bool frameGrid(HWND hwnd, const RECT& windowRect, const RECT& visible, const RECT& part, int cols, int rows, std::vector<uint8_t>& out);

private:
    void postService();
    bool pendingFor(HWND hwnd) const;

    struct Pending {
        HWND hwnd = nullptr;
        int minIntervalMs = 0;
    };
    Device* dev_ = nullptr;
    HWND notify_ = nullptr;
    std::vector<std::shared_ptr<WindowCapture>> captures_;  // идущие захваты
    std::vector<std::shared_ptr<WindowCapture>> starting_;  // запускаются в фоне (до startResult() ≠ 0 их не трогать)
    std::vector<std::shared_ptr<WindowCapture>> graveyard_; // ждут остановки в service()
    std::vector<Pending> pending_;                          // ждут запуска в service()
    std::unordered_map<HWND, ULONGLONG> lastWanted_;        // когда захват был нужен в последний раз
    std::vector<HWND> kept_;                                // список нужных окон прошлого prune()
    std::unordered_map<HWND, ULONGLONG> failedAt_; // окна, захват которых не удался: не пробовать чаще раза в секунду
    bool servicing_ = false, servicePosted_ = false, suspended_ = false;
    bool conserve_=false;
    friend struct CaptureTestPeer;
    UINT_PTR pruneTimer_ = 0;
    ULONGLONG pruneDue_ = 0;
};

// Сетка cols×rows средних цветов (B, G, R по клетке) части crop текстуры с уменьшенными копиями (mip — как у
// WindowCaptures::copyFrame): нарисовало ли развёрнутое окно то же, что на картинке «Джинна» (Dock::checkReveal)
bool textureGrid(Device& dev, ID3D11Texture2D* tex, const RECT& crop, int cols, int rows, std::vector<uint8_t>& out);

// BGRA-картинка из памяти → IconImage, уменьшенная усреднением по квадратам до maxSide по большей стороне
void downscaleBGRA(const uint8_t* src, size_t pitch, int w, int h, int maxSide, IconImage& out, bool opaque);

} // namespace tahoe
