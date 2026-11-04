#pragma once
#include "common.h"

namespace tahoe {

struct Device;
class Config;

// Дизайн-система: всё, что делает интерфейс «как в macOS», в одном месте.
// - Типографика Apple: SF Pro Text до 20 pt, SF Pro Display от 20 pt, трекинг по таблице Apple,
//   текстовые стили HIG (Body 13, Headline 13 bold, Callout 12, Subheadline 11 …).
// - SF Symbols из установленного шрифта SF Pro (имена → коды в config/sfsymbols.json),
//   рисуются с центрированием по «чернилам» глифа.
// - Параметры растеризации текста ближе к CoreText (без хинтинга, без усиления контраста).

enum class TextStyle { LargeTitle, Title1, Title2, Title3, Headline, Body, Callout, Subheadline, Footnote, Caption1, Caption2 };

// Шрифт с уже посчитанным трекингом. Размеры — в пикселях (pt × масштаб).
struct Font {
    ComPtr<IDWriteTextFormat> format;
    float size = 13;       // px
    float tracking = 0;    // px, добавляется после каждого символа
    float lineHeight = 16; // px, межстрочный шаг стиля
};

enum class TextAlign { Leading, Center, Trailing };

class Design {
public:
    void init(Device* dev, const Config* cfg);
    void reload(); // после перечитывания конфига
    // Подбор растеризации в образцах (--specimen); в приложении значения берутся из theme.json
    void setRendering(float gamma, float enhancedContrast);

    // Шрифт по размеру в pt; scale — масштаб монитора × uiScale
    Font font(float sizePt, float scale, DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_REGULAR,
              TextAlign align = TextAlign::Leading);
    Font font(TextStyle style, float scale, TextAlign align = TextAlign::Leading);
    Font font(TextStyle style, float scale, DWRITE_FONT_WEIGHT weight, TextAlign align = TextAlign::Leading);

    // Раскладка строки с трекингом Apple (одна строка, без переноса, по центру по вертикали)
    // Строка интерфейса: переводится на язык TahoeShell (core/Lang.h). Введённое пользователем (поиск, поля) — *Raw
    ComPtr<IDWriteTextLayout> layout(const Font& f, std::wstring_view text, float maxWidth, float height);
    ComPtr<IDWriteTextLayout> layoutRaw(const Font& f, std::wstring_view text, float maxWidth, float height);
    float measure(const Font& f, std::wstring_view text);
    float measureRaw(const Font& f, std::wstring_view text);
    // Где у строки, отцентрованной в рамке высотой boxHeight, середина заглавных букв (px от верха рамки).
    // По ней выравниваются символы рядом с текстом — как в строке меню macOS.
    float capCenter(const Font& f, float boxHeight);
    // Строка в прямоугольнике; обрезка многоточием, если не помещается
    void drawText(ID2D1DeviceContext* d2d, const Font& f, std::wstring_view text, D2D1_RECT_F rect, ID2D1Brush* brush,
                  bool ellipsis = true);
    // То же без перевода: набранное пользователем, имена файлов и сетей — как есть
    void drawTextRaw(ID2D1DeviceContext* d2d, const Font& f, std::wstring_view text, D2D1_RECT_F rect, ID2D1Brush* brush,
                     bool ellipsis = true);

    // SF Symbols: код по имени ("wifi", "speaker.wave.2.fill"); 0 — нет такого
    UINT32 symbolCode(std::string_view name) const;
    bool hasSymbols() const { return symbolsOk_; }
    // Символ с центром в точке; sizePx — кегль (как у текста рядом), weight — толщина линий.
    // По горизонтали — середина «чернил» или (byAdvance) середина ширины глифа: в ней Apple заложила оптический центр
    // [M SF Pro: у play.fill слева 255 ед. пустоты, справа 39 — треугольник сдвинут вправо на 7 % ширины, у forward.fill —
    // на 3.8 %, у speaker.fill справа место под «волны»]. По «чернилам» треугольник в круге кажется сдвинутым влево
    void drawSymbol(ID2D1DeviceContext* d2d, std::string_view name, D2D1_POINT_2F center, float sizePx, ID2D1Brush* brush,
                    DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_REGULAR, bool byAdvance = false);
    void drawSymbol(ID2D1DeviceContext* d2d, UINT32 code, D2D1_POINT_2F center, float sizePx, ID2D1Brush* brush,
                    DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_REGULAR, bool byAdvance = false);
    // Где «чернила» символа, нарисованного drawSymbol с теми же центром, кеглем, толщиной и byAdvance, px
    D2D1_RECT_F symbolInk(std::string_view name, D2D1_POINT_2F center, float sizePx, DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_REGULAR,
                          bool byAdvance = false);
    // Размер «чернил» символа (для раскладки), px
    D2D1_SIZE_F symbolSize(std::string_view name, float sizePx, DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_REGULAR);

    // Трекинг Apple для SF Pro, pt (таблица из «SF Pro tracking», developer.apple.com/fonts)
    static float appleTracking(float sizePt);

private:
    void drawTextAs(ID2D1DeviceContext* d2d, const Font& f, std::wstring_view text, D2D1_RECT_F rect, ID2D1Brush* brush,
                    bool ellipsis, bool raw);
    struct Glyph {
        UINT16 index = 0;
        float advance = 0;                    // в долях кегля
        float inkLeft = 0, inkRight = 0;      // от начала глифа, доли кегля
        float inkTop = 0, inkBottom = 0;      // от базовой линии вверх (+), доли кегля
        bool ok = false;
    };
    IDWriteFontFace* symbolFace(DWRITE_FONT_WEIGHT weight);
    const Glyph& glyph(UINT32 code, DWRITE_FONT_WEIGHT weight);
    std::wstring family(float sizePt) const;
    void applyRendering();
    static float variableWeight(DWRITE_FONT_WEIGHT w);

    Device* dev_ = nullptr;
    const Config* cfg_ = nullptr;
    std::wstring textFamily_, displayFamily_, symbolFamily_, variableFamily_;
    bool variable_ = false;
    std::unordered_map<std::string, UINT32> symbols_;
    bool symbolsOk_ = false;
    std::unordered_map<int, ComPtr<IDWriteFontFace>> faces_;       // по толщине
    std::unordered_map<uint64_t, Glyph> glyphs_;                    // (толщина << 32) | код
    std::unordered_map<uint64_t, ComPtr<IDWriteTextFormat>> formats_;
};

Design& design();

} // namespace tahoe
