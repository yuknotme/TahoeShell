#pragma once
#include "platform/AudioSpectrum.h"
#include "platform/IconLoader.h"
#include "platform/IslandSources.h"
#include "core/IslandEvents.h"
#include "platform/MediaService.h"
#include "platform/NotificationService.h"
#include "platform/ShelfImage.h"
#include "platform/ShelfExport.h"
#include "platform/ResultJobs.h"
#include "design/Design.h"
#include "render/IslandShape.h"
#include "render/LiquidMorph.h"
#include "ui/MarkupDoc.h"
#include "ui/GlassPopup.h"
#include "ui/ShelfPad.h"
#include "ui/IslandIcons.h"
#include "ui/MenuModel.h"
#include "ui/TextEdit.h"

#include <array>
#include <chrono>
#include <unordered_map>
#include <deque>

namespace tahoe {

// «Остров»: чёрный вырез у верхнего края экрана, как у MacBook, с тем, что сейчас происходит (Live Activities Apple).
// Виды: простой (пустой вырез — «всегда», «при наведении» или нет совсем), компактный (событие: слева значок, справа
// время или волна; второе событие — отдельной «каплей»), подсказка (громкость, раскладка, Caps Lock), баннер (уведомление,
// новая песня, загрузка, снимок экрана, зарядка — сам сворачивается), раскрытый (вкладки: музыка, полка, уведомления,
// таймер) и приём файлов. Форма — шейдер (render/IslandShape), содержимое — D2D поверх, кнопки — стекло (glass.island).
// Окно постоянного размера; меняется нарисованная форма и окно ввода по ней. Подробности — docs/architecture.md → «Остров»
class Island : public GlassPopup {
public:
    enum class View { None, Idle, Compact, Hud, Banner, Expanded, Drop, Capture };
    enum class Page { Media, Shelf, Notices, Timer, Downloads, Stopwatch };
    enum class Hud { Volume, Brightness, Layout, CapsLock, Info }; // Info — значок и подпись («Текст скопирован», «Скопировано»)
    enum class BannerKind { Notice, Track, Download, Screenshot, Charging, LowBattery, TimerDone, Shelf, Device };
    enum class Act { None, Media, Timer, Stopwatch, Download, Privacy };

    struct Services {
        MediaService* media = nullptr;
        AudioSpectrum* spectrum = nullptr;
        IconLoader* icons = nullptr;
        NotificationService* notices = nullptr;
        DownloadWatcher* downloads = nullptr;
        PrivacyWatcher* privacy = nullptr;
    };

    Island();
    ~Island() override;
    void setServices(const Services& s) { svc_ = s; }
    void initShape(const std::wstring& shaderDir, const std::wstring& shelfRoot);
    void shutdown();                               // до destroy(): приём файлов, буфер обмена, окно-полоса
    HMONITOR monitorHandle() const { return haveMonitor_ ? monitor_.handle : nullptr; }
    void reloadShader() { shape_.reloadShader(); }
    void setMonitor(const MonitorInfo& monitor);   // основной монитор (или монитор курсора — App)
    void setSuppressed(bool on);                   // строка меню уехала (полноэкранная программа)
    void configChanged();
    void settingsChanged() { reducedCache_ = -1; } // WM_SETTINGCHANGE: настройки Windows (анимация) перечитать

    // События
    void mediaChanged(bool timelineOnly);
    void spectrumChanged();
    bool iconReady(uint64_t id, const IconImage& img);
    void noticesChanged();
    void clearNotifications(bool preserveDraft=false);
    void openShelfPad(POINT p,const MonitorInfo& monitor);
    void shelfLocked();
    bool shelfPadTick(double dt) {return shelfPad_.tick(dt);}
    void renderShelfPad() {shelfPad_.render();}
    void downloadsChanged();
    void transferBatch(std::vector<DownloadItem> batch);
    void downloadProgress(const DownloadItem& item);
    void resetDownloads(bool all=true);
    void privacyChanged();
    void powerChanged(bool baseline=false);
    void systemEvent(const IslandEvent& event);
    void clearSystemEvents(unsigned keepMask=0);
    // icon — значок сообщения (Hud::Info): «Скопировано» — копия, «Сохранено» — папка
    void showHud(Hud kind, float level, bool muted, const std::wstring& text, IslandIcon icon = IslandIcon::TextScan);
    // ours — свой снимок (ui/CaptureOverlay): путь как есть, подпись — куда сохранён; иначе — снимок «Ножниц»
    void screenshotSaved(const std::wstring& path, bool ours = false, const std::wstring& where = {});
    // Плашка снимка «вживую» [≈ Kadr; дизайн пользователя 04.11] (ui/IslandLive.cpp): все инструменты и действия сразу, окошки
    // (цвет и толщина, фигуры, размытие, «⋯», цензура, запись, недавние) выплёскиваются из своих кнопок (render/LiquidMorph.h).
    // Состояние разметки — от App (LiveState), нажатия — onLiveAction
    enum class LiveAction {
        Tool, Color, Width, TextStyle, BlurStrength, Censor, Undo, Redo, Close, Recent, Record, RecordAudio, RecordMic, Pin, Ocr, Translate,
        Save, SaveAs, Copy, SaveTo, Loupe
    };
    struct LiveThumb {
        std::vector<uint8_t> pbgra; // премультиплицированная альфа
        UINT w = 0, h = 0;
        std::wstring caption;       // «14:05»
    };
    struct LiveState {
        int tool = 0;               // MarkupDoc::Tool
        int blurKind = 0;           // MarkupDoc::BlurKind
        int color = 0;              // номер в палитре плашки (−1 — не из неё)
        Color colorValue{1, 0.271f, 0.227f, 1};
        int width = 1;              // 0…2
        int textStyle = 0;          // 0…3 — без фона, фон, обводка, выноска
        int blurStrength = 1;       // 0…2
        int censor = 0;             // 0…3 — без цензуры, лёгкая, жёсткая, полная
        bool canUndo = false, canRedo = false;
        bool translated = false;    // перевод показан
        bool busy = false;          // распознаёт или переводит
        bool recordAudio = true, recordMic = false;
        int saveTo = 0;             // 0 — «Снимки экрана», 1 — рабочий стол, 2 — документы
        bool loupe = false;         // лупа у курсора
        bool operator==(const LiveState& o) const {
            return tool == o.tool && blurKind == o.blurKind && color == o.color && colorValue.r == o.colorValue.r && colorValue.g == o.colorValue.g &&
                   colorValue.b == o.colorValue.b && width == o.width && textStyle == o.textStyle && blurStrength == o.blurStrength && censor == o.censor &&
                   canUndo == o.canUndo && canRedo == o.canRedo && translated == o.translated && busy == o.busy && recordAudio == o.recordAudio &&
                   recordMic == o.recordMic && saveTo == o.saveTo && loupe == o.loupe;
        }
    };
    static const Color kLivePalette[6]; // красный, оранжевый, жёлтый, зелёный, синий, белый
    void captureLive(const LiveState& s);       // показать плашку
    void captureLiveState(const LiveState& s);  // обновить (разметка поменялась)
    void captureLiveRecents(const std::vector<LiveThumb>& thumbs); // «Недавние»: миниатюры, новые первыми
    // Под островом — замёрзший экран (монитор острова, BGRA): стекло окошек плашки и подсказки видит его, а не обои за
    // окнами [своя запись 05.11: над окном Claude выбранная строка меню была оранжевой — от обоев]; captureEnd — забыть
    void captureBackdrop(const uint8_t* bgra, UINT w, UINT h, const RECT& monitor);
    bool livePopoverOpen() const;
    bool closeLivePopover();                    // Esc и нажатие по замёрзшему экрану: окошко открыто — закрыть (true)
    void toggleLivePopover(int kind);           // клавиши: Ctrl+H — недавние (kind — как у testLiveOpen)
    void liveToast(const std::wstring& text);   // сообщение под плашкой («Распознаю текст…», «Скрыто: 3») — пока идёт снимок
    std::function<void(LiveAction, int value)> onLiveAction;
    void testLivePop(int kind, bool opening, float t); // снимки по кадрам: окошко kind (как у testLiveOpen) через t с после нажатия
    void testLiveOpen(int kind);                // снимок макета: окошко kind (1 — цвет, 2 — фигуры … 7 — недавние) открыто
    // Кнопки плашки «вживую» — номера Hit::Button; пункты открытого окошка — kLivePopBase + номер
    enum LiveId : int {
        kLiveSelect = 1, kLiveArrow, kLiveShapes, kLivePen, kLiveText, kLiveStep, kLiveBlur, kLiveMore, kLiveWell, kLiveCensor, kLiveUndo, kLiveRedo,
        kLiveClose, kLiveRecents, kLiveRecord, kLivePin, kLiveOcr, kLiveTranslate, kLiveSave, kLiveSaveAs, kLiveCopy, kLiveIds, kLivePopBase = 100
    };
    void testLiveClick(int id) { liveClick(id); } // самопроверка: нажатие кнопки плашки (те же пути, что у мыши)
    bool testLivePopover() const { return livePopoverOpen(); }
    const LiveState& testLiveState() const { return live_; }
    // Идёт запись экрана: остров — красная точка, время и «стоп» (пока не recordEnded); нажатие на «стоп» — onRecordStop
    void recordStarted();
    void recordEnded();
    bool recording() const { return capture_.recording; }
    void captureEnd(); // плашки снимка больше нет (запись, если идёт, — остаётся)
    // Окна острова — не на снимке экрана (WDA_EXCLUDEFROMCAPTURE), пока снимают; потом — как велит screenCapture
    void setCaptureExcluded(bool on);
    std::function<void()> onRecordStop;   // «Стоп» записи экрана
    // Баннер снимка [≈ миниатюра снимка у Mac]: нажатие — открыть, кнопки — «Скопировать текст» и «⋯» (закрепить, в
    // Проводнике, на полку, удалить); у записи экрана — открыть, в Проводнике, на полку
    std::function<void(const std::wstring& path)> onShotText, onShotPin;
    void openPage(Page page, bool focus = false);
    void openStopwatch();          // Пункт управления → «Секундомер»: открывает свой счётчик, не сбрасывая предыдущий
    void toggleFromKeyboard();
    bool acceptSearchFile(const std::wstring& path);
    bool startSearchTimer(int seconds);
    bool hasTimer() const {return timerTotal_>0;}
    size_t removableItems() const;
    std::wstring shelfTitle() const;
    uint64_t shelfToken() const;
    bool clearCurrentShelf(uint64_t token);
    bool clipboardChanged();                       // WM_CLIPBOARDUPDATE окна полосы: снимок экрана?

