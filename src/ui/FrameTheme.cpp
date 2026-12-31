#include "ui/FrameTheme.h"

namespace tahoe {

namespace {

void readColor(const Json& j, Color& c) {
    if (!j.isArray() || j.items().size() < 3) return;
    const auto& a = j.items();
    c = Color{(float)a[0].num(), (float)a[1].num(), (float)a[2].num(), a.size() > 3 ? (float)a[3].num() : 1.0f};
}

void readColors(const Json& j, FrameColors& c) {
    if (!j.isObject()) return;
#define FRAME_READ_COLOR(name) readColor(j[#name], c.name);
    FRAME_COLOR_FIELDS(FRAME_READ_COLOR)
#undef FRAME_READ_COLOR
}

} // namespace

FrameTheme::FrameTheme() {
    // Значения по умолчанию — те же, что в theme.json → frame.light / frame.dark
    // Выбранный сегмент [≈ Finder Tahoe]: серая «таблетка» под значком (в тёмном — светлая), у окна не в фокусе — бледнее
    light.toolSelected = {0, 0, 0, 0.10f};
    light.toolSelectedInactive = {0, 0, 0, 0.06f};
    dark.toolSelected = {1, 1, 1, 0.16f};
    dark.toolSelectedInactive = {1, 1, 1, 0.08f};
}

void FrameTheme::read(const Json& j) {
    if (!j.isObject()) return;
#define FRAME_READ_FIELD(name, def) if (j[#name].isNumber()) name = (float)j[#name].num();
    FRAME_THEME_FIELDS(FRAME_READ_FIELD)
#undef FRAME_READ_FIELD
    readColors(j["light"], light);
    readColors(j["dark"], dark);
}

} // namespace tahoe
