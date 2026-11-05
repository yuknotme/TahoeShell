#pragma once
#include "common.h"
#include "render/GlassRenderer.h"
#include <algorithm>
#include <cmath>

namespace tahoe {

// «Жидкое» перетекание стекла из кнопки в окошко и обратно [≈ капли Liquid Glass]. Кнопка — круг или горизонтальная
// капсула, окошко — любой прямоугольник со своим углом, по любую сторону от кнопки. Окошко вытекает из-под кнопки: в первый
// миг оно — капля внутри кнопки у её края со стороны окошка (фигура — сама кнопка), дальше все его края идут к краям окошка
// одним ходом, дальний — чуть впереди (жидкость вытекает), и пока окошко рядом, оно слито с кнопкой перемычкой. Закрывается
// тем же путём назад — втягивается в кнопку по перемычке; смена хода посреди движения форму не дёргает.
// [M видео пользователя 05.11] Прежде капля шла отдельно и расплывалась в конце: у высокого меню вытягивалась «пробирка»
// шириной с кнопку, а закрываясь, окошко отрывалось от кнопки «пилюлей» и висело тёмной точкой на краю острова.
// Рисует вызывающий: стекло окошка вместе с кнопкой — одна фигура (glassShape с каплей source), содержимое — раскрытое,
// сжатое в r (scale) и проявляющееся (content)
struct LiquidMorphParams {
    float seed = 0.5f;                             // капля в начале: вдоль пути — такая доля стороны кнопки, поперёк — 0.8
    float lead = 0.2f;                             // дальний край опережает: его ход — 1 − (1 − p)^(1 + lead)
    float neck = 0.6f;                             // ширина перемычки с кнопкой — доля меньшей стороны кнопки
    float neckFrom = 0.8f, neckTo = 1.0f;          // перемычка рвётся между этими p (закрываясь — снова набирается)
    float contentFrom = 0.55f, contentTo = 0.95f;  // между этими p проявляется содержимое
};

struct LiquidMorph {
    RectF r;                 // окошко сейчас
    float radius = 0;        // его угол
    GlassShape::Blob source; // кнопка — капсула, слитая с окошком (k — ширина перемычки; 0 — оторвалось)
    float scale = 1;         // содержимое: раскрытое окошко, сжатое в нынешнее (середина target → середина r)
    float content = 0;       // проявление содержимого 0…1 (прозрачность и размытие — 1 − content)

    // p — прогресс пружины: 0 — в кнопке, 1 — раскрыто (перелёт пружины — чуть больше раскрытого)
    static LiquidMorph at(const RectF& source, const RectF& target, float targetRadius, float p, const LiquidMorphParams& m) {
        auto lerp = [](float a, float b, float x) { return a + (b - a) * x; };
        auto smooth = [](float a, float b, float x) {
            const float t = std::clamp((x - a) / std::max(b - a, 1e-4f), 0.0f, 1.0f);
            return t * t * (3 - 2 * t);
        };
        // Сторона, где окошко (по преобладающей оси), и капля — внутри кнопки у этого края
        const float dx = target.cx() - source.cx(), dy = target.cy() - source.cy();
        const bool vertical = std::abs(dy) >= std::abs(dx);
        const float sgn = (vertical ? dy : dx) >= 0 ? 1.0f : -1.0f;
        RectF seed;
        if (vertical) {
            const float w = source.w * 0.8f, h = source.h * m.seed;
            seed = RectF{source.cx() - w * 0.5f, sgn > 0 ? source.bottom() - h : source.y, w, h};
        } else {
            const float w = source.w * m.seed, h = source.h * 0.8f;
            seed = RectF{sgn > 0 ? source.right() - w : source.x, source.cy() - h * 0.5f, w, h};
        }
        // Края — одним ходом, дальний — впереди; перелёт пружины проходит как есть (окошко чуть больше и обратно)
        const float pc = std::clamp(p, 0.0f, 1.0f);
        const float ahead = 1 - std::pow(1 - pc, 1 + m.lead) + (p - pc);
        float l = lerp(seed.x, target.x, p), rr = lerp(seed.right(), target.right(), p);
        float t = lerp(seed.y, target.y, p), b = lerp(seed.bottom(), target.bottom(), p);
        if (vertical) (sgn > 0 ? b : t) = lerp(sgn > 0 ? seed.bottom() : seed.y, sgn > 0 ? target.bottom() : target.y, ahead);
        else (sgn > 0 ? rr : l) = lerp(sgn > 0 ? seed.right() : seed.x, sgn > 0 ? target.right() : target.x, ahead);
        LiquidMorph s;
        s.r = RectF{l, t, std::max(0.0f, rr - l), std::max(0.0f, b - t)};
        s.radius = std::min(lerp(0.5f * std::min(seed.w, seed.h), targetRadius, pc), 0.5f * std::min(s.r.w, s.r.h));
        s.scale = std::clamp(std::min(s.r.w / target.w, s.r.h / target.h), 0.0f, 1.2f);
        s.content = smooth(m.contentFrom, m.contentTo, p);
        // Перемычка — только в сторону окошка и когда фигура вышла за край кнопки (пока она внутри, края совпадают, и
        // сглаженный минимум раздувал бы кнопку — она на миг становилась больше себя); рвётся к концу раскрытия
        const float m0 = std::min(source.w, source.h);
        const float out = vertical ? (sgn > 0 ? s.r.bottom() - source.bottom() : source.y - s.r.y)
                                   : (sgn > 0 ? s.r.right() - source.right() : source.x - s.r.x);
        const float neck = smooth(0.0f, m0 * 0.5f, out) * (1.0f - smooth(m.neckFrom, m.neckTo, p));
        s.source = GlassShape::Blob{source.cx(), source.cy(), m0 * 0.5f, m.neck * m0 * neck, std::max(0.0f, (source.w - source.h) * 0.5f)};
        s.source.nx = vertical ? 0.0f : sgn;
        s.source.ny = vertical ? sgn : 0.0f;
        s.source.soft = m0 * 0.25f;
        return s;
    }
};

} // namespace tahoe
