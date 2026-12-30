#pragma once
#include "common.h"
#include "render/GlassRenderer.h"
#include <algorithm>
#include <cmath>

namespace tahoe {

// «Жидкое» перетекание стекла из кнопки в окошко и обратно [≈ капли Liquid Glass, видео пользователя IMG_6219]. Кнопка — круг
// или горизонтальная капсула, окошко — любой прямоугольник со своим углом, по любую сторону от кнопки. Путь — три формы:
//   p = 0 — капля внутри кнопки у её края со стороны окошка (фигура — сама кнопка);
//   p = dropAt — капля: круглая, шире перемычки, висит под кнопкой на перемычке (как вода из крана);
//   p = 1 — окошко.
// Края, угол и «круглота» идут через эти формы монотонным кубическим сплайном (без остановок в узлах). Между каплей и
// окошком тело ещё скруглено (эллипс → прямоугольник), а перемычка с кнопкой широкая — окошко стекает в кнопку «колоколом».
// Раскрываясь, кнопка вспухает и выпускает каплю. Закрывается тем же путём назад; p < 0 — капля влилась, кнопка пружинит
// (чуть больше и обратно, равномерно). Смена хода посреди движения форму не дёргает.
// [M видео пользователя 05.11 11.09] Прежде окошко закрывалось уменьшающейся плашкой той же формы: «плашка чутка идёт в
// кнопку, потом становится просто меньше, а должна сжиматься — форма меняться, как вода».
// Рисует вызывающий: стекло окошка вместе с кнопкой — одна фигура (glassShape с каплей source и ellipse), содержимое —
// раскрытое, сжатое в r (scale) и проявляющееся (content)
struct LiquidMorphParams {
    float seed = 0.5f;                             // капля в начале: вдоль пути — такая доля стороны кнопки, поперёк — 0.8
    float drop = 1.6f;                             // капля на полпути: ширина — во столько раз больше меньшей стороны кнопки
    float dropTall = 0.92f;                        // её длина вдоль пути — доля ширины
    float dropGap = 0.12f;                         // висит так далеко от кнопки (доля меньшей стороны) — на перемычке
    float dropAt = 0.4f;                           // при каком p окошко — капля
    float neck = 0.75f;                            // перемычка капли с кнопкой — доля меньшей стороны кнопки
    float neckReach = 1.6f;                        // в начале закрытия (p = 0.85) перемычка дотягивается: столько зазоров окошка
    float gulp = 0.16f;                            // раскрываясь, кнопка вспухает: на такую долю меньшей стороны
    float gulpTo = 0.25f;                          // ... пока p < gulpTo (сильнее всего — на середине)
    float bounce = 0.9f;                           // капля влилась (p < 0): кнопка больше на bounce·(−p)
    float contentFrom = 0.55f, contentTo = 0.95f;  // между этими p проявляется содержимое
};

struct LiquidMorph {
    RectF r;                 // тело окошка сейчас
    float radius = 0;        // его угол
    float ellipse = 0;       // насколько тело — эллипс в r, а не прямоугольник со скруглёнными углами (0…1)
    GlassShape::Blob source; // кнопка — капсула, слитая с телом (k — ширина перемычки; 0 — оторвалось)
    float scale = 1;         // содержимое: раскрытое окошко, сжатое в нынешнее (середина target → середина r)
    float content = 0;       // проявление содержимого 0…1 (прозрачность и размытие — 1 − content)

    // Монотонная кубическая интерполяция по узлам (Фрич — Карлсон): проходит через узлы без перелёта и без остановок
    template <size_t N>
    static float spline(const float (&xs)[N], const float (&ys)[N], float x) {
        x = std::clamp(x, xs[0], xs[N - 1]);
        float d[N - 1], s[N];
        for (size_t i = 0; i + 1 < N; ++i) d[i] = (ys[i + 1] - ys[i]) / std::max(xs[i + 1] - xs[i], 1e-5f);
        s[0] = d[0];
        s[N - 1] = d[N - 2];
        for (size_t i = 1; i + 1 < N; ++i) s[i] = d[i - 1] * d[i] <= 0 ? 0.0f : 2.0f / (1.0f / d[i - 1] + 1.0f / d[i]);
        size_t i = 0;
        while (i + 2 < N && x > xs[i + 1]) ++i;
        const float h = std::max(xs[i + 1] - xs[i], 1e-5f), t = (x - xs[i]) / h;
        const float t2 = t * t, t3 = t2 * t;
        return (2 * t3 - 3 * t2 + 1) * ys[i] + (t3 - 2 * t2 + t) * h * s[i] + (-2 * t3 + 3 * t2) * ys[i + 1] + (t3 - t2) * h * s[i + 1];
    }