    // Мышь и z-порядок. Строку меню и другие окна «поверх всех» поднимают заново (настройки, мониторы, тема) — тогда они
    // ложатся над островом, и курсор до него не доходит. Строка меню пропускает мышь в точках острова, а остров
    // сам поднимается обратно
    bool ownsScreenPoint(POINT screen);            // точка — в форме острова или в его полосе у края
    void keepOnTop(const char* why);               // окна острова — снова над всеми «поверх всех»

    std::function<void(HMONITOR, float px)> onGapChanged;            // место посередине строки меню (0 — не нужно)
    std::function<Backdrop*(HMONITOR)> backdropFor;                  // рабочий стол под окном: стекло окошка цвета плашки снимка
    std::function<void(const std::wstring& appId)> onOpenApp;        // программа музыки или уведомления — вперёд
    std::function<void(const std::wstring& aumid)> onNoticeApp;      // программа впервые прислала уведомление (не в самопроверке)
    std::function<void(const Notice&)> onOpenNotice;                 // нажали на уведомление — открыть то, на что оно ведёт
    std::function<bool(const Notice&, const std::wstring&, uint32_t)> onReplyNotice; // ответ из поля под уведомлением — программе
    void replyResult(uint32_t request, bool ok);                                        // ответ ушёл или нет (NotificationService::reply)
    bool busyForUpdate() const {
        return replying() || replyPending_ || draggingOut_ || dropping_ || padOver_ || imageImporter_.busy() || exports_.busy() || snipJobs_.busy();
    }
    bool replying() const { return noticeStage_ == 2; }               // под уведомлением открыто поле ответа
    void replyKey(UINT vk);                                           // --live-key: клавиша полю ответа
    void replyChar(wchar_t c);                                        // --live-type
    std::function<void(std::vector<MenuItem>, POINT)> onMenu;        // контекстное меню (MenuController)
    std::function<void(const std::wstring&,const std::wstring&,std::wstring)> onShelfPreview;
    std::function<void()> onOpenSettings;                            // «Системные настройки» → «Остров»
    std::function<void(POINT)> onAudioOutput;                        // плеер: вывод звука — меню «Звук» под кнопкой
    std::function<HMONITOR()> cursorMonitor;                         // монитор под курсором (настройка «монитор с курсором»)
    // Кадр, если пора: главный цикл стоит, пока Windows ведёт перетаскивание файла с полки (SHDoDragDrop — свой цикл
    // сообщений), а остров в это время сворачивается
    std::function<void()> pumpFrame;
    std::function<MonitorInfo(HMONITOR)> monitorInfo;

    // Самопроверка и снимки
    View view() const { return view_; }
    double testPick() const { return pick_.target(); } // минуты на линейке таймера
    double testTimerTotal() const { return timerTotal_; }
    Page page() const { return page_; }
    float testWidth() const { return (float)w_.value() / scale(); }
    float testHeight() const { return (float)h_.value() / scale(); }
    bool testResting() const;
    float testGap() const { return gap_; }
    POINT testPoint(const char* what) const;       // где элемент (pt от содержимого): "center", "play", "prev", "next", "seek", "tab0".."tab3", "tile0"
    const std::string& testLog() const { return testActions_; }
    void testSetMedia(MediaState media);
    bool testFlipping() const { return flipping_; }
    void testSetDemo(bool on) { testDemo_ = on; } // --island-demo: «назад/вперёд» меняют пример песни (с другой обложкой)
    void testSetArtFile(const std::wstring& path, MediaState& media) const;
    void testSetWave(float level);
    void testOpen(View view, Page page = Page::Media);
    void testNotice(const Notice& n);
    void testShelfAdd(const std::vector<std::wstring>& paths);
    void testShelfClear();
    IDropTarget* testPadTarget() const;
    bool testShelfDrop(IDataObject* data, const std::wstring& testDir, DWORD offered = DROPEFFECT_COPY);
    std::wstring testShelfLast() const { return shelf_.empty() ? L"" : shelf_.back().path; }
    void testReloadShelf();
    bool testShelfThumbnail() const { return !shelf_.empty() && shelf_.back().icon.Get(); }
    void testTimer(double seconds);
    void testCharging(float level);                // баннер «Зарядка» (как при подключении питания)
    int testShownDownloads() const { return shownDownloads(); }
    void enableSelfTest() { testMode_ = true; }     // даже если раздел не посылает событий мыши
    void testReset();                              // баннеры, подсказка, таймер, полка, история — пусто
    int testShelfCount() const { return (int)shelf_.size(); }
    int testShelfMissing() const { return (int)std::count_if(shelf_.begin(), shelf_.end(), [](const ShelfItem& it) { return it.missing; }); }
    int testFrontBannerCount() const { return banners_.empty() ? 0 : banners_.front().count; }
    bool testOnTop() const;                        // окно ввода острова — над строкой меню (z-порядок)
    int testBannerCount() const { return (int)banners_.size(); }
    int testNoticeStage() const { return noticeStage_; }             // 0 баннер, 1 раскрыт наведением, 2 с полем ответа
    const std::wstring& testReplyText() const { return reply_.text(); }
    // Полноэкранная игра без игры: строка меню «уехала» (окно без рамки) и монопольный режим D3D (exclusive)
    void testSetFullscreen(bool fullscreen, bool exclusive);
    int testMissed() const { return (int)missed_.size(); }
    void testRemoveNotice(uint32_t id);            // как будто уведомление прочитали в программе (ушло из Центра уведомлений)
    int testPhotos() const { return (int)photoCache_.size(); } // фото отправителей, что уже рисовались
    int testPictures() const { return (int)pictureCache_.size(); } // картинки сообщений, что уже рисовались
    bool testBubble() const { return bubbleR_.target() > 0.5; }
    float testBubbleGoo() const;                   // как далеко «капля» от выреза (0 — слита)
    // Хореография: сколько кадров содержимое двух видов было видно одновременно (должно быть 0) и самое большое наложение
    int testOverlapFrames() const { return overlapFrames_; }
    float testOverlapMax() const { return overlapMax_; }
    void testResetOverlap() { overlapFrames_ = 0; overlapMax_ = 0; }
    int testPageCount() const { return (int)pages().size(); }
    bool testUnseen(Page p) const { return (unseen_ & (1 << (int)p)) != 0; } // синяя точка «новое» у значка страницы
    int testVisibleLayers() const;                 // слоёв содержимого с заметной прозрачностью сейчас
    void testStep(double dt) { tickContent(dt); }  // шаг анимации без кадра (стресс-проверка хореографии)

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    LPCWSTR cursorAt(POINT) override { return nullptr; }
    bool onKeyMsg(UINT msg, WPARAM wp) override;
    bool tickContent(double dt) override;
    void onTimer(UINT_PTR id) override;
    void onHide() override;
    void onCaptureLost() override; // захват мыши ушёл посреди перетаскивания (Win, Alt+Tab) — отпускания не будет
    void onActivated(bool active) override;
    float shadowExtentPt() const override;

private:
    friend class IslandDropTarget;
    friend struct IslandTestPeer;
    friend struct IslandActivityPeer;
    friend struct ShelfTestPeer;
    void batteryChanged(bool ac,int level,bool baseline);
    float privacySpace() const;
    void drawPrivacy(ID2D1DeviceContext* d2d, float right, float cy, float alpha);
    // ── геометрия и виды ──
    struct Shape {
        float w = 0, h = 0, radius = 0;
    };
    struct Layer {                 // содержимое одного вида: появляется и уходит своей пружиной
        View view = View::None;
        int sub = 0;               // страница, номер баннера, вид подсказки
        Spring presence{0};
        double delay = 0;          // через сколько начать появляться, с
        bool leaving = false;
        float w = 0, h = 0;        // размер вида (px)
        // Вид на экране сменил размер сам (на полке прибавилась плитка, у уведомлений — строка): раскладка — по нынешней
        // форме, едет вместе с ней (а не прыгает)
        bool fluid = false;
    };
    struct Banner {
        BannerKind kind = BannerKind::Notice;
        EventSource source=EventSource::Power;
        bool connected=true;
        ULONGLONG received=0;
        int id = 0;
        Notice notice;             // уведомление
        int count = 1;             // сколько уведомлений программы сгруппировано
        std::wstring title, text, path;
        uint64_t bytes = 0;
        float level = 0;
        bool shown = false;
        double hold = 0;           // сколько ещё держаться на экране, с (время идёт, только пока баннер виден)
        ULONGLONG visibleSince = 0; // когда стал виден (0 — сейчас не виден: его заслонила подсказка или раскрытый остров)
    };
    struct ShelfItem {
        std::wstring path, name;
        std::wstring imageId; // идентификатор только у собственной копии с полки
        int64_t created=0;
        uint64_t id=0;
        bool pinned=false,note=false,link=false;
        bool dir = false, missing = false;
        uint64_t iconRequest = 0;
        ComPtr<ID2D1Bitmap1> icon;
        Spring appear{1};
        Spring slot{0};            // место в ряду (номер плитки): убрали соседнюю — съезжает, а не прыгает
        Spring hover{0};           // под курсором (подложка и «×» проявляются, а не включаются в кадр)
        bool selected = false;
    };
    struct NoticeRow {
        Notice n;
        ComPtr<ID2D1Bitmap1> icon;
        uint64_t iconRequest = 0;
        // Место в списке — пружиной (убрали строку выше — съезжает на её место, пришла новая — сдвигается вниз), новая на
        // открытой странице — проявляется [M живая запись 03.11: строки прыгали на место убранной в одном кадре]
        Spring slot{0}, appear{1};
        Spring hover{0}; // под курсором: подложка и «×» вместо времени — проявляются
        bool placed = false;
    };
    struct Hit {                   // что под курсором
        enum Kind { None, Body, Tab, Clear, Button, Seek, Tile, TileClose, ShelfArrow, Row, RowClose, Banner, Bubble, Preset, Ruler, Thumb, Art, Field, Transfer, SaveTransfer, Board, ShelfMore } kind = None;
        int index = 0;
        bool operator==(const Hit& o) const { return kind == o.kind && index == o.index; }
    };
    struct GlassItem {             // стеклянная кнопка / вкладка / плитка: рисуется в drawGlass, подписи — в drawContent
        RectF r;
        float radius = 0, alpha = 1, glow = 0;
        Color tint{0, 0, 0, 0};
    };

