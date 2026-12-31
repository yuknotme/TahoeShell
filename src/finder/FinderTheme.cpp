#include "finder/FinderTheme.h"

namespace tahoe::finder {

namespace {

void readColor(const Json& j, Color& c) {
    if (!j.isArray() || j.items().size() < 3) return;
    const auto& a = j.items();
    c = Color{(float)a[0].num(), (float)a[1].num(), (float)a[2].num(), a.size() > 3 ? (float)a[3].num() : 1.0f};
}

void readColors(const Json& j, FinderColors& c) {
    if (!j.isObject()) return;
#define FINDER_READ_COLOR(name) readColor(j[#name], c.name);
    FINDER_COLOR_FIELDS(FINDER_READ_COLOR)
#undef FINDER_READ_COLOR
}

} // namespace

void applyFrameDefaults(PrefsTheme& t) {
    // Те же числа, что в theme.json → finder.frame [A]: окно Finder с панелью инструментов — угол 26, боковая панель 220 с
    // углом 18 (концентрично: 26 − 8), светофор ⌀14 с центрами 26 / 49 / 72 от угла окна, «‹ ›» 72, заголовок через 14
    t.windowWidth = 920;
    t.windowHeight = 560;
    t.windowMinWidth = 680;
    t.windowMinHeight = 420;
    t.windowRadius = 26;
    t.sidebarWidth = 220;
    t.sidebarRadius = 18;
    t.trafficSize = 14;
    t.trafficX = 18;
    t.trafficY = 18;
    t.trafficPitch = 23;
    t.navWidth = 72;
    t.navForwardX = 54;
    t.titleX = 14;
    t.searchTop = 40; // над списком боковой панели (светофор) окно тянется
    t.listTop = 44;   // ниже — список боковой панели
}

FinderTheme::FinderTheme() {
    applyFrameDefaults(frame);
    // Значения по умолчанию — те же, что в theme.json → finder.light / finder.dark
    FinderColors& l = light;
    l.stripe = {0, 0, 0, 0.04f};             // [A] полосы через строку ~245 на белом
    l.headerText = {0, 0, 0, 0.50f};
    l.columnSeparator = {0, 0, 0, 0.08f};
    l.secondaryText = {0, 0, 0, 0.50f};      // дата, размер, тип — серым, как у Finder
    l.selection = {0.04f, 0.40f, 0.88f, 1};  // акцент (пересчитывается в цвет акцента пользователя — как у настроек)
    l.selectionInactive = {0, 0, 0, 0.10f};  // выделение без фокуса — серое
    l.selectionText = {1, 1, 1, 1};
    l.sideSelection = {0, 0, 0, 0.046f};     // [A] плашка выбранного пункта ~238 на панели 250
    l.sideHeader = {0, 0, 0, 0.50f};         // [A] заголовок раздела 50 %
    l.emptyText = {0, 0, 0, 0.35f};
    FinderColors& d = dark;
    d.stripe = {1, 1, 1, 0.04f};
    d.headerText = {1, 1, 1, 0.55f};
    d.columnSeparator = {1, 1, 1, 0.10f};
    d.secondaryText = {1, 1, 1, 0.55f};
    d.selection = {0.04f, 0.40f, 0.88f, 1};
    d.selectionInactive = {1, 1, 1, 0.12f};
    d.selectionText = {1, 1, 1, 1};
    d.sideSelection = {1, 1, 1, 0.08f};
    d.sideHeader = {1, 1, 1, 0.50f};
    d.emptyText = {1, 1, 1, 0.35f};
}

void FinderTheme::read(const PrefsTheme& prefs, const Json& theme, const Json& motion) {
    *this = FinderTheme();
    // Каркас: «Системные настройки» как прочитаны (с цветом акцента пользователя), отличия Finder — по умолчанию, потом из
    // конфига
    frame = prefs;
    applyFrameDefaults(frame);
    if (theme.isObject()) {
        frame.read(theme["frame"]);
#define FINDER_READ_FIELD(name, def) if (theme[#name].isNumber()) name = (float)theme[#name].num();
        FINDER_THEME_FIELDS(FINDER_READ_FIELD)
#undef FINDER_READ_FIELD
        readColors(theme["light"], light);
        readColors(theme["dark"], dark);
    }
    if (motion.isObject()) {
#define FINDER_READ_MOTION(name, def) if (motion[#name].isNumber()) name = (float)motion[#name].num();
        FINDER_MOTION_FIELDS(FINDER_READ_MOTION)
#undef FINDER_READ_MOTION
    }
    // Выделение — цветом акцента пользователя, как выбранный пункт «Системных настроек» (он уже пересчитан под акцент)
    light.selection = frame.light.sidebarSelection;
    dark.selection = frame.dark.sidebarSelection;
}

} // namespace tahoe::finder
