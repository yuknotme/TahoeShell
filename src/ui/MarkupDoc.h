#pragma once
#include "core/Config.h"
#include "platform/PrivacyScan.h"
#include "platform/TextRecognizer.h"
#include "platform/Translator.h"
#include "render/Device.h"

#include <optional>

namespace tahoe {

// Разметка снимка поверх замёрзшего экрана (ui/CaptureOverlay) [инструменты — Kadr и «Разметка» Mac; docs/architecture.md →
// «Снимок экрана в острове»]: векторные фигуры, пока снимок не сделан, — выбрать, сдвинуть, потянуть за ручки, стереть;
// отмена и повтор; текст со снимка (Live Text), перевод, «Скрыть личное». Координаты — точки картинки (замёрзшего монитора);
// окна не знает: мышь и клавиши отдаёт хозяин, рисует — в его кадре и его трансформе. Толщины и кегли — pt × scale картинки
class MarkupDoc {
public:
    enum class Tool { Select, Pen, Highlighter, Line, Arrow, Rect, Oval, Loupe, Text, Step, Blur, Hide, Eraser };
    enum class BlurKind { Rect, Oval, Brush, Outside };
    enum class TextStyle { Plain, Filled, Outline, Callout };

    void init(Device* dev, Config* cfg) {
        dev_ = dev;
        cfg_ = cfg;
    }
    // Картинка — обычная (не премультиплицированная) альфа; scale — точек картинки в pt. Фигуры и отмена — с нуля
    void setImage(std::vector<uint8_t> bgra, UINT w, UINT h, float scale);
    void reset();       // фигур нет, отмены нет, текста и перевода нет (картинка остаётся)
    void release();     // картинку и копии — освободить (замёрзший экран закрыт)
    bool hasImage() const { return image_ != nullptr; }
    UINT width() const { return imgW_; }
    UINT height() const { return imgH_; }

    // Инструмент и свойства новых фигур; у выбранной фигуры цвет и толщина меняются тоже
    Tool tool() const { return tool_; }
    void setTool(Tool t);
    Color color() const { return color_; }
    void setColor(Color c);
    int widthIndex() const { return widthIndex_; } // 0…2 — тонкая, средняя, толстая (theme.markup.width1…3)
    void setWidthIndex(int i);
    BlurKind blurKind() const { return blurKind_; }
    void setBlurKind(BlurKind k) { blurKind_ = k; }
    TextStyle textStyle() const { return textStyle_; }
    void setTextStyle(TextStyle s);                 // и у набираемого (или выбранного) текста
    int blurStrength() const { return blurStrength_; }
    void setBlurStrength(int s);                    // 0…2; и у выбранного размытия
    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }
    void undo(bool redo);
    bool hasShapes() const { return !shapes_.empty(); }
    int shapeCount() const { return (int)shapes_.size(); }

    // Мышь — точки картинки; area — выделение (рисуют только в нём). press: true — нажатие забрал документ (рисует,
    // выбрал или тянет фигуру, набирает текст); false — не его (выделение решает хозяин)
    bool press(D2D1_POINT_2F d, const D2D1_RECT_F& area);
    void drag(D2D1_POINT_2F d);
    void release(D2D1_POINT_2F d);
    bool dragging() const { return grab_ != Grab::None; }
    void cancelDrag();                          // мышь отняли посреди протяжки — как было до нажатия
    bool hitTest(D2D1_POINT_2F d) const;        // «Выбор»: фигура или ручка выбранной под точкой
    LPCWSTR cursorAt(D2D1_POINT_2F d) const;    // nullptr — решает хозяин

    // Клавиши — сначала сюда: true — забрали
    bool editingText() const { return editing_ >= 0; }
    bool keyDown(WPARAM vk, bool ctrl, bool shift);
    bool character(wchar_t c);
    void finishText();
    bool hasSelection() const { return selected_ >= 0; }
    bool deselect();                            // Esc: снять выбор фигуры (true — было что снимать)
    bool deleteSelected();

    // Кадр (трансформ — от хозяина: точки картинки → поверхность): фигуры, Live Text, перевод, выбранная фигура. Размытые
    // копии готовятся до кадра (prepare — своё BeginDraw)
    void prepare();
    void draw(ID2D1DeviceContext* d2d, const D2D1_RECT_F& area, float viewScale);
    // Готовая картинка: рамка area (точки картинки) с фигурами (и переводом, если он показан); corner > 0 — углы
    // прозрачные (окно Windows 11), цвет под ними остаётся. Обычная альфа
    bool render(const RECT& area, float corner, std::vector<uint8_t>& bgra, UINT& w, UINT& h);
    // Та же рамка без разметки (распознавание текста)
    bool crop(const RECT& area, std::vector<uint8_t>& bgra, UINT& w, UINT& h) const;

