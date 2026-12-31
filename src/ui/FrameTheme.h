#pragma once
#include "core/Json.h"
#include "common.h"

namespace tahoe {

// Каркас окон-приложений (ui/AppWindow) — общее для всех приложений Tahoe: элементы панели инструментов (группы-капсулы,
// сегменты переключателя вида, всплывающая кнопка, поле поиска справа), углы окна, за которые его тянут по двум осям.
// Свои числа приложения (размер окна, боковая панель, «‹ ›») — в его теме каркаса (theme.json → prefs у настроек).
// Числа — theme.json → frame (описание — docs/motion-spec.md → «Каркас окна-приложения»); здесь — только значения по
// умолчанию, совпадающие с конфигом. Пометки: [A] — набор Apple для Figma и справка Apple (docs/finder-app.md §10),
// [≈] — подобрано на глаз до записей с Mac
#define FRAME_THEME_FIELDS(X)                                                                                                 \
    /* края окна: угол, за который тянут сразу по двум осям (квадрат от угла окна), pt [≈] */                                 \
    X(resizeCorner, 16)                                                                                                       \
    /* панель инструментов: группа-капсула [A] h 36 r 18, поля внутри 2.75 (4 сегмента — 149.5), шаг элемента 36, */          \
    /* между группами 16, справа от последнего элемента 8 [≈ как «‹ ›» от боковой панели] */                                  \
    X(toolGroupHeight, 36) X(toolGroupPad, 2.75f) X(toolPitch, 36) X(toolGroupGap, 16) X(toolbarRight, 8)                     \
    /* подсветка элемента под курсором и выбранного сегмента [A] 30 × 28 → 32 × 28 по шагу 36 [≈], значок [≈ как «‹ ›»] */   \
    X(toolHighlightWidth, 32) X(toolHighlightHeight, 28) X(toolIcon, 16)                                                      \
    /* всплывающая кнопка [A] 50 с полями: значок и «⌄» — центры от левого края элемента */                                   \
    X(toolPopupWidth, 44) X(toolPopupIconX, 16) X(toolPopupChevronX, 33) X(toolPopupChevron, 9)                               \
    /* поиск справа на панели инструментов [A] 36 → 220: свёрнутый — круглая кнопка с лупой */                                \
    X(searchCollapsed, 36) X(searchExpanded, 220)                                                                             \
    /* поиска в боковой панели нет — список уходит под светофор: середина растворения, pt от верха панели [≈] */              \
    X(sideFadeNoSearch, 40)                                                                                                   \
    /* слои (Spec.layeredContent): правая полоса — левее полосы прокрутки на столько (сглаживание её края), pt [≈] */         \
    X(layerBandPad, 3)

// Цвета — свои для светлого и тёмного оформления (theme.json → frame.light / frame.dark). Остальное у элементов
// панели инструментов — цвета капсулы «‹ ›» темы каркаса (navFill, navHover, navPress, navChevron…)
#define FRAME_COLOR_FIELDS(X) X(toolSelected) X(toolSelectedInactive)

struct FrameColors {
#define FRAME_DECL_COLOR(name) Color name{0, 0, 0, 1};
    FRAME_COLOR_FIELDS(FRAME_DECL_COLOR)
#undef FRAME_DECL_COLOR
};

struct FrameTheme {
#define FRAME_DECL_FIELD(name, def) float name = def;
    FRAME_THEME_FIELDS(FRAME_DECL_FIELD)
#undef FRAME_DECL_FIELD
    FrameColors light, dark;
    FrameTheme();
    void read(const Json& j); // поверх значений по умолчанию (theme.json → frame)
};

} // namespace tahoe
