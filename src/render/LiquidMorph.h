#pragma once
#include "common.h"
#include "render/GlassRenderer.h"
#include <algorithm>
#include <cmath>

namespace tahoe {

// «Жидкое» перетекание стекла из кнопки в окошко и обратно [≈ аватар Telegram у Dynamic Island — видео пользователя
// 04.11 21:27; капли Liquid Glass]. Кнопка — круг или горизонтальная капсула, окошко — любой прямоугольник со своим углом,
// в любой стороне от кнопки. По прогрессу пружины p (0 — капля внутри кнопки, 1 — раскрыто; перелёт пружины — чуть
// больше раскрытого) даёт нынешнюю форму окошка, саму кнопку как «каплю», слитую с ним перемычкой, и как показывать
// содержимое. Всё — в долях размеров кнопки, окошка и пути между ними: одинаково у маленькой кнопки и большого окошка.
// Рисует вызывающий: стекло окошка вместе с кнопкой — одна фигура (glassShape с каплей source), содержимое — раскрытое,
// сжатое в r (scale) и проявляющееся (content)
struct LiquidMorphParams {
    float seed = 0.6f;                             // капля — круг такой доли меньшей стороны кнопки
    float stretch = 0.35f;                         // открывается: сторона вдоль пути опережает поперечную (0 — вместе)
    float closeDrop = 0.35f;                       // закрывается: к этой доле пружины окошко уже собралось в каплю
    float neck = 0.6f;                             // ширина перемычки с кнопкой — доля меньшей стороны кнопки
    float neckFrom = 0.25f, neckTo = 0.65f;        // перемычка полная, пока окошко выросло меньше neckFrom, и рвётся к
                                                   // neckTo (доли роста): сливается капля, а не широкое окошко
    float contentFrom = 0.55f, contentTo = 0.95f;  // между этими p проявляется содержимое
};

struct LiquidMorph {
    RectF r;                 // окошко сейчас
    float radius = 0;        // его угол
    GlassShape::Blob source; // кнопка — капсула, слитая с окошком (k — ширина перемычки; 0 — оторвалось)
    float scale = 1;         // содержимое: раскрытое окошко, сжатое в нынешнее (середина target → середина r)
    float content = 0;       // проявление содержимого 0…1 (прозрачность и размытие — 1 − content)

    // opening — 1, пока окошко открывается, 0 — закрывается (плавно между ними — своей пружиной: перемена хода посреди
    // движения не дёргает форму; на концах пути обе траектории совпадают)
    static LiquidMorph at(const RectF& source, const RectF& target, float targetRadius, float p, const LiquidMorphParams& m, float opening = 1) {
        auto lerp = [](float a, float b, float x) { return a + (b - a) * x; };
        auto smooth = [](float a, float b, float x) {
            const float t = std::clamp((x - a) / std::max(b - a, 1e-4f), 0.0f, 1.0f);
            return t * t * (3 - 2 * t);
        };
        auto mix = [&](const RectF& a, const RectF& b, float x) {
            return RectF{lerp(a.x, b.x, x), lerp(a.y, b.y, x), lerp(a.w, b.w, x), lerp(a.h, b.h, x)};
        };
        // Капля — круг в середине кнопки, меньше неё (seed): первые и последние проценты пружины идут внутри кнопки, под
        // ней не висит недотянутая капля. Вертикальная капсула — кругом по ширине: в шейдере капли растягиваются только по
        // горизонтали
        const float m0 = std::min(source.w, source.h), d0 = m0 * m.seed;
        const RectF drop{source.cx() - d0 * 0.5f, source.cy() - d0 * 0.5f, d0, d0};
        // Открывается: капля тянется вдоль пути (эта сторона растёт первой), потом расплывается в окошко
        const float dx = std::abs(target.cx() - source.cx()), dy = std::abs(target.cy() - source.cy());
        const float along = dx + dy > 0.5f ? (dy - dx) / (dx + dy) : 0.0f; // +1 — путь вертикальный, −1 — горизонтальный
        const float lead = 2 * m.stretch * p * (1 - p) * along;
        const float hT = p + lead, wT = p - lead;
        const RectF opened{lerp(drop.x, target.x, wT), lerp(drop.y, target.y, hT), lerp(drop.w, target.w, wT), lerp(drop.h, target.h, hT)};
        // Закрывается [≈ аватар Telegram уходит в остров]: окошко собирается в круглую каплю, продолжая путь к кнопке
        // (середина — прямо по пути), и каплю втягивает в кнопку по перемычке. Обратный ход открытия выглядел открытием
        // задом наперёд («столбик»), сжатие сразу в кнопку — без перетекания. Размер — t²(2 − t): сразу вслед за пружиной и
        // плавно к капле
        const float t = std::clamp((p - m.closeDrop) / std::max(1 - m.closeDrop, 1e-4f), 0.0f, 1.0f);
        const float sz = t * t * (2 - t);
        const float cx = lerp(drop.cx(), target.cx(), p), cy = lerp(drop.cy(), target.cy(), p);
        const float w = lerp(d0, target.w, sz), h = lerp(d0, target.h, sz);
        const RectF closed{cx - w * 0.5f, cy - h * 0.5f, w, h};
        LiquidMorph s;
        s.r = mix(closed, opened, std::clamp(opening, 0.0f, 1.0f));
        // Насколько окошко выросло из капли (0 — капля, 1 — окошко): угол и перемычка — по нему
        const float grow = std::clamp(std::min((s.r.w - d0) / std::max(target.w - d0, 1.0f), (s.r.h - d0) / std::max(target.h - d0, 1.0f)), 0.0f, 1.0f);
        s.radius = std::min(lerp(d0 * 0.5f, targetRadius, grow), 0.5f * std::min(s.r.w, s.r.h));
        s.scale = std::clamp(std::min(s.r.w / target.w, s.r.h / target.h), 0.0f, 1.2f);
        s.content = smooth(m.contentFrom, m.contentTo, p);
        // Перемычка — только в сторону окошка и по мере того, как капля выходит из кнопки (пока она внутри, края совпадают,
        // и сглаженный минимум раздувал бы кнопку — она на миг становилась больше себя); сильная у капли, рвётся, пока
        // окошко растёт (широкий край окошка у кнопки слипался бы с ней по всей ширине — «лепёшка»)
        const float len = std::max(1e-3f, std::hypot(target.cx() - source.cx(), target.cy() - source.cy()));
        const float nx = (target.cx() - source.cx()) / len, ny = (target.cy() - source.cy()) / len;
        auto reach = [&](const RectF& q) { // насколько форма выходит от середины кнопки в сторону окошка
            return (q.cx() - source.cx()) * nx + (q.cy() - source.cy()) * ny + std::abs(nx) * q.w * 0.5f + std::abs(ny) * q.h * 0.5f;
        };
        const float out = reach(s.r) - reach(source);
        const float neck = smooth(0.0f, m0 * 0.5f, out) * (1.0f - smooth(m.neckFrom, m.neckTo, grow));
        s.source = GlassShape::Blob{source.cx(), source.cy(), m0 * 0.5f, m.neck * m0 * neck, std::max(0.0f, (source.w - source.h) * 0.5f)};
        s.source.nx = nx;
        s.source.ny = ny;
        s.source.soft = m0 * 0.25f;
        return s;
    }
};

} // namespace tahoe