    float px(float pt) const { return pt * scale() * env_.cfg->theme().island.sizeScale(); }
    float contentW() const;
    float contentH() const;
    Shape shapeFor(View v, int sub) const;
    Shape targetShape() const;
    float placedWidth() const {
        const auto r=contentRect();
        return isOpen() && r.right>r.left?float(r.right-r.left):contentW();
    }
    float centerX() const { return placedWidth() * 0.5f + (float)magnet_.value(); }
    RectF shapeRect() const;       // нынешняя форма (с наведением и нажатием), px содержимого
    // «Остров 2.0»: зазор от верха экрана до формы, px (0 — прежний вырез у края). Раскладка видов — по-прежнему от y = 0;
    // рисование, кнопки стекла, окно ввода, мышь и точки для меню сдвигаются на него одним переносом (drawContent,
    // drawGlass, hitRects, onMouse, toScreen)
    float topGap() const;
    // Верх формы высоты h от верха экрана, px: ниже капсулы (появление, уход) форма растёт от середины полосы капсулы
    float shapeTop(float h) const;
    float activeH() const;  // высота капсулы с делом (activeHeight), px
    POINT toScreen(float x, float y) const; // точка раскладки (px содержимого) → экран, с зазором
    RectF designRect(const Layer& l) const; // вид слоя своего размера, сверху посередине нынешней формы
    void place();
    float layoutScale_=0;
    void apply(bool animate = true); // пересчитать вид и форму по состоянию
    View wantedView(int& sub) const;
    void setView(View v, int sub);
    void retarget();
    void updateHit();
    void updateGap();
    void syncSpectrum();
    void syncTimers();
    bool hiddenIdle() const;       // в простое острова нет (настройка «при наведении» / «только события»)
    bool reducedMotion() const;
    bool moveNotices() const {return env_.cfg->motion().effects.notices && !reducedMotion();}
    mutable int reducedCache_ = -1; // «Показывать анимацию» Windows выключено: 1, включено: 0, не читали: −1
    const SpringParams& spring(const SpringParams& normal) const;

    // ── активности и страницы ──
    struct Activities {
        std::array<Act,4> values{};
        unsigned count=0;
        void push_back(Act v) { if(count<values.size()) values[count++]=v; }
        unsigned size() const { return count; }
        bool empty() const { return !count; }
        Act front() const { return values.front(); }
        Act operator[](size_t i) const { return i<count?values[i]:Act::None; }
    };
    Activities activities() const;
    RectF satellite(unsigned side) const; // 0 справа, 1 слева, 2 за правой кнопкой
    void selectClock(Page page);
    bool watchAnimating() const;
    Act primary() const;
    bool mediaActive() const;
    double timerRemaining() const;
    double stopwatchElapsed() const;
    Page pageFor(Act a) const;
    // Страницы раскрытого острова — только те, которым есть что показать; пусто — раскрывать нечего
    std::vector<Page> pages() const;
    bool hasPage(Page p) const;
    void openExpanded(Page preferred);   // раскрыть на странице (или первой, что есть); страниц нет — только «толчок»
    void flipPage(int delta);            // соседняя страница (переключатель в шапке, колесо, ← →)
    void showPage(Page p);               // открыть страницу (переключатель, колесо, клавиши)
    // Шапка раскрытого (03.11, вместо точек): страниц несколько — переключатель значками слева; у полки и уведомлений — ещё
    // «Очистить» справа (и тогда, если страница одна — её название слева). Содержимое страницы — ниже шапки (pageTop)
    bool headerFor(Page p) const;
    float headerExtra() const;           // на сколько шапка опускает содержимое, px
    float pageTop() const;               // верх содержимого страницы (с шапкой — ниже неё; едет вместе с формой), px
    Shape pageShape(Page p) const;       // размер страницы по содержимому, без шапки
    RectF tabTrack(const RectF& s, float n) const;  // дорожка переключателя на n сегментов (s — нынешняя форма), px
    RectF tabRect(const RectF& s, int i) const;      // сегмент i
    // Кружок «×» (убрать плитку, уведомление) или «‹ ›» (листать полку)
    void closeBadge(ID2D1DeviceContext* d2d, const RectF& r, bool hot, float alpha, IslandIcon glyph = IslandIcon::Close);
    void markSeen();                     // открытая страница просмотрена — синяя точка на её значке гаснет
    int unseen_ = 0;                     // страницы с новым (бит на страницу): файл лёг на полку, пока смотрели другое
    float shapeProgress() const;         // путь формы к цели: 0 — только начала, 1 — на месте

