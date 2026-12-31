#pragma once
#include "core/Json.h"
#include "settings/PrefsTheme.h"
#include "common.h"

namespace tahoe::finder {

// Числа Finder (docs/finder-app.md §10, описание — docs/motion-spec.md → «Finder»): theme.json → finder. Здесь — только
// значения по умолчанию, совпадающие с конфигом. Пометки в конфиге: [A] — набор Apple для Figma и справка Apple (прежний
// Finder, его docs/tahoe-reference.md), [≈] — подобрано до записей с Mac пользователя.
//
// Окно, светофор, «‹ ›», тень — тема каркаса (ui/AppWindow): числа «Системных настроек» (theme.json → prefs), поверх них —
// отличия Finder (theme.json → finder.frame, по умолчанию — applyFrameDefaults). Остальное — свои поля ниже (pt).
#define FINDER_THEME_FIELDS(X)                                                                                                \
    /* боковая панель (координаты — от её левого верхнего угла): раздел — заголовок 11 Bold, строки 32 */                   \
    X(sideListTop, 36) X(sideHeaderHeight, 17) X(sideHeaderX, 18) X(sideHeaderSize, 11) X(sideSectionGap, 15.5f)            \
    X(sideRowHeight, 32) X(sideRowInset, 10) X(sideRowRadius, 8) X(sideIconX, 29) X(sideIconSize, 13) X(sideTextX, 46)      \
    X(sideTextSize, 13) X(sideBottom, 12)                                                                                    \
    /* список: строки — от края боковой панели +9 до правого края −8; шапка 28 под панелью инструментов, строка 20 */        \
    X(listLeft, 9) X(listRight, 8) X(listHeaderHeight, 28) X(listHeaderTextSize, 11) X(listHeaderTextX, 8)                  \
    X(listFirstGap, 5) X(listRowHeight, 20) X(listRowRadius, 7) X(listIconX, 18) X(listIcon, 16) X(listTextX, 39)           \
    X(listTextSize, 13) X(listCellPad, 8) X(listBottomPad, 12) X(listSortChevron, 9) X(listSortChevronRight, 10)            \
    X(listDateWidth, 200) X(listSizeWidth, 80) X(listKindWidth, 140) X(listNameMin, 160) X(listSeparatorInset, 6)

// Время (motion.json → finder): сброс набора букв, с; перечитать папку после изменений в ней через, мс; сколько держать
// прежнюю папку на экране, пока читается новая, мс; записать открытые окна через столько после последнего изменения, мс;
// после скольких ненормальных завершений подряд с папкой её окно не открывать снова (docs/finder-app.md §12.1), и через
// сколько мс работы окна с показанной папкой её счёт снимается (ненормальный конец после этого — не её вина);
// перезапусков после сброса видеодрайвера без сторожа — не больше guardRestarts за guardWindow с, через deviceLostDelay с
#define FINDER_MOTION_FIELDS(X)                                                                                               \
    X(typeSelectReset, 1.0f) X(watchSettleMs, 200) X(keepOldMs, 250) X(stateSaveMs, 500) X(crashStrikes, 2) X(guardRestarts, 3) \
    X(guardWindow, 60) X(deviceLostDelay, 2) X(crashSettleMs, 5000)

#define FINDER_COLOR_FIELDS(X)                                                                                                \
    X(stripe) X(headerText) X(columnSeparator) X(secondaryText) X(selection) X(selectionInactive)              \
    X(selectionText) X(sideSelection) X(sideHeader) X(emptyText)

struct FinderColors {
#define FINDER_DECL_COLOR(name) Color name{0, 0, 0, 1};
    FINDER_COLOR_FIELDS(FINDER_DECL_COLOR)
#undef FINDER_DECL_COLOR
};

struct FinderTheme {
#define FINDER_DECL_FIELD(name, def) float name = def;
    FINDER_THEME_FIELDS(FINDER_DECL_FIELD)
    FINDER_MOTION_FIELDS(FINDER_DECL_FIELD)
#undef FINDER_DECL_FIELD
    FinderColors light, dark;
    PrefsTheme frame;   // тема каркаса окна: числа «Системных настроек» и поверх — finder.frame
    FinderTheme();
    // theme.json → prefs (уже прочитанная тема «Системных настроек»), theme.json → finder и motion.json → finder
    void read(const PrefsTheme& prefs, const Json& theme, const Json& motion);
    const FinderColors& colors(bool darkMode) const { return darkMode ? dark : light; }
};

// Отличия окна Finder от окна «Системных настроек» — те же числа, что в theme.json → finder.frame
void applyFrameDefaults(PrefsTheme& t);

} // namespace tahoe::finder
