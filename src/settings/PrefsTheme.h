#pragma once
#include "core/Json.h"
#include "common.h"

namespace tahoe {

// Приложение «Системные настройки» — размеры (pt от левого верхнего угла окна, если не сказано иное) и цвета.
// Числа — theme.json → prefs (с описанием в docs/motion-spec.md и docs/tahoe-reference.md → «Системные настройки —
// Mac пользователя [M]»); здесь — только значения по умолчанию, совпадающие с конфигом.
#define PREFS_THEME_FIELDS(X)                                                                                                 \
    /* окно */                                                                                                               \
    X(windowWidth, 845) X(windowHeight, 676) X(windowMinHeight, 420) X(windowRadius, 32.5f) X(windowRim, 1) X(windowRimInactive, 0.9f)                 \
    X(shadowRadius, 50) X(shadowOpacity, 0.40f) X(shadowOpacityDark, 0.68f) X(shadowOffsetY, 14) X(shadowInactiveRadius, 30)                             \
    X(shadowInactiveOpacity, 0.25f) X(shadowInactiveOpacityDark, 0.44f) X(shadowInactiveOffsetY, 6) X(resizeBorder, 6) X(windowTintOn, 1) X(windowMinWidth, 680) X(zoomInset, 12)                        \
    /* боковая панель: плавающее стекло */                                                                                    \
    X(sidebarInset, 8) X(sidebarWidth, 252) X(sidebarRadius, 22)                                                              \
    X(trafficSize, 14.25f) X(trafficPitch, 23) X(trafficX, 18) X(trafficY, 18)                                                    \
    X(searchTop, 53) X(searchHeight, 28) X(searchInset, 10) X(searchIconX, 15) X(searchTextX, 29) X(searchIcon, 13) X(searchIconDy, 1) X(accountSubDy, 2)         \
    X(searchFocusRing, 3.5f) X(listTop, 88) X(listFade, 22) X(itemHeight, 32) X(itemInset, 10) X(itemRadius, 10.25f)           \
    X(itemIcon, 20) X(itemIconX, 17) X(itemTextX, 43) X(itemTextSize, 13) X(itemGroupGap, 13) X(itemLine, 16)               \
    X(accountHeight, 48) X(accountAvatar, 38) X(accountTextX, 62) X(accountNameSize, 13) X(accountSubSize, 11)              \
    X(accountGap, 13) X(suggestionHeight, 45) X(badgeSize, 17) X(badgeTextSize, 11) X(inactiveIconAlpha, 0.5f) X(scrollbarWidth, 11) X(scrollbarInset, 3) \
    X(scrollbarMinKnob, 28) X(scrollbarThin, 7) X(sidebarScrollbarTop, 93) X(sidebarScrollbarBottom, 12) X(heroScrollbarGap, 4) \
    /* панель инструментов */                                                                                                \
    X(navX, 8) X(navY, 8) X(navWidth, 73) X(navHeight, 36) X(navChevron, 16) X(navBackX, 18.25f) X(navForwardX, 54.25f)     \
    X(navSeparatorInset, 8) X(navShadowRadius, 40) X(navShadowOpacity, 0.0475f) X(navShadowOpacityDark, 0.026f)         \
    X(navShadowOffsetY, 8) X(navShadowSpread, 7.5f)                                                                       \
    X(titleX, 12) X(titleSize, 15) X(subtitleSize, 11) X(toolbarHeight, 52) X(edgeBlur, 1.5) X(edgeCenter, 0) X(edgeScale, 5) X(edgeBlurLight, 1.5) X(edgeCenterLight, -4) X(edgeScaleLight, 7) X(sideEdgeBlur, 8) X(columnFadeOffset, 5.5) X(columnFadeSigma, 14) X(columnFollowsWindow, 1)                   \
    /* содержимое */                                                                                                         \
    X(contentLeft, 280) X(contentRight, 20) X(contentTop, 52) X(contentBottom, 20) X(groupRadius, 15.5f) X(groupGap, 10)        \
    X(sectionGap, 40) X(sectionTitleSize, 13) X(sectionToGroup, 10) X(sectionLine, 16) X(rowHeight, 36) X(rowPadV, 10)      \
    X(popupRowHeight, 37) X(iconRowHeight, 44) X(rowInset, 10) X(rowIcon, 22) X(rowIconX, 21) X(rowTextX, 42)               \
    X(textSize, 13) X(descSize, 11) X(descLine, 14) X(descGap, 2) X(separatorInset, 10) X(chevronRight, 12.5f)              \
    X(chevronSize, 12) X(controlGap, 12) X(valueGap, 8)                                                                       \
    /* шапка панели (Основные, Wi-Fi…) */                                                                                    \
    X(headerIcon, 52) X(headerIconTop, 24) X(headerTitleSize, 22) X(headerTitleWeight, 900) X(headerTitleTracking, -0.4f)       \
    X(headerTitleLine, 24) X(headerTitleGap, 11)              \
    X(headerDescGap, -1) X(headerDescSize, 13) X(headerDescLine, 17) X(headerDescInset, 30) X(headerPadBottom, 20)        \
    X(headerRowIcon, 27) X(headerRowIconX, 25)                                                                                \
    /* значки разделов: градиент подложки, монограмма аватара */                                                             \
    X(iconTopLight, 0.27f) X(iconBottomDark, 0) X(iconBottomAt, 0.75f) X(iconLightBottomDark, 0.07f) X(iconLightRim, 0.12f)  \
    X(avatarTextScale, 0.42f)                         \
    /* растеризация текста в окне настроек */                                                                                 \
    X(textGamma, 1.8f) X(textContrast, 1.5f)                                                                                  \
    /* элементы управления */                                                                                                \
    X(switchWidth, 36) X(switchHeight, 16) X(switchKnobWidth, 21) X(switchKnobHeight, 13.5f) X(switchKnobInset, 1.25f)       \
    X(switchPressStretch, 0.12f) X(popupCircle, 20) X(popupGlyph, 11) X(popupTextGap, 12) X(popupRight, 13) X(buttonHeight, 24)                 \
    X(buttonPadH, 13) X(buttonRadius, 7) X(buttonTextSize, 13) X(helpSize, 24) X(helpGap, 10) X(footerTop, 20) X(footerGap, 10) X(switchIconRowHeight, 43) X(bigIconSize, 26) X(bigIconX, 25) X(headerRowIconTop, 2) X(checkRowInset, 14) X(checkRowIcon, 22) X(checkIconGap, 8.5f) X(checkTextGap, 6.5f) X(listPadTop, 10) X(listPadBottom, -2) X(menuButtonMinWidth, 62) X(menuButtonEllipsis, 12) X(menuButtonChevronRight, 13)                 \
    X(sliderTrack, 6) X(sliderKnobWidth, 20) X(sliderKnobHeight, 16) X(sliderWidth, 240) X(sliderTicks, 2) X(sliderTickGap, 4) \
    X(sliderTitleGap, 1.5f) X(sliderLabelGap, 3) X(sliderRowHeight, 69) X(sliderPairWidth1, 239) X(sliderPairX2, 277)          \
    X(sliderLabelSize, 10) X(sliderIcon, 13) X(sliderIconGap, 8) X(checkSize, 16) X(checkRadius, 4.5f) X(checkGap, 7)       \
    X(radioSize, 16) X(radioDot, 6) X(radioRowHeight, 22) X(segmentHeight, 24) X(segmentRadius, 7) X(segmentInset, 2)       \
    X(stepperWidth, 19) X(stepperHeight, 24) X(fieldHeight, 24) X(fieldRadius, 6) X(infoSize, 17) X(infoGap, 12) X(spinnerSize, 14)       \
    X(swatchSize, 24) X(swatchGap, 12) X(swatchRing, 3) X(swatchRingWidth, 2) X(swatchLabelGap, 4.5f) X(swatchRowHeight, 62)   \
    X(swatchRim, 0.25f) X(tileWidth, 69) X(tileHeight, 46) X(tileRadius, 7) X(tileGap, 16) X(tileTop, 13) X(tileRight, 12)       \
    X(tileBottom, 9) X(tileRingGap, 1) X(tileRingWidth, 2.5f) X(tileLabelSize, 11)                                             \
    X(iconTilesRowHeight, 112) X(iconTileTop, 37) X(iconTileSize, 30) X(iconTileRing, 4) X(iconTileRingWidth, 3)               \
    X(iconTileRingRadius, 10) X(iconTileGap, 19) X(iconTileLabelGap, 3)                                                        \
    X(listRowHeight, 24) X(listHeaderHeight, 28) X(listHeaderInset, 8) X(listMinBody, 68) X(listBodyPad, 8) X(radioInlineGap, 18) X(langSampleHeight, 50) X(listFooterHeight, 23) X(listFooterPlusX, 11) X(listFooterMinusX, 36) \
    X(listFooterDividerX, 24) X(listFooterDividerHeight, 16) X(listFooterGlyph, 9) X(listRadius, 6) X(dotSize, 8) X(statusDotSize, 10) X(statusDotX, 7.5f) X(statusTextX, 19.5f)                                               \
    X(accessorySize, 17) X(accessoryRowHeight, 41) X(sliderTicksExtra, 3) X(accessoryRight, 12.5f) X(accessoryGap, 11.5f) X(sliderCheckGap, 24) X(sliderLabeledRowHeight, 50) X(sliderDetent, 6) \
    X(linkSize, 13) X(buttonsGap, 8)                                                                                                           \
    /* неподвижная шапка («Обои»): превью слева, группа справа, линия снизу; галерея обоев */                             \
    X(heroInset, 16) X(heroGap, 10) X(heroPadBottom, 16) X(heroScrollTop, 19.5f) X(heroPreviewWidth, 160)                  \
    X(heroPreviewHeight, 100) X(heroPreviewRadius, 5.5f) X(wallTileWidth, 108) X(wallTileHeight, 71)                       \
    X(wallTilePitch, 117.5f) X(wallTileRadius, 4) X(wallTileTop, 0) X(wallLabelSize, 11) X(wallLabelLine, 13)           \
    X(wallLabelTop, 4.5f) X(wallLabelArea, 20) X(wallRowGap, 14) X(wallSelInset, 3.5f) X(wallSelRing, 2) X(wallColorSelRing, 2.5f)              \
    X(wallColorSize, 48) X(wallColorPitch, 58.75f) X(wallAddIcon, 21) X(wallAddIconY, 24.5f) X(wallAddTextY, 55.5f)       \
    X(titleSymbolSize, 13) X(titleSymbolX, 9.5f) X(titleSymbolGap, 25) X(popupHotPadL, 14) X(popupHotPadR, 3) X(popupHotHeight, 24) \
    X(popupHotRadius, 6) X(profileAvatar, 100) X(profileAvatarTop, 10) X(profileNameSize, 17) X(profileNameY, 127)          \
    X(profileSubSize, 14) X(profileSubY, 149) X(profileHeight, 170) X(deviceTop, 50) X(deviceWidth, 100) X(deviceHeight, 62)       \
    X(deviceTitleSize, 24) X(deviceTitleY, 155.5f) X(deviceRowHeight, 181) X(progressTitleY, 21) X(progressBarY, 40)            \
    X(progressBarHeight, 21) X(progressLegendY, 75) X(progressHeight, 88) X(progressRadius, 4) X(bleedGap, 10)                     \
    X(infoRowHeight, 38) X(trailingSize, 15) X(trailingGap, 10)                                                    \
    /* листы и предупреждения */                                                                                              \
    X(knobPressWidth, 25) X(knobPressHeight, 19) X(knobPressRadius, 9) X(knobGlowDy, 2) X(cornerSheetWidth, 790) X(cornerRowHeight, 95)              \
    X(cornerPopupWidth, 308) X(cornerPopupHeight, 24) X(cornerPopupRadius, 6) X(cornerPopupInset, 13) X(cornerRow1, 25)       \
    X(cornerRow2, 71) X(cornerPictureWidth, 98) X(cornerPictureHeight, 68) X(cornerMark, 9) X(sheetWidth, 476) X(sheetRadius, 32.5f) X(sheetPad, 20) X(sheetTitleSize, 13) X(sheetTitleLargeSize, 15) X(sheetButtonsHeight, 52)                    \
    X(sheetShadowRadius, 20.5f) X(sheetShadowOpacity, 0.28f) X(sheetShadowOffsetY, 19) X(sheetButtonHeight, 24)              \
    X(sheetButtonGap, 10) X(sheetButtonRight, 19) X(sheetButtonTop, 20) X(sheetButtonBottom, 18) X(sheetButtonMin, 0) X(cardHeight, 78) X(cardTextY, 18.5f)                              \
    X(cardTextWidth, 330) X(cardButtonY, 45) X(cardArtRight, 7) X(cardStrip, 10)        \
    X(alertWidth, 260) X(alertIcon, 64) X(alertTitleSize, 13)          \
    X(alertTextSize, 11) X(alertButtonHeight, 28)

// Цвета — свои для светлого и тёмного оформления (theme.json → prefs.light / prefs.dark)
#define PREFS_COLOR_FIELDS(X)                                                                                                 \
    X(windowGlass) X(windowRimColor) X(windowRimTop) X(groupBackground) X(groupSeparator) X(label) X(secondaryLabel)      \
    X(tertiaryLabel) X(sidebarText) X(sidebarSecondary) X(sidebarSelection) X(sidebarSelectionText) X(sidebarInactiveSelection) \
    X(searchFill) X(searchText) X(sidebarRim) X(columnRim) X(navFill) X(navRim) X(navHover) X(navPress) X(navChevron)      \
    X(navChevronOff) X(navSeparator) X(sidebarTextInactive) X(badgeInactive) X(navFillInactive) X(navChevronInactive)       \
    X(navChevronOffInactive) X(toolbarTitle) X(toolbarTitleInactive)       \
    X(button) X(buttonPressed) X(buttonText) X(buttonDefault) X(buttonDefaultText) X(popupCircle) X(popupGlyph)               \
    X(switchOff) X(switchOn) X(switchKnob) X(switchKnobShadow) X(sliderTrack) X(sliderFill) X(sliderKnob) X(sliderKnobShadow) \
    X(sliderTick) X(checkOff) X(checkOn) X(checkMark) X(link) X(scrollKnob) X(scrollTrack) X(sheetBackground) X(sheetVeil)    \
    X(listSelection) X(listHeader) X(listLine) X(listButton) X(listButtonOff) X(listDivider) X(segmentFill) X(segmentSelected) X(segmentSelectedText) X(badge) X(badgeText)             \
    X(statusOn) X(statusOff) X(statusWarn) X(trafficInactive) X(trafficInactiveRim) X(controlInactive) X(wallSelectionFocus) X(focusRing) X(chevron) X(fieldFill) X(fieldBorder)           \
    X(avatarTop) X(avatarBottom) X(avatarText) X(listBackground) X(heroSeparator) X(wallSelection) X(wallSelectionGap) X(wallTileFill)          \
    X(wallAddGlyph) X(wallTileEdge) X(rowPressed) X(progressUsed) X(progressFree) X(sheetSeparator) X(sheetRimOuter) X(sheetRimInner) X(windowOutline) X(windowOutlineInactive) X(sidebarSheetFade) X(sliderFillPressed) X(edgeTail) X(sideEdgeTail)

struct PrefsColors {
#define PREFS_DECL_COLOR(name) Color name{0, 0, 0, 1};
    PREFS_COLOR_FIELDS(PREFS_DECL_COLOR)
#undef PREFS_DECL_COLOR
};

struct PrefsTheme {
#define PREFS_DECL_FIELD(name, def) float name = def;
    PREFS_THEME_FIELDS(PREFS_DECL_FIELD)
#undef PREFS_DECL_FIELD
    PrefsColors light, dark;
    PrefsTheme();
    void read(const Json& j); // поверх значений по умолчанию (theme.json → prefs)
};

} // namespace tahoe