    // ── содержимое ──
    void drawLayer(ID2D1DeviceContext* d2d, Layer& l);
    void drawLayerContent(ID2D1DeviceContext* d2d, const Layer& l, const RectF& r, float q);
    void drawCompact(ID2D1DeviceContext* d2d, const RectF& s, float q, Act activity);
    void drawBubble(ID2D1DeviceContext* d2d, unsigned side);
    void drawHudView(ID2D1DeviceContext* d2d, const RectF& s, float q, int kind);
    void drawBanner(ID2D1DeviceContext* d2d, const RectF& r, float q, int id);
    void drawExpanded(ID2D1DeviceContext* d2d, const RectF& r, float q, Page page);
    void drawHeader(ID2D1DeviceContext* d2d, float alpha);  // переключатель страниц (или название страницы) — поверх слоёв
    void drawClear(ID2D1DeviceContext* d2d, const RectF& r, float q, Page page); // «Очистить» справа в шапке
    void drawMediaPage(ID2D1DeviceContext* d2d, const RectF& r, float q, bool peek);
    void drawShelfPage(ID2D1DeviceContext* d2d, const RectF& r, float q);
    void drawNoticesPage(ID2D1DeviceContext* d2d, const RectF& r, float q);
    void drawTimerPage(ID2D1DeviceContext* d2d, const RectF& r, float q, bool watch);
    void drawWatch(ID2D1DeviceContext* d2d, double elapsed, float left, float right, float base, float size, D2D1_COLOR_F color, bool animate);
    void drawDrop(ID2D1DeviceContext* d2d, const RectF& r, float q);
    void drawCapture(ID2D1DeviceContext* d2d, const RectF& r, float q, int sub);
    RectF recordStopButton(const RectF& r) const; // запись экрана: «стоп» у правого торца
    void collectGlass(std::vector<GlassItem>& out);
    void glassForLayer(const Layer& l, const RectF& r, float q, std::vector<GlassItem>& out);
    std::vector<RectF> buttonRects(const RectF& r, Page page) const; // кнопки страницы (px содержимого)
    std::array<RectF, 2> runButtons(const RectF& r) const;            // пауза и отмена идущего таймера (и уходящего отменённого)
    std::vector<RectF> bannerButtons(const RectF& r, const Banner& b) const;
    float chargeFit(const Banner& b) const;  // ширина капсулы «Зарядка» по содержимому (как её рисует drawBanner), px
    std::wstring dropCount() const;          // подпись «Положить на полку»: сколько файлов (или что с ними будет)
    float dropFit() const;                   // ширина «Положить на полку» по подписям, px
    float trayFit(const std::wstring& title, const std::wstring& sub, bool rawSub) const; // значок полки на стекле и две строки
    RectF bannerLead(const RectF& r) const;  // ведущий элемент баннера (значок, обложка, стекло полки) — iconBanner на поле margin
    std::vector<RectF> tileRects(const RectF& r) const;
    RectF tileAt(const RectF& r, float slot) const;     // плитка на месте slot (у уходящей — её последнее место)
    float shelfStart(const RectF& r) const; // где начинается ряд плиток полки (посередине, если не заполняют)
    std::vector<RectF> presetRects(const RectF& r) const; // таймер не идёт: «Запустить таймер» (одна кнопка)
    RectF rulerRect(const RectF& r) const;                // линейка выбора времени (подписи, деления, указатель)
    float pageY0() const;                                 // верх страницы под шапкой (0 — шапки нет)
    void drawRuler(ID2D1DeviceContext* d2d, const RectF& r, float a);
    struct MediaGeom {                                    // раскладка раскрытого плеера (как у iOS 27, × 0.8)
        RectF art;
        float textX = 0, textW = 0, titleBase = 0, artistBase = 0, waveRight = 0, waveCy = 0;
        float progressY = 0, trackX0 = 0, trackX1 = 0, timeLeftX = 0, timeRightX = 0, controlsY = 0;
    };
    MediaGeom mediaGeom(const RectF& r) const;
    RectF outputRect(const RectF& r) const;               // плеер: кнопка вывода звука справа от кнопок
    RectF tilePlate(const RectF& tile) const;          // подложка под значком плитки полки
    RectF tileCloseRect(const RectF& tile) const;      // «×» в углу подложки — убрать с полки
    RectF shelfArrowRect(const RectF& r, int side) const; // «‹» (0) и «›» (1) у краёв ряда полки
    float shelfMaxScroll() const;                      // насколько ряд длиннее полки (0 — помещается)
    RectF clearRect(const RectF& r, Page page) const;   // «Очистить» справа в шапке (полка, уведомления); пусто — нет
    void shelfLayout(bool snap = false);                // места плиток в ряду (загрузки — первыми) и их число
    void noticeLayout();                                // места строк уведомлений (страница не на виду — сразу на месте)
    // Имя файла в две строки [≈ Finder]: по словам; не помещается — конец первой строки «…», во второй — конец имени
    // (расширение видно)
    std::pair<std::wstring, std::wstring> twoLineName(const std::wstring& name, float width, bool raw) const;
    mutable std::map<std::wstring, std::pair<std::wstring, std::wstring>> nameCache_; // имя и ширина → две строки (меряется раз)
    RectF rowRect(const RectF& r, int i) const;         // строка уведомления i
    RectF rowAt(const RectF& r, float slot) const;      // строка на месте slot (у уходящей — её последнее место)
    RectF rowCloseRect(const RectF& row) const;         // её «×» (под курсором)
    // Подложка внутри карточки — концентрично её углам: у угла карточки угол подложки = угол карточки минус отступ, в
    // середине — inner [A: вложенное повторяет внешнее]
    ComPtr<ID2D1PathGeometry> innerPlate(const RectF& plate, const RectF& card, float cardRadius, float inner) const;
    const Banner* bannerById(int id) const;
    Hit hitAt(POINT p) const;
    void text(ID2D1DeviceContext* d2d, const std::wstring& s, float x, float y, float w, float size, DWRITE_FONT_WEIGHT weight, D2D1_COLOR_F c,
              bool raw = true, TextAlign align = TextAlign::Leading, bool tabular = false, float marquee = -1);
    float textWidth(const std::wstring& s, float size, DWRITE_FONT_WEIGHT weight, bool raw = true) const;
    // Крупные цифры (таймер, секундомер) — SF Pro Rounded с моноширинными цифрами, как у таймера iPhone
    void roundedDigits(ID2D1DeviceContext* d2d, const std::wstring& s, float x, float y, float w, float size, D2D1_COLOR_F c,
                       DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_MEDIUM, TextAlign align = TextAlign::Leading);
    // Строка по базовой линии (а не по верху строки): подписи разных кеглей на одной линии, как у Apple
    void textAt(ID2D1DeviceContext* d2d, const std::wstring& s, float x, float baseline, float w, float size, DWRITE_FONT_WEIGHT weight,
                D2D1_COLOR_F c, TextAlign align = TextAlign::Leading, bool tabular = false, float marquee = -1);
    float baselineOf(float size, DWRITE_FONT_WEIGHT weight) const; // от верха строки text() до базовой линии, px
    // Время, где цифры меняются «прокруткой» [A iOS: numericText — изменившиеся цифры уезжают вниз, новые приходят сверху]:
    // по правому краю, по базовой линии; id — своё место (у каждого места — прежняя строка и начало смены). Ширина строки.
    // roll = false — меняется сразу (линейка таймера: [M IMG_3027] цифры при выборе времени не катятся)
    float rollText(ID2D1DeviceContext* d2d, int id, const std::wstring& s, float right, float baseline, float size, DWRITE_FONT_WEIGHT weight,
                   D2D1_COLOR_F c, bool roll = true);
    struct Roll {
        std::wstring cur, prev;
        ULONGLONG at = 0;
        ULONGLONG drawn = 0; // когда рисовали: давно не было на экране — новое значение встаёт сразу, без прокрутки от старого
    };
    // Знак в размытии (смена цифр [M IMG_3027: уходящая цифра размывается, новая проясняется]); sigma — px
    void blurredText(ID2D1DeviceContext* d2d, const std::wstring& s, float x, float y, float w, float size, DWRITE_FONT_WEIGHT weight,
                     D2D1_COLOR_F c, float sigma);
    std::map<int, Roll> rolls_;
    ULONGLONG rollUntil_ = 0;                  // пока цифры катятся — кадры
    mutable std::map<int, float> baselines_;   // baselineOf: по кеглю и толщине
    void setArtTints(const MediaState& m);     // два цвета волны — сверху и снизу обложки
    ComPtr<IDWriteTextFormat> roundedFormat_;
    float roundedSize_ = 0;
    int roundedWeight_ = 0;
    void shelfRefresh();                          // файлы полки ещё на месте? (открыли полку, вынесли файл)
    static bool remotePath(const std::wstring& path); // сетевой путь или сетевой диск: наличие в потоке окон не проверять
    void icon(ID2D1DeviceContext* d2d, IslandIcon i, float x, float y, float size, D2D1_COLOR_F c, float level = 1, float weight = 1);
    void art(ID2D1DeviceContext* d2d, ID2D1Bitmap* bmp, const RectF& r, float radius, float alpha, IslandIcon fallback = IslandIcon::Note);
    void wave(ID2D1DeviceContext* d2d, float right, float cy, float maxH, float bar, float gap, float alpha);
    void ring(ID2D1DeviceContext* d2d, float cx, float cy, float r, float width, float progress, D2D1_COLOR_F c, float alpha, bool spin = false);
    ComPtr<ID2D1Bitmap1> bitmap(const std::vector<uint8_t>& pbgra, UINT w, UINT h);
    ComPtr<ID2D1Bitmap1> bitmap(const IconImage& img);
    float stage(float q, int index) const; // каскад: элемент index появляется чуть позже
    bool tickWave(double dt);
    ComPtr<ID2D1Effect> blur_;            // размытие появляющегося содержимого

    // ── действия ──
    void act(const Hit& h, POINT p);
    void mediaCommand(int which);
    void startTimer(double seconds);
    void startStopwatch();
    void stopTimer();
    void finishTimer();
    void pushBanner(Banner b);
    bool bannerPage(Page& out) const; // во что раскрывается баннер, если курсор на нём задержался (уведомления, плеер); нечего — false
    void nextBanner();
    void dismissBanner();
    void bannerVisible(bool visible);              // первый баннер показан / заслонён: его время идёт только пока он виден
    void bump();                                    // «толчок» выреза: ещё одно событие в том же виде
    void openNotice(const Notice& n);
    void removeNotice(uint32_t id);
    void forgetNotice(uint32_t id);
    void silenceNotices(bool keepDraft);
    void updateNotices(NoticeBatch batch);
    bool noticeAllowed(const Notice& n) const;
    bool exclusiveFullscreen() const;              // игра в монопольном полноэкранном режиме (QUNS_RUNNING_D3D_FULL_SCREEN)
    static bool overFullscreen(BannerKind k);      // баннер, который виден и над полноэкранной игрой (как на iPhone)
    void flushMissed();                            // игра вышла из монопольного режима — пропущенное, что ещё не прочитано
    bool shelfAdd(const std::vector<std::wstring>& paths,const std::wstring& imageId={},int destination=-1,const shelfimage::Result* saved=nullptr);
    using Board=std::vector<ShelfItem>;
    Board& board(unsigned index) {return index==currentBoard_?shelf_:storedBoards_.at(index);}
    const Board& board(unsigned index) const {return index==currentBoard_?shelf_:storedBoards_.at(index);}
    bool shelfAvailable() const;
    void switchBoard(unsigned index);
    void moveToBoard(unsigned index);
    void pinSelection(bool pinned);
    void shelfPreview(int index);
    void shelfLaunch(int index);
    void shelfMore(POINT screen);
    void shelfExport(shelfops::Mode mode,const std::wstring& folder={});
    void shelfExportReady();
    bool shelfKey(UINT key);
    void selectTile(int index,bool additive,bool range);
    void rememberShelf(const ShelfItem& item,unsigned index);
    void restoreShelf();
    void expireShelf(int64_t time);
    void syncShelf();
    RectF boardRect(const RectF& r,int index) const;
    void drawBoardControls(ID2D1DeviceContext*,const RectF& r,float q);
    void stopShelfPad();
    void dismissShelfPad();
    static constexpr UINT_PTR kPadClose=3,kShelfExpire=4;
    void forgetItem(const ShelfItem& item);
    void clearShelf();
    void showShelfDrop();
    void shelfImageReady();
    void shelfImageMessage(shelfimage::Error error);
    void shelfRemove(const std::vector<int>& index);
    void shelfAction(int which);                     // 0 открыть, 1 в Проводнике, 2 путь, 3 ZIP, 4 убрать, 5 очистить
    std::vector<int> shelfSelection() const;
    void shelfDragOut(int index);
    void dragOutPath(const std::wstring& path);   // файл из баннера (загрузка, снимок) — перетащить куда угодно
    void dragOutPaths(const std::vector<std::wstring>& paths);
    void shelfMenu(int index, POINT screen);
    void loadShelf();
    void saveShelf();
    void requestIcon(ShelfItem& item);
    void playSound(const wchar_t* name);
    void beginDrop();
    void dropOver(POINT screen);
    void endDrop(bool dropped, const std::vector<std::wstring>& paths);
    void setTitleForAccessibility();
    void verifyReachable();                       // форма улеглась: остров сверху и ловит мышь? нет — поднять и записать в журнал
    std::string hitLog_;                          // что последним записано о форме окна ввода (журнал — только перемены)
    void armLeave(double seconds);                // свернуться, если курсор так и не придёт
    bool draggingOut_ = false;                    // файлы с полки тащат наружу — свою же полку не принимать
    bool pressSettled_ = false;                   // нажатие пришлось на вид, который уже проявился целиком
    static constexpr UINT_PTR kTimerDragOut = 13; // пока тащат с полки: курсор ушёл с карточки — свернуться; кадры (pumpFrame)
    ULONGLONG lastShot_ = 0;
    void createEdge();
    void updateEdge();
    static LRESULT CALLBACK edgeProc(HWND, UINT, WPARAM, LPARAM);

