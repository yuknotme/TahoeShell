#pragma once
#include "platform/PrivacyScan.h"
#include "platform/Translator.h"
#include "ui/MenuModel.h"
#include "ui/TahoeWindow.h"

namespace tahoe {

// «Разметка» снимка экрана [≈ Mac: миниатюра снимка → окно разметки; инструменты и действия — из Kadr]. Окно-панель
// (ui/TahoeWindow): сверху панель — светофор, имя и размер снимка, справа действия (Live Text, перевод, «Скрыть личное»,
// «Закрепить», «Скопировать», «⋯», «Готово»); под ней строка инструментов (выбор, перо, маркер, линия, стрелка, рамка, овал,
// лупа, текст, нумерация, размытие, «скрыть», ластик, обрезка, цвет, толщина, отмена и повтор); ниже — картинка.
// Фигуры — векторные и правятся (выбрать, сдвинуть, потянуть за ручки, удалить), пока окно открыто; «Готово» — файл и буфер
// обмена, закрыли с правками — файл тоже (как у Mac). Подробно — docs/architecture.md → «Снимок экрана в острове»
class MarkupWindow : public TahoeWindow {
public:
    enum class Tool { Select, Pen, Highlighter, Line, Arrow, Rect, Oval, Loupe, Text, Step, Blur, Hide, Eraser, Crop };
    enum class BlurKind { Rect, Oval, Brush, Outside };
    enum class TextStyle { Plain, Filled, Outline, Callout };

    MarkupWindow();
    // Снимок: файл (туда сохраняется) и его точки — BGRA, обычная (не премультиплицированная) альфа; пусто — прочитать файл
    bool open(const std::wstring& path, std::vector<uint8_t> bgra, UINT w, UINT h, const MonitorInfo& monitor);
    const std::wstring& path() const { return path_; }
    WPARAM tag() const { return tag_; } // номер запросов распознавания и перевода этого окна (WM_APP_TEXT_FOUND, WM_APP_TRANSLATED)

    // Наружу (App): меню кнопки (пункты, левый верхний угол на экране); «Закрепить поверх окон»; картинку — в файл (path
    // не пуст) и (или) в буфер обмена — кодирование и запись в фоне; распознавание и перевод в фоне — ответ сюда же
    std::function<void(std::vector<MenuItem>, POINT)> onPopupMenu;
    std::function<void(std::vector<uint8_t> bgra, UINT w, UINT h)> onPin;
    std::function<void(std::vector<uint8_t> bgra, UINT w, UINT h, std::wstring path, bool clipboard)> onExport;
    std::function<void(const std::wstring& text)> onCopyText;
    std::function<void(std::vector<uint8_t> bgra, UINT w, UINT h, WPARAM tag)> onRecognize;
    std::function<void(std::vector<std::wstring> lines, WPARAM tag)> onTranslate;
    void textFound(TextScan scan);
    void translated(Translation t);
    // Строка меню, пока окно активно [≈ Mac: у «Разметки» своё меню]: «Разметка», «Файл», «Правка», «Инструменты», «Окно»
    std::vector<MenuTitle> menuTitles();
    std::function<void()> onActive; // окно стало активным — строке меню пора показать его меню (свои окна WinEvent не видит)

    // Самопроверка: инструменты и мышь в точках картинки — те же пути, что у мыши
    void setTesting(bool on) { testMode_ = on; } // ссылки и диалоги не открываются
    void testTool(Tool t) { setTool(t); }
    void testDrag(D2D1_POINT_2F from, D2D1_POINT_2F to);
    void testClick(D2D1_POINT_2F at);
    void testType(const std::wstring& text);
    void testKey(WPARAM vk);
    void testUndo(bool redo) { undo(redo); }
    void testPress(int id) { press(id, POINT{}); }
    void testResize(int dx, int dy); // как протяжка правого нижнего угла на dx, dy (px)
    void testZoom() { onZoom(); }
    bool testLiveTextOn() const { return liveText_; }
    std::wstring testBarText() const { return bar_ == Bar::None ? std::wstring() : barText_; }
    float testBarTextRoom() const;  // ширина под текст плашки минус ширина текста (≥ 0 — помещается), px
    void testDone() { done(); }
    void testPrivacy(PrivacyLevel level) { applyPrivacy(level); }
    void testLiveText() { toggleLiveText(); }
    void testSelectAllText();
    std::wstring testSelectedText() const { return selectedText(); }
    int testShapes() const { return (int)shapes_.size(); }
    int testBlurShapes() const;
    bool testDirty() const { return dirty_; }
    bool testScanReady() const { return scan_.has_value(); }
    size_t testTextLines() const { return scan_ ? scan_->lines.size() : 0; }
    std::wstring testQr() const { return scan_ && !scan_->codes.empty() ? scan_->codes.front().text : std::wstring(); }
    bool testExport(std::vector<uint8_t>& bgra, UINT& w, UINT& h) { return renderDocument(bgra, w, h); }
    D2D1_SIZE_U testSize() const { return D2D1::SizeU(imgW_, imgH_); }
    POINT testButton(int id) const; // середина кнопки на экране