    // Текст со снимка (Live Text), перевод, «Скрыть личное» — по рамке area. Распознавание и перевод — у хозяина (в фоне):
    // onRecognize / onTranslate; ответ — textFound / translated (с тем же tag — ответ на прежнюю рамку не принимается)
    void areaChanged(const RECT& area);         // выделение другое — прежнее распознавание не в счёт
    void toggleLiveText();
    bool liveTextOn() const { return liveText_; }
    void startTranslate();
    void toggleTranslation();                   // перевод ↔ оригинал
    bool translationShown() const { return translation_ && showTranslation_; }
    bool translating() const { return translating_ || (translateWanted_ && scanning_); }
    void applyPrivacy(PrivacyLevel level);
    PrivacyLevel privacy() const { return privacy_; }
    void textFound(WPARAM tag, TextScan scan);
    void translated(WPARAM tag, Translation t);
    std::wstring selectedText() const;          // Live Text: выделенные слова (ничего — весь текст)
    std::wstring allText() const { return scan_ ? scan_->all() : std::wstring(); }
    bool scanReady() const { return scan_.has_value(); }

    std::function<void()> onChanged;                                                   // перерисовать; острову — отмена, инструмент
    std::function<void(const std::wstring&)> onToast;                                  // подсказка острова
    std::function<void(std::vector<uint8_t> bgra, UINT w, UINT h, WPARAM tag)> onRecognize;
    std::function<void(std::vector<std::wstring> lines, WPARAM tag)> onTranslate;
    std::function<bool(const std::wstring&)> onCopyText;                               // true — текст в буфере обмена

    // Самопроверка
    int testBlurShapes() const;
    size_t testTextLines() const { return scan_ ? scan_->lines.size() : 0; }
    void testSelectAllText();

private:
    struct Shape {
        Tool kind = Tool::Pen;
        Color color{1, 0.271f, 0.227f, 1};
        float width = 3;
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
    enum class Grab { None, Draw, Move, Handle, TextSelect, Erase };

    float pt(float v) const { return v * scale_; }
    float widthFor(int i) const;
    float fontFor(int i) const; // кегль текста по толщине
    void pushUndo();
    void changed();
    void toast(const std::wstring& text) {
        if (onToast) onToast(text);
    }
    int hitShape(D2D1_POINT_2F d) const;
    int hitHandle(D2D1_POINT_2F d) const;
    std::vector<D2D1_POINT_2F> handles(const Shape& s) const;
    D2D1_RECT_F bounds(const Shape& s) const;
    void moveShape(Shape& s, float dx, float dy);
    void beginText(D2D1_POINT_2F at);
    float blurSigma(int strength) const;
    ID2D1Bitmap1* blurred(int strength);
    ComPtr<IDWriteTextLayout> textLayout(const Shape& s) const;
    void drawShape(ID2D1DeviceContext* d2d, const Shape& s, bool exporting, float viewScale);
    void drawTranslation(ID2D1DeviceContext* d2d);
    bool lineHidden(const RectF& line) const; // строку (точки картинки) задевает размытие или «Скрыть»
    void ensureScan();
    std::vector<std::pair<int, int>> wordOrder() const;
    int wordAt(D2D1_POINT_2F d) const;
    Color sampleBackground(const RectF& box) const;

    Device* dev_ = nullptr;
    Config* cfg_ = nullptr;
    std::vector<uint8_t> pixels_; // обычная альфа
    UINT imgW_ = 0, imgH_ = 0;
    float scale_ = 1;
    ComPtr<ID2D1Bitmap1> image_;
    ComPtr<ID2D1Bitmap1> blurred_[3];

    std::vector<Shape> shapes_;
    std::vector<std::vector<Shape>> undo_, redo_;
    Tool tool_ = Tool::Select;
    Color color_{1, 0.271f, 0.227f, 1};
    int widthIndex_ = 1;
    BlurKind blurKind_ = BlurKind::Rect;
    int blurStrength_ = 1;
    TextStyle textStyle_ = TextStyle::Plain;
    int selected_ = -1;
    int editing_ = -1;

    Grab grab_ = Grab::None;
    D2D1_POINT_2F grabFrom_{}, grabLast_{};
    int grabHandle_ = -1;
    bool grabMoved_ = false;
    std::vector<Shape> grabBefore_; // фигуры до нажатия (мышь отняли — вернуть)
    D2D1_RECT_F drawArea_{};        // выделение в миг нажатия: точки новой фигуры — в нём

    // Live Text, перевод, «Скрыть личное» — по рамке scanArea_
    RECT area_{};
    WPARAM tag_ = 0;
    bool scanning_ = false, liveText_ = false;
    std::optional<TextScan> scan_;
    int textFrom_ = -1, textTo_ = -1;
    PrivacyLevel privacy_ = PrivacyLevel::Off;
    PrivacyLevel privacyPending_ = PrivacyLevel::Off;
    bool translateWanted_ = false;
    std::optional<Translation> translation_;
    std::vector<bool> translateSent_; // по строкам scan_: ушла в перевод (под размытием и «Скрыть» — нет)
    bool translating_ = false, showTranslation_ = false;
};

} // namespace tahoe