    Services svc_;
    IslandShape shape_;
    MonitorInfo monitor_{};        // где остров сейчас
    MonitorInfo home_{};           // основной монитор (setMonitor); «тот, где курсор» — выбирается при появлении
    bool haveMonitor_ = false;
    MonitorInfo targetMonitor() const;
    bool suppressed_ = false;
    // Уведомление на баннере: 0 — обычное, 1 — под курсором раскрыто (текст целиком), 2 — с полем ответа. Ступень входит в
    // номер вида баннера (sub = id + ступень · kStageStride): смена — как смена содержимого, форма растёт пружиной
    static constexpr int kStageStride = 1 << 20;
    int noticeStage_ = 0, noticeStageId_ = 0;
    TextEdit reply_;
    uint32_t replyRequest_ = 0, replyPending_ = 0;
    bool replyInvalid_ = false;
    bool batchingNotices_ = false;
    CaretBlink replyBlink_;
    HWND replyPrevForeground_ = nullptr; // кто был впереди до поля ответа — ему фокус обратно
    void setNoticeStage(int stage);
    void sendReply();
    void leaveReply();                   // Esc, отправили: поле прочь, фокус — тому, кто был впереди
    float noticeFullHeight(const Notice& n, int stage) const; // высота раскрытого уведомления, px
    float noticeBodyHeight(const Notice& n) const;            // текст целиком (не больше noticeLines строк), px
    RectF replyFieldRect(const RectF& r, const Notice& n) const;
    std::wstring noticeFullBody(const Notice& n) const;
    std::vector<uint32_t> missed_; // уведомления, пришедшие при монопольном полноэкранном режиме (показать их было нельзя)
    bool testFullscreen_ = false, testExclusive_ = false;
    View view_ = View::None;
    int sub_ = 0;
    Page page_ = Page::Media;
    bool expanded_ = false;        // раскрыт (наведением, нажатием, клавиатурой)
    bool keyboard_ = false;        // раскрыт с клавиатуры — у окна фокус
    bool revealed_ = false;        // простой «при наведении»: курсор у края — вырез выплыл
    bool inside_ = false;
    bool dropping_ = false;
    Hit hot_, pressed_;
    // [≈ Liquid Glass] Нажатая стеклянная кнопка раздувается и светлеет, отпустили — пружинит обратно; pressGlass_ —
    // чья капсула (остаётся, пока пружина не вернётся)
    Hit pressGlass_;
    Spring btnPress_{0};
    float pressOf(Hit::Kind kind, int index) const {
        return pressGlass_.kind == kind && pressGlass_.index == index ? std::max(0.0f, (float)btnPress_.value()) : 0.0f;
    }
    POINT pressAt_{};
    float swipe_ = 0;              // смахивание баннера, px
    bool seeking_ = false;
    float seekFraction_ = 0;
    ULONGLONG seekAt_ = 0;         // своя перемотка: пока программа не догнала (seekSettle) — положение наше
    void takeTimeline(MediaState& m); // положение от программы — без рывков назад и мелкой дрожи (positionSlack)
    // Кнопки плеера: яркость (серая — «нельзя») пружиной; «нельзя» — с какого времени (короткое — не показываем)
    Spring ctlAlpha_[3] = {Spring{1}, Spring{1}, Spring{1}};
    ULONGLONG ctlOffAt_[3] = {};
    float swipeYRaw_ = 0;          // баннер тянут вверх — обратно в вырез, px
    // Скорость руки, пока тянут баннер (px/с, сглажено): отпустили — форма летит с ней, бросок короче порога — тоже смахивает
    float swipeVelX_ = 0, swipeVelY_ = 0;
    std::chrono::steady_clock::time_point swipeAt_{};
    float shelfScroll_ = 0, noticeScroll_ = 0; // куда прокручены полка и уведомления (цель)
    Spring shelfScrollShown_{0}, noticeScrollShown_{0}; // что видно: догоняет цель пружиной scroll.wheel [дизайн-система: прокрутка плавная]
    float wheelAcc_ = 0;           // колесо над полосой выреза листает страницы — по целому щелчку

    Spring w_{0}, h_{0}, radius_{0};
    Spring hover_{0}, press_{0}, magnet_{0}, swipeX_{0}, swipeY_{0};
    Spring bubbleR_{0}, bubbleX_{0}, otherR_{0}, otherX_{0}, outerR_{0};
    Spring seekGrow_{0}, artFade_{1};
    Spring hudLevel_{0};           // полоска громкости едет к новому уровню
    Spring bump_{0};               // «толчок» (ещё одно уведомление той же программы): вырез на миг раздаётся
    Spring hotGlow_[10];
    Spring tabX_{0};               // «таблетка» переключателя: номер выбранной страницы (едет пружиной)
    Spring tabN_{0};               // сколько сегментов (дорожка меняет ширину плавно)
    Spring tabHot_[6];             // подсветка сегмента под курсором
    Spring clearHot_{0};           // «Очистить» под курсором: стекло проявляется, текст белеет
    Spring shelfArrow_[2];         // «‹ ›» у краёв полки: видны, пока курсор над полкой, а с той стороны есть спрятанные плитки
    Spring header_{0};             // шапка есть (0…1): содержимое страницы опускается вместе с формой
    Spring headerShow_{0};         // шапка видна (прозрачность): не мигает при смене страниц
    Spring shelfCount_{0};         // плиток в ряду (полка сужается плавно, ряд посередине)
    // Координатор: у острова одна цель (view_, sub_), форма — три пружины одной цели и одних параметров; содержимое —
    // слоями, и новый слой проявляется, только когда прежние ушли и форма прошла revealAt пути (tickContent)
    Shape shapeFrom_{};            // форма в момент последней смены цели — от неё считается путь
    View shapeView_ = View::None;  // для какого вида поставлена цель формы (тот же вид — размер меняется «на месте»)
    int shapeSub_ = 0;
    // Смена содержимого капсулы той же высоты (музыка, таймер, загрузка ↔ подсказки громкости и раскладки): форма меняет только
    // ширину — новое содержимое проявляется, как только ушло прежнее, не дожидаясь середины пути формы
    bool capsuleSwap_ = false;
    // Обложка сквозь смену вида [M запись Apple v2, кадры 199–203]: капсула с музыкой ↔ раскрытый плеер — обложка не гаснет и
    // не проявляется заново, а переезжает и растёт вместе с формой (рисует сам остров, виды свою пропускают — heroArt_)
    bool heroPair_ = false;        // нынешняя смена формы — между двумя видами с обложкой (капсула, новая песня, плеер)
    bool heroArt_ = false;         // в этом кадре обложку рисует остров
    View heroFrom_ = View::None;   // откуда едет обложка (вид прежней цели формы)
    int heroFromSub_ = 0;
    Shape heroFromShape_{};        // и прежняя цель формы (баннера новой песни к этому времени может уже не быть в очереди)
    bool shapeTrack_ = false;      // цель формы — баннер новой песни
    bool heroMedia(View v, int sub) const;     // капсула с музыкой, баннер новой песни или страница плеера
    struct HeroGeom {                          // где у вида обложка и волна (от нынешней формы)
        RectF art;
        float radius = 0, waveRight = 0, waveCy = 0, waveH = 0, waveBar = 0, waveGap = 0, dim = 1;
    };
    HeroGeom heroGeom(View v, int sub, const RectF& s) const;
    void drawHeroArt(ID2D1DeviceContext* d2d, const std::function<void(float blurPx, const std::function<void()>&)>& paint);
    float heroProgress() const; // доля пути формы от прежнего вида к новому (как едут края)
    // Баннер уведомления раскрылся в список: значок, имя, текст и «когда» едут с краями формы в свою строку списка (heroRow_),
    // как обложка у плеера; пока едут, их рисует остров, а не баннер и не строка
    bool heroNotice_ = false, heroNotes_ = false;
    int heroRow_ = 0;
    Notice heroNote_;
    void drawHeroNotice(ID2D1DeviceContext* d2d, const std::function<void(float blurPx, const std::function<void()>&)>& paint);
    // Размер формы под курсором: капсула и баннер подрастают (наведение); без «толчка» и нажатия
    void grownSize(View v, float& w, float& h) const;
    float bannerScale() const;  // баннер под курсором — больше целиком, от середины (форма и содержимое), 1 — нет
    float heroScale_ = 1;       // каким был баннер, когда раскрылся (с него начинается перелёт содержимого)
    Shape pendingShape_{};
    double pendingWait_ = -1;      // сворачивание ждёт, пока уйдёт содержимое (сколько уже ждём, с; < 0 — не ждём)
    std::vector<Layer> layers_;
    int overlapFrames_ = 0;        // шаги, когда два слоя видны вместе (хореография нарушена)
    float overlapMax_ = 0;
    bool timerPicker_ = false;     // страницу таймера открыли нарочно (Пункт управления, меню) — выбор времени
    float gap_ = 0;
    HMONITOR gapMonitor_ = nullptr;