    // Кнопки панели (номера — для самопроверки и меню)
    enum Btn { kLiveText = 1, kTranslate, kPrivacy, kPin, kCopy, kMore, kDone, kColor, kWidth, kUndo, kRedo, kOptions, kToolBase = 100 };

protected:
    void drawBody(ID2D1DeviceContext* d2d, float a) override;
    bool bodyMouse(UINT msg, POINT p) override;
    bool bodyKey(UINT msg, WPARAM wp) override;
    bool bodyTick(double dt) override;
    LPCWSTR cursorAt(POINT local) override;
    void onHide() override;
    void onZoom() override;          // зелёная: окно на всю рабочую область и обратно
    void onActivated(bool active) override;

private:
    struct Shape {
        Tool kind = Tool::Pen;
        Color color{1, 0.231f, 0.188f, 1};
        float width = 4;
        std::vector<D2D1_POINT_2F> pts; // перо, маркер, кисть размытия; линия и стрелка — 2 точки
        D2D1_RECT_F rect{};             // рамка, овал, лупа, размытие, «скрыть», текст (левый верхний угол и размер)
        BlurKind blur = BlurKind::Rect;
        int strength = 1;               // 0…2 — сила размытия
        TextStyle textStyle = TextStyle::Plain;
        float fontSize = 24;
        std::wstring text;
        int number = 1;                 // нумерация
        bool automatic = false;         // размытие «Скрыть личное» — заменяется целиком при новом уровне
    };
    struct State {
        std::vector<Shape> shapes;
        D2D1_RECT_F crop{};
    };
    struct Button {
        int id = 0;
        RectF r;
        const char* symbol = nullptr;
        std::wstring label;             // у текстовых кнопок («Готово», плашка снизу)
    };
    enum class Bar { None, Toast, Busy, LiveText, Translation, Message };
    enum class Grab { None, Draw, Move, Handle, Crop, TextSelect, Erase };

    // Раскладка и вид
    void layout();
    D2D1_RECT_F viewRegion() const; // какая часть картинки на экране (обрезка; во время обрезки — вся)
    void updateView();
    D2D1_POINT_2F toDoc(POINT p) const;
    D2D1_POINT_2F toView(D2D1_POINT_2F d) const;
    float viewScale() const { return viewScale_; }
    const Button* buttonAt(POINT p) const;
    std::vector<Button> barButtons() const;
    std::vector<Button> barButtonsAt(const RectF& bar) const; // кнопки плашки в этой рамке (справа налево)
    RectF barRect() const;

    // Документ
    void loadBitmaps();
    void pushUndo();
    void undo(bool redo);
    void setTool(Tool t);
    void setColor(Color c);
    void setWidth(float w);
    int hitShape(D2D1_POINT_2F d) const;      // верхняя фигура под точкой (−1 — нет)
    int hitHandle(D2D1_POINT_2F d) const;     // ручка выбранной фигуры (−1 — нет)
    std::vector<D2D1_POINT_2F> handles(const Shape& s) const;
    D2D1_RECT_F bounds(const Shape& s) const;
    void moveShape(Shape& s, float dx, float dy);
    void finishText();
    void beginText(D2D1_POINT_2F at);
    float widthFor(int index) const;
    float blurSigma(int strength) const;
    ID2D1Bitmap1* blurred(int strength);      // картинка, размытая с этой силой (готовится один раз — вне кадра)
    void prepareBlurs();                      // размытые копии для всех фигур размытия (до кадра: свой BeginDraw)

