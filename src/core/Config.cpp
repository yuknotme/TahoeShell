#include "core/Config.h"
#include "core/Log.h"
#include "core/Paths.h"

namespace tahoe {

std::string readFileUtf8(const std::wstring& path, bool* ok) {
    std::string data;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        if (ok) *ok = false;
        return data;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(f, &size);
    data.resize((size_t)size.QuadPart);
    DWORD read = 0;
    BOOL r = data.empty() ? TRUE : ReadFile(f, data.data(), (DWORD)data.size(), &read, nullptr);
    CloseHandle(f);
    data.resize(read);
    if (ok) *ok = r != FALSE;
    return data;
}

bool writeFileUtf8(const std::wstring& path, const std::string& data) {
    std::wstring tmp = path + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL r = WriteFile(f, data.data(), (DWORD)data.size(), &written, nullptr);
    CloseHandle(f);
    if (!r) return false;
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
}

namespace {

void readF(const Json& j, float& v) { if (j.isNumber()) v = (float)j.num(); }
void readD(const Json& j, double& v) { if (j.isNumber()) v = j.num(); }
void readB(const Json& j, bool& v) { if (!j.isNull()) v = j.boolean(v); }
void readI(const Json& j, int& v) { if (j.isNumber()) v = (int)j.num(); }

void readColor(const Json& j, Color& c) {
    if (!j.isArray() || j.size() < 3) return;
    c.r = (float)j[0].num(); c.g = (float)j[1].num(); c.b = (float)j[2].num();
    c.a = j.size() > 3 ? (float)j[3].num() : 1.0f;
}

void readSpring(const Json& j, SpringParams& p) {
    if (!j.isObject()) return;
    readD(j["response"], p.response);
    readD(j["damping"], p.damping);
}

void readGlass(const Json& j, GlassStyle& g) {
    if (!j.isObject()) return;
    readColor(j["tint"], g.tint);
    readF(j["saturation"], g.saturation);
    readF(j["brightness"], g.brightness);
    readF(j["blur"], g.blur);
    readF(j["bezel"], g.bezel);
    readF(j["thickness"], g.thickness);
    readF(j["ior"], g.ior);
    readF(j["refraction"], g.refraction);
    readF(j["chroma"], g.chroma);
    readF(j["specular"], g.specular);
    readF(j["lightAngle"], g.lightAngle);
    readF(j["rim"], g.rim);
    readF(j["rimWidth"], g.rimWidth);
    readF(j["innerGlow"], g.innerGlow);
    readColor(j["outline"], g.outline);
    g.ior = std::max(1.01f, g.ior);
    readF(j["shadowRadius"], g.shadowRadius);
    readF(j["shadowOpacity"], g.shadowOpacity);
    readF(j["shadowOffsetY"], g.shadowOffsetY);
}

void readPalette(const Json& j, Palette& p) {
    if (!j.isObject()) return;
    readColor(j["dot"], p.dot);
    readColor(j["separator"], p.separator);
    readColor(j["tooltipText"], p.tooltipText);
    readColor(j["plateTop"], p.plateTop);
    readColor(j["plateBottom"], p.plateBottom);
    readColor(j["menuText"], p.menuText);
    readColor(j["menuSecondary"], p.menuSecondary);
    readColor(j["menuDisabled"], p.menuDisabled);
    readColor(j["menuSeparator"], p.menuSeparator);
    readColor(j["accent"], p.accent);
    readColor(j["accentText"], p.accentText);
    readColor(j["windowBackground"], p.windowBackground);
    readColor(j["sidebar"], p.sidebar);
    readColor(j["group"], p.group);
    readColor(j["control"], p.control);
}

bool parseFile(const std::wstring& path, Json& out) {
    bool ok = false;
    std::string text = readFileUtf8(path, &ok);
    if (!ok) {
        TLOG("config: cannot read %s", narrow(path).c_str());
        return false;
    }
    std::string err;
    out = Json::parse(text, &err);
    if (!err.empty()) {
        TLOG("config: parse error in %s: %s", narrow(path).c_str(), err.c_str());
        return false;
    }
    return true;
}

} // namespace

bool Config::load(const std::wstring& dir) {
    dir_ = dir;
    Json t, m;
    bool okT = parseFile(dir + L"\\theme.json", t);
    bool okM = parseFile(dir + L"\\motion.json", m);
    // Личные настройки пользователя поверх стандартных (%LOCALAPPDATA%\TahoeShell\user.json)
    user_ = Json::object();
    if (fileExists(userPath())) {
        Json u;
        if (parseFile(userPath(), u) && u.isObject()) user_ = u;
    }
    if (okT) t.merge(user_["theme"]);
    if (okM) m.merge(user_["motion"]);

    if (okT) {
        Theme th;
        th.appearance = t["appearance"].str("auto");
        readF(t["uiScale"], th.uiScale);
        if (t.at("font.family").isArray()) {
            th.fontFamilies.clear();
            for (auto& f : t.at("font.family").items()) th.fontFamilies.push_back(widen(f.str()));
        }
        const Json& d = t["dock"];
        auto& dt = th.dock;
        readF(d["iconSize"], dt.iconSize);
        readF(d["iconFraction"], dt.iconFraction);
        readB(d["magnification"], dt.magnification);
        readF(d["magnifiedSize"], dt.magnifiedSize);
        readF(d["influenceTiles"], dt.influenceTiles);
        readF(d["gapRatio"], dt.gapRatio);
        readF(d["paddingVRatio"], dt.paddingVRatio);
        readF(d["paddingHRatio"], dt.paddingHRatio);
        readF(d["cornerRadiusRatio"], dt.cornerRadiusRatio);
        readF(d["bottomMargin"], dt.bottomMargin);
        readF(d["dotSize"], dt.dotSize);
        readF(d["dotOffset"], dt.dotOffset);
        readF(d["separatorWidth"], dt.separatorWidth);
        readF(d["separatorHeightFraction"], dt.separatorHeightFraction);
        readF(d["separatorSlot"], dt.separatorSlot);
        readF(d["plateContent"], dt.plateContent);
        readB(d["showDots"], dt.showDots);
        readF(d["tooltipGap"], dt.tooltipGap);
        readF(d["tooltipFontSize"], dt.tooltipFontSize);
        readF(d["tooltipPaddingH"], dt.tooltipPaddingH);
        readF(d["tooltipPaddingV"], dt.tooltipPaddingV);
        readB(d["reserveSpace"], dt.reserveSpace);
        std::string style = d["iconStyle"].str("auto");
        dt.iconStyle = style == "plate" ? IconStyle::Plate : style == "original" ? IconStyle::Original : IconStyle::Auto;
        dt.iconSize = std::clamp(dt.iconSize, 16.0f, 128.0f);
        dt.iconFraction = std::clamp(dt.iconFraction, 0.5f, 1.0f);
        dt.magnifiedSize = std::clamp(dt.magnifiedSize, dt.iconSize, 256.0f);

        readGlass(t.at("glass.dark"), th.glassDark);
        readGlass(t.at("glass.light"), th.glassLight);
        // Стекло меню — стекло Dock с переопределениями
        th.menuGlassDark = th.glassDark;
        th.menuGlassLight = th.glassLight;
        readGlass(t.at("glass.menu.dark"), th.menuGlassDark);
        readGlass(t.at("glass.menu.light"), th.menuGlassLight);
        th.controlGlassDark = th.glassDark;
        th.controlGlassLight = th.glassLight;
        readGlass(t.at("glass.control.dark"), th.controlGlassDark);
        readGlass(t.at("glass.control.light"), th.controlGlassLight);
        const Json& cc = t["controlCenter"];
        auto& c = th.controlCenter;
        readF(cc["cell"], c.cell);
        readF(cc["gap"], c.gap);
        readI(cc["columns"], c.columns);
        readF(cc["offsetY"], c.offsetY);
        readF(cc["moduleRadius"], c.moduleRadius);
        readF(cc["iconCircle"], c.iconCircle);
        readF(cc["glyph"], c.glyph);
        readF(cc["titleSize"], c.titleSize);
        readF(cc["subtitleSize"], c.subtitleSize);
        readF(cc["trackHeight"], c.trackHeight);
        readF(cc["hudWidth"], c.hudWidth);
        readF(cc["hudHeight"], c.hudHeight);
        readF(cc["hudTrack"], c.hudTrack);
        readF(cc["hudHold"], c.hudHold);
        c.columns = std::clamp(c.columns, 2, 8);

        const Json& mb = t["menuBar"];
        auto& b = th.menuBar;
        readF(mb["height"], b.height);
        readF(mb["fontSize"], b.fontSize);
        if (mb["logoGlyph"].isString()) b.logoGlyph = widen(mb["logoGlyph"].str());
        readF(mb["logoFontSize"], b.logoFontSize);
        readF(mb["leftInset"], b.leftInset);
        readF(mb["itemPaddingH"], b.itemPaddingH);
        readF(mb["rightInset"], b.rightInset);
        readF(mb["statusSpacing"], b.statusSpacing);
        readF(mb["highlightHeight"], b.highlightHeight);
        readF(mb["highlightRadius"], b.highlightRadius);
        b.glassBackground = mb["background"].str("transparent") == "glass";
        readF(mb["textShadow"], b.textShadow);
        readF(mb["highlightOnLight"], b.highlightOnLight);
        readF(mb["highlightOnDark"], b.highlightOnDark);
        readF(mb["topGradient"], b.topGradient);
        readF(mb["topGradientHeight"], b.topGradientHeight);
        readF(mb["darkTextAbove"], b.darkTextAbove);
        readF(mb["lightTextBelow"], b.lightTextBelow);
        if (mb["dateFormat"].isString()) b.dateFormat = widen(mb["dateFormat"].str());
        readB(mb["allMonitors"], b.allMonitors);
        b.height = std::clamp(b.height, 16.0f, 64.0f);

        const Json& mn = t["menu"];
        auto& me = th.menu;
        readF(mn["itemHeight"], me.itemHeight);
        readF(mn["fontSize"], me.fontSize);
        readF(mn["paddingV"], me.paddingV);
        readF(mn["highlightInset"], me.highlightInset);
        readF(mn["highlightRadius"], me.highlightRadius);
        readF(mn["textInset"], me.textInset);
        readF(mn["textInsetIcons"], me.textInsetIcons);
        readF(mn["iconCenter"], me.iconCenter);
        readF(mn["iconSize"], me.iconSize);
        readF(mn["rightInset"], me.rightInset);
        readF(mn["shortcutGap"], me.shortcutGap);
        readF(mn["separatorHeight"], me.separatorHeight);
        readF(mn["separatorInset"], me.separatorInset);
        readF(mn["minWidth"], me.minWidth);
        readF(mn["cornerRadius"], me.cornerRadius);
        readF(mn["gap"], me.gap);
        me.macShortcuts = mn["shortcutStyle"].str("mac") != "windows";
        const Json& tg = t.at("glass.tooltip");
        readF(tg["blur"], th.tooltipGlass.blur);
        readF(tg["tintBoost"], th.tooltipGlass.tintBoost);
        readF(tg["bezel"], th.tooltipGlass.bezel);
        readF(tg["refraction"], th.tooltipGlass.refraction);
        readPalette(t.at("colors.dark"), th.dark);
        readPalette(t.at("colors.light"), th.light);

        readB(t.at("debug.fpsOverlay"), th.fpsOverlay);
        readB(t.at("debug.statsLog"), th.statsLog);
        std::string gv = t.at("debug.glassView").str("off");
        th.glassDebug = gv == "mask" ? GlassDebug::Mask
                      : gv == "normals" ? GlassDebug::Normals
                      : gv == "displacement" ? GlassDebug::Displacement
                      : gv == "specular" ? GlassDebug::Specular
                      : GlassDebug::Off;
        theme_ = std::move(th);
    }

    if (okM) {
        Motion mo;
        readSpring(m.at("presets.smooth"), mo.smooth);
        readSpring(m.at("presets.snappy"), mo.snappy);
        readSpring(m.at("presets.bouncy"), mo.bouncy);
        readSpring(m.at("presets.interactive"), mo.interactive);
        readD(m.at("spring.restDistance"), mo.restDistance);
        const Json& d = m["dock"];
        auto& md = mo.dock;
        readSpring(d.at("magnify.enter"), md.magnifyEnter);
        readSpring(d.at("magnify.exit"), md.magnifyExit);
        readD(d.at("launchBounce.heightTiles"), md.launchHeightTiles);
        readD(d.at("launchBounce.period"), md.launchPeriod);
        readD(d.at("launchBounce.timeout"), md.launchTimeout);
        readD(d.at("attentionBounce.heightTiles"), md.attentionHeightTiles);
        readD(d.at("attentionBounce.period"), md.attentionPeriod);
        readD(d.at("attentionBounce.pause"), md.attentionPause);
        readI(d.at("attentionBounce.maxBounces"), md.attentionMaxBounces);
        readD(d.at("press.darken"), md.pressDarken);
        readSpring(d.at("press.spring"), md.press);
        readSpring(d["slot"], md.slot);
        readSpring(d.at("tooltip.fade"), md.tooltipFade);
        readSpring(d.at("tooltip.move"), md.tooltipMove);
        readSpring(d["dot"], md.dot);
        readB(d.at("autohide.enabled"), md.autohide);
        readD(d.at("autohide.showDelay"), md.autohideShowDelay);
        readD(d.at("autohide.hideDelay"), md.autohideHideDelay);
        readSpring(d.at("autohide.slide"), md.autohideSlide);
        readD(d.at("poof.duration"), md.poofDuration);
        readSpring(m.at("menu.open"), mo.menu.open);
        readSpring(m.at("menu.close"), mo.menu.close);
        readD(m.at("menu.blink"), mo.menu.blink);
        readD(m.at("menu.submenuDelay"), mo.menu.submenuDelay);
        readSpring(m.at("menuBar.textColor"), mo.menu.barTextColor);
        readSpring(m.at("controlCenter.open"), mo.controlCenter.open);
        readSpring(m.at("controlCenter.close"), mo.controlCenter.close);
        md.launchPeriod = std::max(0.1, md.launchPeriod);
        md.attentionPeriod = std::max(0.1, md.attentionPeriod);
        motion_ = mo;
    }
    refreshAppearance();
    TLOG("config: loaded theme=%d motion=%d dark=%d", okT, okM, dark_);
    return okT && okM;
}

std::wstring Config::userPath() { return appDataDir() + L"\\user.json"; }

void Config::setUser(const std::string& path, Json value) {
    user_.setPath(path, std::move(value));
    writeFileUtf8(userPath(), user_.dump(2));
}

const Json& Config::user(const std::string& path) const { return user_.at(path); }

void Config::refreshAppearance() {
    if (theme_.appearance == "dark") { dark_ = true; return; }
    if (theme_.appearance == "light") { dark_ = false; return; }
    DWORD value = 0, size = sizeof(value);
    // Dock и Menu Bar — системные поверхности → «режим Windows», а не «режим приложений»
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS)
        dark_ = value == 0;
    else
        dark_ = true;
}

} // namespace tahoe