    // Музыка
    MediaState media_;
    bool testMedia_ = false;
    bool testDemo_ = false;
    int testTrack_ = 0;
    std::vector<uint8_t> testArtPixels_; // обложка примера: из неё — обложки «других песен» примера
    UINT testArtSide_ = 0;
    ULONGLONG mediaPausedAt_ = 0;
    ComPtr<ID2D1Bitmap1> art_, artOld_;
    uint64_t artSerial_ = 0;
    D2D1_COLOR_F tint_ = D2D1::ColorF(1, 1, 1, 1);
    D2D1_COLOR_F tint2_ = D2D1::ColorF(0.6f, 0.6f, 0.6f, 1); // [M iOS 27] волна — сверху цвет верха обложки, снизу — её низа
    // Таймер iOS 27: значение линейки, мин (пружиной — едет к целому после отпускания), перетаскивание; переход «выбор → идёт»
    Spring pick_{15};
    bool pickInit_ = false;        // линейка ещё не открывалась — начать с rulerDefault
    ULONGLONG holdOpenUntil_ = 0;  // [M iOS 27] запустили таймер — идущий держится раскрытым (подтверждение), даже если курсор ушёл
    bool rulerDrag_ = false, rulerMoved_ = false;
    float rulerX0_ = 0, wheelPick_ = 0;
    double rulerV0_ = 0;
    Spring timerMode_{0};          // 0 — выбор времени, 1 — таймер идёт: содержимое сменяется на месте
    Spring startHot_{0};           // «Запустить таймер» под курсором
    // [M IMG_3027] Вспышка делений: пока линейку двигают, деление под указателем загорается (оранжевый → жёлтый → белый, с
    // ореолом), прежние гаснут — быстро двигают: хвост жёлтых, медленно — одно белое. Колесо и щелчок «двигают» до конца
    // пружины и ещё tickHold (rulerNudge_)
    std::vector<Spring> tickGlow_;
    bool rulerNudge_ = false;
    ULONGLONG rulerNudgeAt_ = 0;
    ComPtr<ID2D1Bitmap1> tickHalo_;
    float tickHaloKey_ = 0;
    bool tickRulerGlow(double dt);
    ID2D1Bitmap1* tickHalo(float tw, float th);
    void nudgeRuler() {
        rulerNudge_ = true;
        rulerNudgeAt_ = GetTickCount64();
    }
    // Идущий таймер, каким его видно в последний раз: отменили — уходящая капсула так и уходит (не сменяется линейкой)
    struct {
        bool paused = false, valid = false;
        double elapsed = 0;
    } runShown_,watchShown_;
    // Плеер: смена «пауза ↔ играть» [M IMG_3028 по кадрам]: прежний символ за glyphOut сжимается и тускнеет (glyphPhase_ 1),
    // новый растёт из glyphFrom с перелётом и разгорается (glyphScale_, glyphAlpha_). Смена посреди смены — с того, что на
    // экране, без скачка. На паузе обложка меньше (artPause_, с отскоком — без зажима в 0…1) и темнее (pauseK_)
    Spring glyphScale_{1}, glyphAlpha_{1}, pauseK_{0}, artPause_{0};
    bool shownPlaying_ = true;     // какой символ нарисован: пауза — когда играет
    int glyphPhase_ = 0;
    ULONGLONG glyphAt_ = 0;
    float glyphOut0_ = 1, glyphOutA0_ = 1; // с какого размера и яркости прежний символ начал уходить
    void glyphNow(float& scale, float& alpha) const;
    // Та же смена символа — у остальных значков, что меняются на месте [аудит согласованности 05.11: в плеере символ
    // перетекал, а у таймера, Caps Lock, «без звука» и в подсказке-сообщении — подменялся в кадр]: прежний (shown) сжимается и
    // тускнеет за glyphOut, новый (want) растёт из glyphFrom пружиной glyphIn и разгорается glyphFade
    struct GlyphSwap {
        int shown = 0;            // какой символ нарисован (состояние)
        int phase = 0;            // 1 — прежний уходит
        double elapsed = 0;
        float out0 = 1, outA0 = 1;
        Spring scale{1}, alpha{1};
    };
    bool glyphSwapTick(GlyphSwap& g, int want, bool visible, double dt);
    void glyphSwapNow(const GlyphSwap& g, float& scale, float& alpha) const;
    Spring watchPrecision_{0};
    GlyphSwap runGlyph_, watchGlyph_, compactTimerGlyph_, capsGlyph_, muteGlyph_, infoGlyph_;
    // Баннер уведомления обновился на месте (ещё одно от той же программы): прежние заголовок и текст тают и уходят вверх, новые
    // проявляются снизу — как подписи плеера при смене песни (titleSwap*) [аудит согласованности 05.11: подменялись в кадр]
    std::wstring noticePrevTitle_, noticePrevBody_;
    int noticeSwapId_ = 0;
    Spring noticeSwap_{1};
    RectF pausedArt(const RectF& r, bool compact) const; // обложка сейчас: на паузе — меньше от середины
    float pausedDim(bool compact) const;                 // и во сколько темнее
    // Смена песни в плеере [M IMG_3036]: обложка переворачивается вокруг вертикали (artFlip_: 0 → 1 = 180°, с перелётом);
    // «вперёд» — влево (flipDir_ 1), «назад» — вправо (−1). До середины видна прежняя (flipFrom_), за серединой — новая: из
    // размытия и света от flipBackAt_. Новая смена посреди переворота — с того угла и скорости, что на экране
    Spring artFlip_{1};
    bool flipping_ = false;
    int flipDir_ = 1;
    ULONGLONG flipBackAt_ = 0;
    ComPtr<ID2D1Bitmap1> flipFrom_;
    ComPtr<ID2D1Effect> flipBorder_, flipBlur_, flipPersp_;
    int skipDir_ = 0;                        // какую кнопку нажали последней: 1 — «вперёд», −1 — «назад» (куда переворачивать)
    ULONGLONG skipCmdAt_ = 0, trackAt_ = 0;  // когда нажали; когда сменилась песня (обложка приходит позже названия)
    void startArtFlip(int dir);
    bool tickArtFlip(double dt);
    void drawArtFlip(ID2D1DeviceContext* d2d, const RectF& r, float radius, float alpha);
    // Обложка с размытием внутри формы (края чёткие) и светом поверх — для переворота
    void artSoft(ID2D1DeviceContext* d2d, ID2D1Bitmap* bmp, const RectF& r, float radius, float alpha, float blurPx, float wash);
    ComPtr<ID2D1PathGeometry> artShape(const RectF& r, float radius) const;
    // Кнопки «назад/вперёд» [M IMG_3036]: отпустили — передний треугольник сжимается к острию и гаснет, задний переезжает на
    // его место, сзади вырастает новый (skipAt_, за skipShift); потом символ подпрыгивает (skipBounce_)
    ULONGLONG skipAt_[2] = {0, 0};
    bool skipKicked_[2] = {true, true};
    Spring skipBounce_[2];
    void drawSkip(ID2D1DeviceContext* d2d, int button, float x, float y, float size, D2D1_COLOR_F c);
    static constexpr int kMaxBars = 9;
    float barLevel_[kMaxBars]{}, barTarget_[kMaxBars]{}, barCeil_[kMaxBars]{}, barFloor_[kMaxBars]{};
    ULONGLONG spectrumAt_ = 0;
    bool waveLive_ = false, testWave_ = false;
    // Шаг волны (tickWave) — по часам: между шагами часы кадров спят, шаг кадра после пробуждения — не время с прошлого шага
    std::chrono::steady_clock::time_point waveAt_{};
    bool waveMoving_ = false; // столбики ещё не дошли до цели на прошлом шаге
    double marquee_ = 0, marqueeTime_ = 0;

