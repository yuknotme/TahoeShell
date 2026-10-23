#include "settings/PrefsTheme.h"

namespace tahoe {

namespace {

void readColor(const Json& j, Color& c) {
    if (!j.isArray() || j.items().size() < 3) return;
    const auto& a = j.items();
    c = Color{(float)a[0].num(), (float)a[1].num(), (float)a[2].num(), a.size() > 3 ? (float)a[3].num() : 1.0f};
}

void readColors(const Json& j, PrefsColors& c) {
    if (!j.isObject()) return;
#define PREFS_READ_COLOR(name) readColor(j[#name], c.name);
    PREFS_COLOR_FIELDS(PREFS_READ_COLOR)
#undef PREFS_READ_COLOR
}

} // namespace

PrefsTheme::PrefsTheme() {
    // Значения по умолчанию — те же, что в theme.json → prefs.light / prefs.dark
    PrefsColors& l = light;
    l.windowBackground = {1, 1, 1, 1};
    l.windowRimColor = {0, 0, 0, 0.22f};
    l.windowRimTop = {1, 1, 1, 0.35f};
    l.windowTint = {0, 0, 0, 0};
    l.windowGlass = {1, 1, 1, 1};
    l.groupBackground = {0, 0, 0, 0.035f};
    l.groupSeparator = {0, 0, 0, 0.053f};
    l.label = {0, 0, 0, 0.85f};
    l.secondaryLabel = {0, 0, 0, 0.5f};
    l.tertiaryLabel = {0, 0, 0, 0.25f};
    l.sidebarText = {0, 0, 0, 1.0f}; // [M] s3: на стекле панели текст плотнее, чем в колонке
    l.sidebarSecondary = {0, 0, 0, 0.56f};
    l.sidebarSelection = {0.04f, 0.40f, 0.88f, 1};
    l.sidebarSelectionText = {1, 1, 1, 1};
    l.sidebarInactiveSelection = {0.859f, 0.859f, 0.859f, 1}; // [M] серая плашка 219, непрозрачная
    l.controlInactive = {0, 0, 0, 0.14f};             // [M] окно не в фокусе: включённое — серое
    l.wallSelectionFocus = {0.039f, 0.431f, 0.882f, 1};
    l.searchFill = {0, 0, 0, 0.075f};
    l.searchText = {0, 0, 0, 0.45f};
    l.sidebarRim = {1, 1, 1, 0.45f}; // [M] у Mac кромка прибавляет ~7 к любому фону — среднее по высоте
    l.columnRim = {1, 1, 1, 0.5f};
    l.navFill = {1, 1, 1, 1};
    l.navRim = {0, 0, 0, 0};
    l.navHover = {0, 0, 0, 0.06f};
    l.navPress = {0, 0, 0, 0.12f};
    l.navChevron = {0, 0, 0, 0.74f};
    l.navChevronOff = {0, 0, 0, 0.25f};
    l.navSeparator = {0, 0, 0, 0.055f};
    l.sidebarTextInactive = {0, 0, 0, 0.30f}; // [M] окно не в фокусе: все подписи боковой панели — одного бледного цвета
    l.badgeInactive = {0, 0, 0, 0.04f};
    l.navFillInactive = {0, 0, 0, 0.03f};
    l.navChevronInactive = {0, 0, 0, 0.30f};
    l.navChevronOffInactive = {0, 0, 0, 0.10f};
    l.toolbarTitle = {0, 0, 0, 0.70f}; // [M] заголовок панели инструментов светлее подписей содержимого
    l.toolbarTitleInactive = {0, 0, 0, 0.255f};
    l.button = {0, 0, 0, 0.086f};
    l.buttonPressed = {0, 0, 0, 0.17f};
    l.buttonText = {0, 0, 0, 0.85f};
    l.buttonDefault = {0.024f, 0.467f, 0.957f, 1};
    l.buttonDefaultText = {1, 1, 1, 1};
    l.popupCircle = {0, 0, 0, 0.08f};
    l.popupGlyph = {0, 0, 0, 0.85f};
    l.switchOff = {0, 0, 0, 0.12f};
    l.switchOn = {0.024f, 0.467f, 0.957f, 1};
    l.switchKnob = {1, 1, 1, 1};
    l.switchKnobShadow = {0, 0, 0, 0.14f};
    l.sliderTrack = {0, 0, 0, 0.10f};
    l.sliderFill = {0.024f, 0.467f, 0.957f, 1};
    l.sliderKnob = {1, 1, 1, 1};
    l.sliderKnobShadow = {0, 0, 0, 0.075f};
    l.sliderTick = {0, 0, 0, 0.25f};
    l.checkOff = {0, 0, 0, 0.11f};
    l.checkOn = {0.024f, 0.467f, 0.957f, 1};
    l.checkMark = {1, 1, 1, 1};
    l.link = {0.05f, 0.38f, 0.85f, 1};
    l.scrollKnob = {0, 0, 0, 0.50f}; // [M] полупрозрачный: сквозь него видно содержимое
    l.scrollTrack = {0, 0, 0, 0.047f};
    l.sheetBackground = {1, 1, 1, 1};
    l.sheetVeil = {0.67f, 0.67f, 0.67f, 0.667f}; // [M] s2: белое 255 → 199, группа 246 → 196
    l.listSelection = {0, 0, 0, 0.075f};
    l.listHeader = {0, 0, 0, 0.5f};
    l.segmentFill = {0, 0, 0, 0.085f};
    l.segmentSelected = {0.024f, 0.467f, 0.957f, 1};
    l.segmentSelectedText = {1, 1, 1, 1};
    l.badge = {1, 0.23f, 0.19f, 1};
    l.badgeText = {1, 1, 1, 1};
    l.statusOn = {0.2f, 0.78f, 0.35f, 1};
    l.statusOff = {0.988f, 0.231f, 0.243f, 1}; // [M] s2: «● Сеть Wi-Fi выключена» 252/59/62
    l.statusWarn = {1, 0.8f, 0, 1};
    l.trafficInactive = {0, 0, 0, 0.146f};    // [M] c-00.23.36: 211 на 247
    l.trafficInactiveRim = {0, 0, 0, 0.162f}; // край 207
    l.focusRing = {0.024f, 0.467f, 0.957f, 0.5f};
    l.chevron = {0, 0, 0, 0.3f};
    l.fieldFill = {1, 1, 1, 1};
    l.fieldBorder = {0, 0, 0, 0.12f};
    l.avatarTop = {0.66f, 0.67f, 0.70f, 1};
    l.avatarBottom = {0.53f, 0.54f, 0.57f, 1};
    l.avatarText = {1, 1, 1, 1};
    l.listBackground = {0, 0, 0, 0.037f};
    l.listLine = {0, 0, 0, 0.08f};      // [≈] как тёмное (светлой записи таблицы с «+ −» нет)
    l.listButton = {0, 0, 0, 0.6f};
    l.listButtonOff = {0, 0, 0, 0.3f};
    l.listDivider = {0, 0, 0, 0.12f};
    l.heroSeparator = {0, 0, 0, 0.098f}; // [M] c-00.24.53: линия под шапкой 230 на 255
    l.wallSelection = {0.863f, 0.863f, 0.863f, 1}; // рамка выбранной картинки (фокус не в содержимом): 219, непрозрачная
    l.wallSelectionGap = {1, 1, 1, 0.75f}; // линия между рамкой и картинкой
    l.wallTileFill = {0, 0, 0, 0.047f};  // «Добавить фото…» 243
    l.wallAddGlyph = {0, 0, 0, 0.29f};  // значок в ней 172
    l.wallTileEdge = {0, 0, 0, 0.04f};  // кромка картинки: снаружи 245 на белом
    l.rowPressed = {0, 0, 0, 0.037f};   // [M] s3: нажатая строка-переход 237 на 246
    l.progressUsed = {0.59f, 0.59f, 0.6f, 1};  // [M] s3: полоса хранилища — занято 150
    l.progressFree = {0, 0, 0, 0.155f};        // свободно 208 на 246
    l.sheetSeparator = {0, 0, 0, 0.11f};       // [M] s2: линия над кнопками листа 227 на 255
    l.sheetRimOuter = {0, 0, 0, 0};
    l.windowOutline = {0, 0, 0, 0.146f}; // [M] 1 px снаружи окна — фон темнее на 15 %
    l.windowOutlineInactive = {0, 0, 0, 0.131f};
    l.sidebarSheetFade = {0, 0, 0, 0.65f}; // [M] s8: под листом пункты боковой панели бледнеют (текст 2 → 165)
    l.knobGlassFill = {1, 1, 1, 0.30f};    // [≈] стеклянная ручка ползунка в светлом
    l.knobGlassRimLight = {1, 1, 1, 0.90f};
    l.knobGlassRimSide = {1, 1, 1, 0.60f};
    l.knobGlassRimShade = {0, 0, 0, 0.16f};
    l.knobGlassGlow = {0, 0, 0, 0.05f};
    l.sliderFillPressed = {0.141f, 0.478f, 0.965f, 1};
    l.sheetRimInner = {0, 0, 0, 0};

    PrefsColors& d = dark;
    d = l;
    d.windowBackground = {0.161f, 0.161f, 0.161f, 1}; // sRGB: через профиль монитора — 45/45/45, как фон окна у Mac
    d.windowGlass = {0.1358f, 0.1358f, 0.1358f, 1};   // основа фона окна в цветах монитора (стекло не пересчитывается)
    d.windowRimColor = {1, 1, 1, 0.20f};
    d.windowRimTop = {1, 1, 1, 0.28f};
    d.windowTint = {0, 0, 0, 0.0993f}; // доля среднего цвета обоев под окном («Оттенять фон окон цветом обоев»)
    d.groupBackground = {1, 1, 1, 0.035f};
    d.groupSeparator = {1, 1, 1, 0.045f};
    d.label = {1, 1, 1, 0.85f};
    d.secondaryLabel = {1, 1, 1, 0.55f};
    d.tertiaryLabel = {1, 1, 1, 0.25f};
    d.sidebarText = {1, 1, 1, 0.95f};
    d.sidebarSecondary = {1, 1, 1, 0.60f};
    d.sidebarSelection = {0.075f, 0.36f, 0.81f, 1};
    d.sidebarInactiveSelection = {0.282f, 0.282f, 0.282f, 1}; // [M] серая плашка 72, непрозрачная
    d.controlInactive = {1, 1, 1, 0.14f};
    d.wallSelectionFocus = {0.051f, 0.40f, 0.82f, 1};
    d.searchFill = {1, 1, 1, 0.06f};
    d.searchText = {1, 1, 1, 0.45f};
    d.sidebarRim = {1, 1, 1, 0.165f};
    d.columnRim = {1, 1, 1, 0.06f};
    d.navFill = {0, 0, 0, 0.06f}; // [M] капсула темнее фона вокруг
    d.navRim = {1, 1, 1, 0.115f};
    d.navHover = {1, 1, 1, 0.08f};
    d.navPress = {1, 1, 1, 0.16f};
    d.navChevron = {1, 1, 1, 0.80f};
    d.navChevronOff = {1, 1, 1, 0.31f};
    d.navSeparator = {1, 1, 1, 0.12f};
    d.sidebarTextInactive = {1, 1, 1, 0.28f};
    d.badgeInactive = {1, 1, 1, 0.08f};
    d.navFillInactive = {0, 0, 0, 0.02f};
    d.navChevronInactive = {1, 1, 1, 0.49f};
    d.navChevronOffInactive = {1, 1, 1, 0.19f};
    d.toolbarTitle = {1, 1, 1, 0.90f};
    d.toolbarTitleInactive = {1, 1, 1, 0.32f};
    d.button = {1, 1, 1, 0.12f};
    d.buttonPressed = {1, 1, 1, 0.22f};
    d.buttonText = {1, 1, 1, 0.85f};
    d.buttonDefault = {0.118f, 0.475f, 0.965f, 1};
    d.popupCircle = {1, 1, 1, 0.10f};
    d.popupGlyph = {1, 1, 1, 0.75f};
    d.switchOff = {1, 1, 1, 0.15f};
    d.switchOn = {0.118f, 0.475f, 0.965f, 1};
    d.switchKnob = {1, 1, 1, 0.85f};
    d.switchKnobShadow = {0, 0, 0, 0.35f};
    d.sliderTrack = {1, 1, 1, 0.095f}; // [M] s8 #74, #462: полоса 55–57 на группе 37–38 (+18…20)
    d.sliderFill = {0.118f, 0.475f, 0.965f, 1};
    d.sliderKnob = {0.92f, 0.92f, 0.93f, 1};
    d.sliderKnobShadow = {0, 0, 0, 0.4f};
    d.sliderTick = {1, 1, 1, 0.25f};
    d.checkOff = {1, 1, 1, 0.15f};
    d.checkOn = {0.118f, 0.475f, 0.965f, 1};
    d.link = {0.35f, 0.62f, 1.0f, 1};
    d.scrollKnob = {1, 1, 1, 0.55f};
    d.scrollTrack = {1, 1, 1, 0.05f};
    d.sheetBackground = {0.122f, 0.129f, 0.137f, 1}; // [M] s8: 31/33/35
    d.sheetVeil = {0.048f, 0.048f, 0.048f, 0.43f}; // [M] s8: окно 31 → 23, группа 38 → 27
    d.listSelection = {1, 1, 1, 0.10f};
    d.listHeader = {1, 1, 1, 0.55f};
    d.segmentFill = {1, 1, 1, 0.10f};
    d.segmentSelected = {0.118f, 0.475f, 0.965f, 1};
    d.trafficInactive = {1, 1, 1, 0.19f};     // [M] c-00.23.18, 24.38: 85 на 45 (белый поверх боковой панели)
    d.trafficInactiveRim = {1, 1, 1, 0.215f}; // край 90
    d.focusRing = {0.118f, 0.475f, 0.965f, 0.5f};
    d.chevron = {1, 1, 1, 0.3f};
    d.fieldFill = {1, 1, 1, 0.06f};
    d.fieldBorder = {1, 1, 1, 0.12f};
    d.avatarTop = {0.55f, 0.56f, 0.59f, 1};
    d.avatarBottom = {0.42f, 0.43f, 0.46f, 1};
    d.listBackground = {1, 1, 1, 0.03f};
    d.listLine = {1, 1, 1, 0.08f};      // [M] s8 «Объекты входа»: линии под шапкой и над «+ −» 57 на 38
    d.listButton = {1, 1, 1, 0.6f};     // «+» 175 на 49
    d.listButtonOff = {1, 1, 1, 0.3f};  // «−» без выбора 115
    d.listDivider = {1, 1, 1, 0.12f};   // черта между ними 74
    d.heroSeparator = {1, 1, 1, 0.10f};  // [M] c-00.24.43: 66 на фоне 45
    d.wallSelection = {0.275f, 0.275f, 0.275f, 1}; // 72 и над фоном, и над картинкой
    d.wallSelectionGap = {0, 0, 0, 0.75f};
    d.wallTileFill = {1, 1, 1, 0.048f};  // 55 на фоне 45
    d.wallAddGlyph = {1, 1, 1, 0.23f};   // 87/91/95
    d.wallTileEdge = {1, 1, 1, 0.04f};   // снаружи 53 на фоне 45
    d.rowPressed = {1, 1, 1, 0.05f};
    d.progressUsed = {0.55f, 0.55f, 0.57f, 1};
    d.progressFree = {1, 1, 1, 0.14f};
    d.sheetSeparator = {1, 1, 1, 0.10f};
    d.sheetRimOuter = {0, 0, 0, 1};        // [M] s8: тёмный лист — чёрная линия снаружи
    d.windowOutline = {0, 0, 0, 0.95f};    // [M] s7, s8: тёмное окно — чёрная линия 1 px снаружи светлой кромки
    d.windowOutlineInactive = {0, 0, 0, 0.84f};
    d.sidebarSheetFade = {0, 0, 0, 0.6f};
    d.knobGlassFill = {1, 1, 1, 0.085f};   // [M] s8: стеклянная ручка ползунка
    d.knobGlassRimLight = {1, 1, 1, 0.16f};
    d.knobGlassRimSide = {1, 1, 1, 0.15f};
    d.knobGlassRimShade = {0, 0, 0, 0.05f};
    d.knobGlassGlow = {1, 1, 1, 0.05f};
    d.sliderFillPressed = {0.235f, 0.486f, 0.973f, 1};
    d.sheetRimInner = {1, 1, 1, 0.18f};    // и светлая 73 внутри
}

void PrefsTheme::read(const Json& j) {
    if (!j.isObject()) return;
#define PREFS_READ_FIELD(name, def) if (j[#name].isNumber()) name = (float)j[#name].num();
    PREFS_THEME_FIELDS(PREFS_READ_FIELD)
#undef PREFS_READ_FIELD
    readColors(j["light"], light);
    readColors(j["dark"], dark);
}

} // namespace tahoe