    // Рисование фигур (в координатах картинки; трансформацию задаёт вызывающий)
    void drawShapes(ID2D1DeviceContext* d2d, bool exporting);
    void drawShape(ID2D1DeviceContext* d2d, const Shape& s, bool exporting);
    ComPtr<IDWriteTextLayout> textLayout(const Shape& s) const;
    bool renderDocument(std::vector<uint8_t>& bgra, UINT& w, UINT& h); // картинка с фигурами, обрезанная, обычная альфа

    // Действия
    void press(int id, POINT screenAnchor);
    void copyImage();
    void done();
    void saveNow();
    void restoreBar();                        // после «Скопировано» — снова плашка Live Text или перевода
    void saveAs();
    void showToast(const std::wstring& text);
    void toggleLiveText();
    void ensureScan();
    void applyPrivacy(PrivacyLevel level);
    void startTranslate();
    std::wstring selectedText() const;
    std::vector<std::pair<int, int>> wordOrder() const; // все слова (строка, слово) по порядку чтения
    int wordAt(D2D1_POINT_2F d) const;                  // номер слова в wordOrder под точкой
    Color sampleBackground(const RectF& box) const;      // цвет вокруг строки (перевод поверх неё)

    std::wstring path_;
    std::vector<uint8_t> pixels_;  // обычная альфа
    UINT imgW_ = 0, imgH_ = 0;
    ComPtr<ID2D1Bitmap1> image_;
    ComPtr<ID2D1Bitmap1> blurred_[3];
    std::vector<Shape> shapes_;
    D2D1_RECT_F crop_{};
    std::vector<State> undo_, redo_;
    bool dirty_ = false;

    Tool tool_ = Tool::Select;
    Color color_{1, 0.231f, 0.188f, 1};
    int widthIndex_ = 1;
    BlurKind blurKind_ = BlurKind::Rect;
    int blurStrength_ = 1;
    TextStyle textStyle_ = TextStyle::Plain;
    int textSize_ = 1;
    int selected_ = -1;
    int editing_ = -1;             // фигура-текст, которую набирают

    Grab grab_ = Grab::None;
    D2D1_POINT_2F grabFrom_{}, grabLast_{};
    int grabHandle_ = -1;
    D2D1_RECT_F cropFrom_{};
    bool grabMoved_ = false;
    bool grabDirty_ = false;       // dirty_ до нажатия: нажали и не поменяли ничего — как было

    // Раскладка (px окна)
    std::vector<Button> buttons_;
    RectF canvas_;
    float viewScale_ = 1, viewX_ = 0, viewY_ = 0;
    int hover_ = 0, pressed_ = 0;
    POINT mouse_{-1, -1};
    std::optional<RECT> unzoomed_;   // окно до зелёной кнопки (развёрнуто — есть)
    // Края окна тянут, как у любого окна Mac: какие края (1 лево, 2 верх, 4 право, 8 низ), откуда и каким было окно
    unsigned edgeAt(POINT p) const;
    void resizeTo(POINT cursor);     // протяжка края: курсор сейчас (экран)
    unsigned sizing_ = 0;
    POINT sizeFrom_{};
    RECT sizeRect_{};

    // Live Text, перевод, «Скрыть личное»
    WPARAM tag_ = 0;
    bool scanning_ = false, liveText_ = false;
    std::optional<TextScan> scan_;
    int textFrom_ = -1, textTo_ = -1;  // выделенные слова (номера в wordOrder)
    PrivacyLevel privacy_ = PrivacyLevel::Off;
    PrivacyLevel privacyPending_ = PrivacyLevel::Off; // уровень ждёт распознавания
    bool translateWanted_ = false;     // перевод ждёт распознавания
    std::optional<Translation> translation_;
    bool translating_ = false, showTranslation_ = false;

    Bar bar_ = Bar::None;
    std::wstring barText_;
    double toastLeft_ = 0;
    Spring barShow_{0};
    Spring hoverGlow_{0};
};

} // namespace tahoe
