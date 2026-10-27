#pragma once
#include "core/Config.h"
#include "render/Device.h"
#include "ui/Controls.h"

namespace tahoe {

class MediaService;

// Содержимое модулей Пункта управления — символы, подписи, ползунки, «Исполняется», батарея — в любом из размеров
// (круг 1×1, плитка 2×1, квадрат 2×2, полоса 4×1). Одно на Пункт управления, галерею «Изменить элементы управления»
// и модуль «в руке» при перетаскивании, чтобы элемент выглядел везде одинаково. Стекло под модулем рисует владелец.
// Все размеры — px (pt × scale), прямоугольник модуля — в координатах цели D2D.
class ControlPainter {
public:
    struct Env {
        Device* dev = nullptr;
        const Config* cfg = nullptr;
        const Controls* controls = nullptr;
        ID2D1Bitmap* artwork = nullptr;   // обложка «Исполняется»
    };
    // Что нужно знать о модуле, кроме id и размера: плавные состояния (0..1) и ручка ползунка
    struct View {
        ControlId id = ControlId::None;
        ControlSize size = ControlSize::Small;
        float on = 0;          // включённость: круг наливается белым, символ перекрашивается
        float hover = 0;       // под курсором: проявляется «›»
        bool knob = false;     // ручка ползунка видна (курсор над модулем или его тянут)
        float knobGlass = 0;   // ручка зажата: таблетка → стеклянный прямоугольник
        float value = -1;      // ≥ 0 — где ручка, пока её держат (а не значение системы; ui/Slider.h)
        float endK = 0;        // подскок значка на конце ползунка
        int endSide = 0;       // −1 левый, +1 правый
    };

    ControlPainter(ID2D1DeviceContext* d2d, ID2D1SolidColorBrush* brush, const Env& env, float scale, bool lightText);

    // Содержимое модуля в прямоугольнике r; alpha — прозрачность, s — масштаб анимации (появление, нажатие)
    void module(const View& v, RectF r, float alpha, float s = 1.0f);

    // add — «светится» поверх стекла (plus-lighter: цвет прибавляется к стеклу)
    void symbol(const char* name, float cx, float cy, float sizePx, D2D1_COLOR_F c, DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_SEMI_BOLD,
                bool add = false);
    void bluetoothRune(float cx, float cy, float sizePx, D2D1_COLOR_F c);
    // Строка по базовой линии (px), обрезка многоточием по ширине; raw — имя сети, устройства (без перевода, core/Lang.h)
    void textAt(const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, float x, float baseline, float maxW, D2D1_COLOR_F c,
                float animScale, bool add = false, bool raw = false);
    // Полоса ползунка: knob — ручка под курсором (0..1), glass — доля «стеклянной» зажатой ручки
    void sliderTrack(float x0, float x1, float y, float th, float v, bool enabled, float a, float knob = 0, float knobW = 0,
                     float knobH = 0, float glass = 0);
    // Значение ползунка «Дисплей» или «Звук» (0..1)
    float sliderValue(ControlId id) const;
    // Разбить название на строки по ширине (по словам). hyphenate — слово длиннее строки переносится по слогам
    // («Заблоки-ровать»), как названия плиток в Tahoe; иначе длинное слово остаётся целым
    std::vector<std::wstring> wrap(const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, float maxW, float animScale, int maxLines,
                                   bool hyphenate = false) const;

    const VibrantColors& colors() const { return V_; }
    float pt(float v) const { return v * scale_; }

private:
    void circle(const View& v, const ControlInfo& info, RectF r, float a, float s);
    void tile(const View& v, const ControlInfo& info, RectF r, float a, float s);
    void square(const View& v, const ControlInfo& info, RectF r, float a, float s);
    void slider(const View& v, RectF r, float a, float s);
    void compactSlider(const View& v, RectF r, float a, float s);
    void nowPlaying(RectF r, float a, float s);
    void battery(const View& v, RectF r, float a, float s);
    void stats(const View& v, RectF r, float a, float s);
    // Кольцо загрузки: полупрозрачная дорожка и дуга от верха по часовой стрелке на долю v (< 0 — только дорожка)
    void ring(float cx, float cy, float d, float w, float v, float a);
    D2D1_COLOR_F accentFor(ControlId id, float a) const;

    ID2D1DeviceContext* d2d_;
    ID2D1SolidColorBrush* brush_;
    Env env_;
    float scale_;
    VibrantColors V_;
};

} // namespace tahoe