    // p — прогресс: 0 — в кнопке, 1 — раскрыто, меньше 0 — влилось, кнопка пружинит. puff — доля «вспухания» раскрытия
    // (закрываясь — гаснет: втягиваясь, капля кнопку не раздувает)
    static LiquidMorph at(const RectF& source, const RectF& target, float targetRadius, float p, const LiquidMorphParams& m,
                          float puff = 1) {
        constexpr float piMorph = 3.14159265f;
        auto smooth = [](float a, float b, float x) {
            const float t = std::clamp((x - a) / std::max(b - a, 1e-4f), 0.0f, 1.0f);
            return t * t * (3 - 2 * t);
        };
        const float swell = 1 + m.bounce * std::max(0.0f, -p);
        p = std::clamp(p, 0.0f, 1.0f);
        // Сторона, где окошко (по преобладающей оси). Дальше — вдоль пути (u, от края кнопки к окошку) и поперёк (v)
        const float dx = target.cx() - source.cx(), dy = target.cy() - source.cy();
        const bool vertical = std::abs(dy) >= std::abs(dx);
        const float sgn = (vertical ? dy : dx) >= 0 ? 1.0f : -1.0f;
        const float edge = vertical ? (sgn > 0 ? source.bottom() : source.y) : (sgn > 0 ? source.right() : source.x);
        const float srcLen = vertical ? source.h : source.w, srcCross = vertical ? source.w : source.h;
        const float srcMid = vertical ? source.cx() : source.cy();
        const float tNear = vertical ? (sgn > 0 ? target.y - edge : edge - target.bottom()) : (sgn > 0 ? target.x - edge : edge - target.right());
        const float tLen = vertical ? target.h : target.w, tCross = vertical ? target.w : target.h;
        const float tMid = vertical ? target.cx() : target.cy();
        const float m0 = std::min(source.w, source.h);
        // Три формы: зерно в кнопке, капля на перемычке, окошко
        const float seedLen = srcLen * m.seed, seedCross = srcCross * 0.8f;
        const float dropCross = std::min(m.drop * m0, tCross), dropLen = std::min(m.dropTall * dropCross, tLen);
        const float dropNear = m.dropGap * m0;
        const float pm = std::clamp(m.dropAt, 0.1f, 0.8f);
        const float xs[3] = {0.0f, pm, 1.0f};
        // Ближний край в начале закрытия подтягивается к кнопке (перемычка не перепрыгивает зазор, а смыкается), раскрываясь —
        // окошко отрывается от кнопки в конце
        const float pullAt = std::max(pm + 0.1f, 0.82f);
        const float nearU = spline({0.0f, pm, pullAt, 1.0f}, {-seedLen, dropNear, std::min(dropNear, 0.2f * tNear), tNear}, p);
        const float farU = spline(xs, {0.0f, dropNear + dropLen, tNear + tLen}, p);
        const float cross = spline(xs, {seedCross, dropCross, tCross}, p);
        const float mid = spline(xs, {srcMid, srcMid, tMid}, p);
        const float len = std::max(0.0f, farU - nearU), wide = std::max(0.0f, cross);
        LiquidMorph s;
        if (vertical) {
            const float y0 = sgn > 0 ? edge + nearU : edge - farU;
            s.r = RectF{mid - wide * 0.5f, y0, wide, len};
        } else {
            const float x0 = sgn > 0 ? edge + nearU : edge - farU;
            s.r = RectF{x0, mid - wide * 0.5f, len, wide};
        }
        const float half = 0.5f * std::min(s.r.w, s.r.h);
        s.radius = std::min(spline(xs, {0.5f * std::min(seedLen, seedCross), 0.5f * std::min(dropLen, dropCross), targetRadius}, p), half);
        s.ellipse = std::clamp(spline(xs, {0.6f, 1.0f, 0.0f}, p), 0.0f, 1.0f);
        s.scale = std::clamp(std::min(s.r.w / target.w, s.r.h / target.h), 0.0f, 1.2f);
        s.content = smooth(m.contentFrom, m.contentTo, p);
        // Перемычка — только в сторону окошка и когда тело вышло за край кнопки (пока оно внутри, края совпадают, и сглаженный
        // минимум раздувал бы кнопку). Шире всего у капли; в начале закрытия дотягивается до окошка через зазор, раскрываясь —
        // рвётся к концу
        const float neckPs[4] = {0.0f, pm, 0.85f, 1.0f};
        const float k = std::max(0.0f, spline(neckPs, {0.0f, m.neck * m0, m.neckReach * std::max(tNear, 0.0f), 0.0f}, p)) *
                        smooth(0.0f, m0 * 0.4f, farU);
        // Раскрываясь, кнопка вспухает к капле и отпускает её; влилось — пружинит вся, от середины (не сползая к окошку)
        const float gulp = m.gulpTo > 0 ? puff * m.gulp * m0 * std::sin(piMorph * std::clamp(p / m.gulpTo, 0.0f, 1.0f)) : 0.0f;
        const float nx = vertical ? 0.0f : sgn, ny = vertical ? sgn : 0.0f;
        s.source = GlassShape::Blob{source.cx() + nx * gulp * 0.5f, source.cy() + ny * gulp * 0.5f, (m0 * 0.5f + gulp) * swell, k,
                                    std::max(0.0f, (source.w - source.h) * 0.5f) * swell};
        s.source.nx = nx;
        s.source.ny = ny;
        s.source.soft = m0 * 0.25f;
        return s;
    }
};

} // namespace tahoe