    // Таймер и секундомер
    double timerTotal_ = 0;
    ULONGLONG timerEnd_ = 0;
    double timerPaused_ = -1;      // ≥ 0 — на паузе, осталось столько
    Act preferredClock_ = Act::Timer;
    std::chrono::steady_clock::time_point stopwatchStart_{};
    double stopwatchAcc_ = 0;
    double watchTestTime_ = -1; // only for deterministic capture of D2D test frames
    bool stopwatchRunning_ = false, stopwatchOn_ = false;
    double spin_ = 0;

    // Загрузки, приватность, питание
    std::vector<DownloadItem> downloads_;  // идут (готовые и отменённые — сразу прочь)
    // Загрузка на виду: растёт (не дольше downloadStale назад) и есть что показать — имя или байты
    static constexpr int transferRows=3;
    static constexpr float transferLine=55;
    std::deque<DownloadItem> finished_;
    int transferSeq_=0, transferIndex_=0,transferFocus_=0;
    float transferWheel_=0;
    int transferCount() const;
    int nextTransferId();
    const DownloadItem* transferAt(int index) const;
    const DownloadItem* transferById(int id) const;
    TransferSummary transferSummary() const;
    bool spinVisible() const;
    bool scrollTransfers(int delta);
    bool transferKey(UINT key);
    RectF transferRow(RectF r,int offset) const;
    Hit transferHit(RectF r,POINT point) const;
    void drawTransfers(ID2D1DeviceContext* d2d,RectF r,float q);
    void useTransfer(int id,bool shelf);
    void transferMenu(int id,POINT screen);
    bool downloadShown(const DownloadItem& d) const;
    int shownDownloads() const;
    bool pruneDownloads(); // замершие — прочь (true — что-то убрали)
    PrivacyWatcher::State privacy_;
    bool acOnline_ = true;
    int lastBattery_ = -1;

    // Баннеры, подсказка, уведомления
    std::deque<Banner> banners_;
    int bannerSerial_ = 0;
    struct {
        bool on = false;
        Hud kind = Hud::Volume;
        float level = 0;
        bool muted = false;
        IslandIcon icon = IslandIcon::TextScan; // значок сообщения (Info)
        std::wstring text;
        std::wstring prevText;     // прежняя подпись (другой язык): тает, пока новая проявляется
        double hold = 0;
    } hud_;
    // Смена подписи на месте [≈ contentTransition Apple]: прежняя уходит (hudOld_ → 0), новая проявляется (hudNew_ → 1) —
    // когда прежняя почти ушла. [M видео пользователя 03.11: «русский» вставал сразу, в узкой капсуле — «русск…», потом прыгал]
    Spring hudOld_{0}, hudNew_{1};
    std::vector<NoticeRow> history_;
    // Значки: запрос IconLoader → ключ («app:<AUMID>», «file:<путь>», «shot»), готовые — по ключу; вид плитки — по ключу
    void trimIcons();
    uint64_t iconClock_ = 0;
    std::map<std::wstring,uint64_t> iconUsed_;
    std::map<uint64_t, std::wstring> iconWait_;
    std::map<std::wstring, ComPtr<ID2D1Bitmap1>> iconCache_;
    std::map<std::wstring, int> iconTile_;
    ID2D1Bitmap1* appIcon(const Notice& n);       // значок программы уведомления (запросит, если нет)
    // Логотипы из уведомлений (без значка Apple) — плитка строится после кадра, не посреди рисования (buildLogoTiles)
    std::map<std::wstring, IconImage> logoWait_;
    static constexpr UINT_PTR kTimerLogo = 18;
    void buildLogoTiles();
    // Фото отправителя (как сообщения iOS): круг или скруглённый квадрат на месте значка ir, значок программы app — в углу,
    // фото под ним вырезано. Фото нет — false (тогда рисуют значок). fill — во сколько раз плитка значка больше видимой части
    bool drawPhoto(ID2D1DeviceContext* d2d, const Notice& n, ID2D1Bitmap1* app, const RectF& ir, float fill, float alpha);
    std::map<uint32_t, ComPtr<ID2D1Bitmap1>> photoCache_; // по номеру уведомления
    std::map<uint32_t, ComPtr<ID2D1Bitmap1>> pictureCache_; // картинки сообщений — по номеру уведомления
    ID2D1Bitmap1* pictureBitmap(const Notice& n);
    void drawPicture(ID2D1DeviceContext* d2d, const Notice& n, const RectF& r, float radius, float alpha); // заполняя рамку (середина)
    float noticePictureHeight(const Notice& n) const; // в раскрытом: во всю ширину текста, не выше noticePictureMaxHeight, px
    ID2D1Bitmap1* fileIcon(const std::wstring& path, bool photo = false);
    void rememberApp(const Notice& n);            // программы, что присылали уведомления, — для «Системных настроек»
    std::vector<std::wstring> knownApps_;
    std::vector<std::pair<std::wstring,std::wstring>> appNames_;
    bool appNamesDirty_=false;
    SerialJobs appNameWriter_{SerialJobs::Apartment::MTA};
    void saveAppNames();
    ULONGLONG mediaLostAt_ = 0;   // программа музыки пропала (смена трека тоже ненадолго «теряет» её)
    bool mediaWasActive_ = false;

    // Полка
    struct SavedReference {std::wstring path;unsigned board=0;};
    Board shelf_;
    std::array<Board,shelf::boards> storedBoards_;
    std::deque<SavedReference> shelfUndo_;
    unsigned currentBoard_=0;
    int shelfAnchor_=-1;
    uint64_t shelfSeq_=0;
    std::array<uint64_t,shelf::boards> shelfGeneration_{};
    ShelfPad shelfPad_;
    class IslandDropTarget* padDrop_=nullptr;
    ULONGLONG padOpened_=0;
    bool padOver_=false,shelfInitialized_=false,shelfPersisted_=false;
    std::string lastLifetime_;
    SerialJobs shelfWriter_{SerialJobs::Apartment::MTA};
    shelfimage::Importer imageImporter_;
    ResultJobs<shelfops::Exported> exports_{SerialJobs::Apartment::STA};
    ResultJobs<std::wstring> snipJobs_;
    std::wstring shelfRoot_, shelfImages_;
    std::wstring lastShelfPath_;
    ULONGLONG lastShelfClick_ = 0;
    bool dropImage_ = false, isolatedShelf_ = false;
    // Убранные на виду плитки и строки — тают на своём месте (fade → 0), потом удаляются; в раскладке и нажатиях их нет
    struct ShelfGhost {
        ShelfItem item;
        float slot = 0;
        Spring fade{1};
    };
    struct RowGhost {
        NoticeRow row;
        float slot = 0;
        Spring fade{1};
    };
    std::vector<ShelfGhost> shelfGhosts_;
    // Плитки загрузок: появилась — растёт пружиной tile (downloadAppear_, по ключу загрузки); ушла (закончилась, отменили,
    // застыла) — тает на своём месте (downloadGhosts_). Что было на виду в прошлом кадре — downloadsSeen_ (ключ, место, имя)
    struct DownloadGhost {
        std::wstring name;
        uint64_t bytes = 0;
        float slot = 0;
        Spring fade{1};
    };
    struct DownloadSeen {
        std::wstring key, name;
        uint64_t bytes = 0;
        int slot = 0;
    };
    std::map<std::wstring, Spring> downloadAppear_;
    std::vector<DownloadGhost> downloadGhosts_;
    std::vector<DownloadSeen> downloadsSeen_;
    bool transferTilesDirty_=true;
    bool shelfShownLast_ = false; // полка была открыта в прошлом кадре
    bool tickDownloadTiles(double dt);
    std::vector<RowGhost> rowGhosts_;
    bool shelfLoaded_ = false;
    std::vector<std::wstring> dropPaths_;

    // Снимки экрана
    std::wstring shotPath_;
    std::wstring shotWhere_;       // подпись баннера своего снимка: «Сохранён в …» / «Скопирован в буфер обмена»
    ComPtr<ID2D1Bitmap1> shotBitmap_;
    struct {
        bool on = false;           // плашка снимка на острове
        bool recording = false;    // идёт запись экрана
        ULONGLONG recordStart = 0; // когда началась (GetTickCount64)
        bool live = false;         // плашка «вживую»: инструменты и действия сразу
    } capture_;
    enum class LiveKind { Group, Tool, Icon, Label, Well, Recents, Divider };
    struct LiveItem {
        LiveKind kind = LiveKind::Icon;
        RectF r;
        int id = 0;
        const char* symbol = nullptr;
        std::wstring label;
        bool selected = false, primary = false, dim = false, active = false, variants = false;
        Color color{0, 0, 0, 0};   // точка цвета
        float value = 0;           // толщина
    };
    struct LiveBar {
        std::vector<LiveItem> items;
        float width = 0, height = 0;
    };
    enum class LivePopKind { None, Style, Shapes, Blur, More, Censor, Record, Recents };
    enum class PopKind { Swatch, Track, Segment, Item, Toggle, Button, Header, Thumb, Sep };
    struct PopItem {
        PopKind kind = PopKind::Item;
        RectF r;
        LiveAction action = LiveAction::Tool;
        int value = 0;
        const char* symbol = nullptr;
        std::wstring label, sub, key;
        bool selected = false;
        Color color{0, 0, 0, 0};
        float metric = 0;          // сегмент толщины: толщина полоски, pt
        bool hoverable() const { return kind == PopKind::Swatch || kind == PopKind::Segment || kind == PopKind::Item || kind == PopKind::Toggle || kind == PopKind::Button || kind == PopKind::Thumb; }
    };
    struct LivePop {
        LivePopKind kind = LivePopKind::None;
        RectF anchor, rect;        // кнопка и окошко (раскрытое)
        float radius = 0;
        std::vector<PopItem> items;
    };
    struct PopSlot {
        LivePopKind kind = LivePopKind::None;
        int anchor = 0;            // номер кнопки, из которой выплёскивается
        // Ход 0…1 — пружина: раскрывается к 1 (livePopIn), закрывается к точке внутри кнопки (livePopOut, −livePopOutThrough:
        // втягивается с разгоном), перешло 0 — к 0 (livePopSettle: меньше 0 — влилось, кнопка пружинит); сменили окошко —
        // к 0 (livePopSwap). Путь формы один (render/LiquidMorph.h) — закрывается тем же путём назад [пользователь 05.11: «как
        // разворачивание, только реверс»]; ход — физический: трогается сразу, смена хода посреди движения наследует скорость
        // [видео пользователя 05.11 11.09: обратный ход раскрытия — «рвано, не физически, скорость странная»]
        Spring p{0};
        Spring puff{0};            // доля «вспухания» кнопки при раскрытии: закрываясь — гаснет (livePopPuff)
        bool open = false;         // цель — раскрыто
    };
    LiveState live_;
    PopSlot pop_[2];               // [0] — открытое (или открывается), [1] — закрывается (сменили окошко)
    int liveShape_ = 5, liveBlur_ = 0, liveMore_ = 12; // что показывают кнопки с вариантами: фигура, размытие, инструмент «⋯»
    std::array<Spring, kLiveIds> liveHover_;  // наведение на кнопки плашки
    std::array<Spring, 48> popHover_;         // на пункты окошка
    int liveHot_ = 0;              // кнопка под курсором
    ULONGLONG liveTipSeenAt_ = 0;  // когда подсказка последний раз была видна («прогрев» — liveTipWarm)
    ULONGLONG liveHotSince_ = 0;   // с какого времени (подсказка — после liveTipDelay)
    int liveTipId_ = 0;            // подсказка какой кнопки
    int liveTipMuted_ = 0;
    bool livePopFrozen_ = false;   // снимки по кадрам (testLivePop): окошко стоит, где поставили, — такт его не двигает и не убирает         // по ней нажали — подсказки нет, пока курсор не уйдёт с кнопки [≈ подсказки macOS]
    Spring liveTip_{0};
    std::wstring liveToastText_;   // сообщение под плашкой (вместо подсказки) — до liveToastUntil_
    ULONGLONG liveToastUntil_ = 0;
    Spring liveToastK_{0};
    std::vector<ComPtr<ID2D1Bitmap1>> liveThumbs_; // миниатюры недавних
    std::vector<std::wstring> liveCaptions_;       // и их подписи (время)
    bool liveBackdrop_ = false;    // окну дан рабочий стол под ним (place)
    bool liveLogged_ = false;      // кнопки плашки — в журнале (один раз за снимок)
    void backdropChanged() override;
    bool placing_ = false; // place(): окно встаёт на место — отклик рабочего стола будит кадр всегда
    LiveBar liveBar(const RectF& r) const;
    LiveBar liveBarBuild(const RectF& r) const;
    // Раскладка плашки — по её состоянию; одна и та же нужна десяткам мест за кадр (форма, стекло, кадр, нажатия) — без
    // пересчёта и замеров текста [аудит 05.11: ~20 раскладок за кадр, и в каждом виде острова — через contentW]
    struct LiveBarKey {
        float x = 0, unit = 0;
        int tool = 0, width = 0, censor = 0, shape = 0, blur = 0;
        bool translated = false, canUndo = false, canRedo = false;
        float color[4] = {};
        size_t thumbs = 0;
        uint64_t gen = 0, langGen = 0;
        bool operator==(const LiveBarKey&) const = default;
    };
    mutable LiveBarKey liveBarKey_[2];
    mutable LiveBar liveBarMemo_[2];
    mutable bool liveBarHave_[2] = {};
    mutable uint64_t layoutGen_ = 1; // настройки, язык, масштаб сменились — кэши раскладки и замеров недействительны
    const LiveItem* liveItem(const LiveBar& bar, int id) const;
    LivePop livePopLayout(const LiveBar& bar, LivePopKind kind, int anchor) const;
    LiquidMorph livePopNow(const LivePop& pop, const PopSlot& slot) const;
    ShapeClip islandClip() const; // нынешняя форма острова — обрезка стекла (координаты содержимого)
    static float livePopP(const PopSlot& s) { return (float)std::clamp(s.p.value(), 0.0, 1.0); } // ход окошка 0…1
    static bool livePopOpening(const PopSlot& s) { return s.open; }
    // Выбранное переезжает [≈ сегменты Tahoe]: линза инструмента (x, ширина), «таблетка» сегментов окошка (толщина,
    // оформление текста, сила размытия), кольцо выбранного цвета
    Spring lensX_{0}, lensW_{0};
    bool lensSnap_ = true;
    Spring segX_[3];
    LivePopKind segKind_ = LivePopKind::None;
    Spring swatchSel_[6];
    bool livePopShown(int slot = 0) const;     // окошко видно: его кнопка и оно — одно стекло
    void openLivePop(LivePopKind kind, int anchor);
    void liveClick(int id);
    void livePopClick(const PopItem& it);
    Hit liveHit(const RectF& r, POINT p) const;
    void liveGlass(const RectF& r, float q, std::vector<GlassItem>& out);
    void drawLiveBar(ID2D1DeviceContext* d2d, const RectF& r, float q);
    void drawLivePop(ID2D1DeviceContext* d2d);
    void drawLivePopSlot(ID2D1DeviceContext* d2d, const LiveBar& bar, int slot);
    void drawLiveTip(ID2D1DeviceContext* d2d);
    void drawLivePopGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float gap, const IslandShape::Params& shape);
    BackdropView livePopBackdrop(const BackdropView& bg, const IslandShape::Params& shape);
    bool liveTick(double dt);
    std::vector<RECT> livePopHitRects() const;
    std::wstring liveTip(int id) const;
    bool liveTipCapsule(const LiveBar& bar, std::wstring& text, float& cx, float& shown) const; // что под плашкой: сообщение или подсказка
    void symbol(ID2D1DeviceContext* d2d, const char* name, float x, float y, float size, D2D1_COLOR_F c, bool bold = false);
    bool shotIsVideo(const Banner& b) const;   // баннер снимка — запись экрана (видео), а не картинка
    void shotMenu(const std::wstring& path, POINT screen); // «⋯» баннера снимка

    // Окно-полоса у края (простой «при наведении», приём файлов, буфер обмена)
    HWND edge_ = nullptr;
    class IslandDropTarget* drop_ = nullptr;
    class IslandDropTarget* edgeDrop_ = nullptr;

    // Стекло: чёрный фон для шейдера (сквозь кнопки видно чёрный вырез)
    ComPtr<ID3D11ShaderResourceView> blackSrv_;
    // Окошко цвета плашки «вживую»: рабочий стол под окном с нарисованным островом — фон его стекла (livePopBackdrop)
    ComPtr<ID3D11Texture2D> popBg_;
    ComPtr<ID3D11RenderTargetView> popBgRtv_;
    ComPtr<ID3D11ShaderResourceView> popBgSrv_;
    ComPtr<ID3D11Texture2D> frozenTex_; // замёрзший экран под плашкой «вживую» (captureBackdrop)
    // Фон окошек над замёрзшим экраном — тот же, пока не сменились экран, место окна и форма острова: не копировать и не
    // пересчитывать уровни каждый кадр [аудит 05.11]
    const void* popBgFrom_ = nullptr;
    D3D11_BOX popBgBox_{};
    IslandShape::Params popBgShape_{};
    RECT frozenRect_{};
    std::map<std::wstring, ComPtr<IDWriteTextLayout>> textCache_;
    mutable std::unordered_map<std::wstring, float> widthCache_; // замеры textWidth (новый IDWriteTextLayout на каждый — дорого)
    // Бегущая строка — картинкой: Direct2D ставит текст на целые пиксели, и строка ехала ступеньками (0.45 px за кадр — кадр
    // стоит, кадр прыгает на пиксель); картинка с дробным сдвигом едет ровно
    std::map<std::wstring, ComPtr<ID2D1Bitmap>> marqueeCache_;
    bool marqueeLive_ = false;     // название в плеере длиннее места — бежит (кадры нужны каждый раз, а не только по часам)
    double marqueeWait_ = 0;       // ... стоит на паузе ещё столько, с — кадров не надо, разбудит таймер [аудит 05.11]
    std::chrono::steady_clock::time_point marqueeAt_{}; // время бегущей строки — по часам (между кадрами в паузе — простой)
    // Новая песня, пока плеер на виду: прежние название и исполнитель тают, новые проявляются (были — подменой в одном кадре)
    std::wstring prevTitle_, prevArtist_;
    Spring titleSwap_{1};
    void trackSwap(const std::wstring& title, const std::wstring& artist); // перед сменой media_: запомнить прежние
    std::string testActions_;
    std::wstring accessibleName_;
    ULONGLONG lastFrameTick_ = 0;
};

} // namespace tahoe
