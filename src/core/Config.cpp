#include "core/Config.h"
#include "core/Focus.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Paths.h"

#include <tuple>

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
    // [≈] Замена не прошла, потому что файл держит другой процесс (читает без FILE_SHARE_DELETE, антивирус проверяет
    // только что записанное) — ещё столько раз через столько мс: занятость — на миг, а ждать дольше потоку окон нельзя
    constexpr int kReplaceRetries = 3;
    constexpr DWORD kReplaceRetryMs = 10;
    // Своё временное имя у каждого процесса и потока. Было одно «<файл>.tmp» на всех: оболочка и «Системные настройки»
    // (отдельный процесс) пишут user.json почти одновременно — у второго не открывался занятый .tmp (CreateFile) или
    // замена не находила уже унесённый первым (MoveFileEx), и его запись терялась. Расширение .tmp — прежнее: такие
    // файлы не замечают «Загрузки» острова и Spotlight
    const std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetCurrentThreadId()) + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL r = WriteFile(f, data.data(), (DWORD)data.size(), &written, nullptr);
    // На диск — до замены имени: иначе после сбоя питания на месте файла мог остаться пустой (имя уже новое, данных нет)
    if (r) FlushFileBuffers(f);
    CloseHandle(f);
    // Временный файл не удался — убрать (имя у каждого своё: не убранные копились бы); код ошибки — вызывающему, как был
    auto dropTmp = [&tmp] {
        const DWORD err = GetLastError();
        DeleteFileW(tmp.c_str());
        SetLastError(err);
        return false;
    };
    if (!r) return dropTmp();
    for (int attempt = 0;; ++attempt) {
        if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
        const DWORD err = GetLastError();
        if (attempt >= kReplaceRetries || (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION)) return dropTmp();
        Sleep(kReplaceRetryMs);
    }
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
    readF(j["blurRatio"], g.blurRatio);
    readF(j["bezel"], g.bezel);
    readF(j["thickness"], g.thickness);
    readF(j["ior"], g.ior);
    readF(j["refraction"], g.refraction);
    if (j["lensProfile"].isString()) {
        const std::string p = j["lensProfile"].str();
        g.lensProfile = p == "plateau" ? 1 : p == "smooth" ? 2 : p == "table" ? 3 : 0;
    }
    readF(j["lensPlateau"], g.lensPlateau);
    if (const Json& t = j["lensTable"]; t.isArray() && t.size() >= 2) {
        g.lensTableSize = (int)std::min<size_t>(t.size(), g.lensTable.size());
        for (int i = 0; i < g.lensTableSize; ++i) g.lensTable[i] = (float)t[i].num();
    }
    readF(j["bezelRatio"], g.bezelRatio);
    readF(j["thicknessRatio"], g.thicknessRatio);
    readF(j["bezelMax"], g.bezelMax);
    readF(j["lensCorner"], g.lensCorner);
    readF(j["clarity"], g.clarity);
    readF(j["clarityBlur"], g.clarityBlur);
    readF(j["rimFromGlass"], g.rimFromGlass);
    readF(j["chroma"], g.chroma);
    readF(j["specular"], g.specular);
    readF(j["lightAngle"], g.lightAngle);
    readF(j["rim"], g.rim);
    readF(j["rimWidth"], g.rimWidth);
    readF(j["innerGlow"], g.innerGlow);
    readColor(j["outline"], g.outline);
    readF(j["outlineWidth"], g.outlineWidth);
    readF(j["rimSaturation"], g.rimSaturation);
    readF(j["rimBase"], g.rimBase);
    readF(j["rimPower"], g.rimPower);
    readF(j["innerLine"], g.innerLine);
    readF(j["rimLod"], g.rimLod);
    readF(j["rimScreen"], g.rimScreen);
    readF(j["rimPlus"], g.rimPlus);
    readF(j["rimLight"], g.rimLight);
    readF(j["rimLightWhite"], g.rimLightWhite);
    readF(j["rimLightFade"], g.rimLightFade);
    readF(j["lift"], g.lift);
    readF(j["liftWidth"], g.liftWidth);
    readF(j["vibrance"], g.vibrance);
    g.rimScreen = std::clamp(g.rimScreen, 0.0f, 1.0f);
    readF(j["adaptTarget"], g.adaptTarget);
    readF(j["adaptAmount"], g.adaptAmount);
    readF(j["adaptAmountDark"], g.adaptAmountDark);
    g.ior = std::max(1.01f, g.ior);
    readF(j["shadowRadius"], g.shadowRadius);
    readF(j["shadowOpacity"], g.shadowOpacity);
    readF(j["shadowOffsetY"], g.shadowOffsetY);
    // "lab": [множитель светлоты, сдвиг светлоты, множитель хромы, сдвиг a, сдвиг b, светлота от хромы]
    if (const Json& lab = j["lab"]; lab.isArray() && lab.size() >= 3) {
        g.labScale = (float)lab[0].num();
        g.labOffset = (float)lab[1].num();
        g.labChroma = (float)lab[2].num(1);
        g.labTintA = lab.size() > 3 ? (float)lab[3].num() : 0.0f;
        g.labTintB = lab.size() > 4 ? (float)lab[4].num() : 0.0f;
        g.labChromaLight = lab.size() > 5 ? (float)lab[5].num() : 0.0f;
    }
    // "region": [доля оттенка обоев под окном, размер усреднения pt] (GlassStyle::regionTint)
    if (const Json& rg = j["region"]; rg.isArray() && rg.size() >= 1) {
        g.regionTint = (float)rg[0].num();
        g.regionBlur = rg.size() > 1 ? (float)rg[1].num() : 0.0f;
    }
    // "edge": [σ (pt), L, a, b] — край окна (GlassStyle::edgeSigma)
    if (const Json& e = j["edge"]; e.isArray() && e.size() >= 4) {
        g.edgeSigma = (float)e[0].num();
        g.edgeL = (float)e[1].num();
        g.edgeA = (float)e[2].num();
        g.edgeB = (float)e[3].num();
    }
}

} // namespace

void applyGlassJson(const Json& j, GlassStyle& g) { readGlass(j, g); }

namespace {

void readVibrant(const Json& j, VibrantColors& v) {
    if (!j.isObject()) return;
    readColor(j["label"], v.label);
    readColor(j["tileSubtitle"], v.tileSubtitle);
    readColor(j["secondary"], v.secondary);
    readColor(j["tertiary"], v.tertiary);
    readColor(j["fill"], v.fill);
    readColor(j["separator"], v.separator);
    readColor(j["track"], v.track);
    readColor(j["trackFill"], v.trackFill);
    readColor(j["hover"], v.hover);
    readColor(j["press"], v.press);
    readColor(j["trackDark"], v.trackDark);
    readColor(j["ticks"], v.ticks);
    readB(j["plusLighter"], v.plusLighter);
    readColor(j["glyph"], v.glyph);
    readColor(j["chevron"], v.chevron);
    readColor(j["knob"], v.knob);
    readColor(j["button"], v.button);
    readColor(j["glyphSecondary"], v.glyphSecondary);
    readColor(j["placeholder"], v.placeholder);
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
    readColor(j["menuHighlight"], p.menuHighlight);
    readColor(j["accent"], p.accent);
    readColor(j["accentText"], p.accentText);
    readColor(j["windowBackground"], p.windowBackground);
    readColor(j["sidebar"], p.sidebar);
    readColor(j["group"], p.group);
    readColor(j["control"], p.control);
    readColor(j["button"], p.button);
    readColor(j["groupSeparator"], p.groupSeparator);
    readColor(j["pinBar"], p.pinBar);
    readColor(j["toolbarButton"], p.toolbarButton);
    readColor(j["trafficInactive"], p.trafficInactive);
    readColor(j["textSelection"], p.textSelection);
    readColor(j["textSelectionInactive"], p.textSelectionInactive);
    readColor(j["knobGlassFill"], p.knobGlassFill);
    readColor(j["knobGlassEdge"], p.knobGlassEdge);
    readColor(j["knobGlassRimLight"], p.knobGlassRimLight);
    readColor(j["knobGlassRimSide"], p.knobGlassRimSide);
    readColor(j["knobGlassRimShade"], p.knobGlassRimShade);
    readColor(j["knobGlassGlow"], p.knobGlassGlow);
    const Json& l = j["labels"];
    readColor(l["label"], p.label);
    readColor(l["secondary"], p.secondaryLabel);
    readColor(l["tertiary"], p.tertiaryLabel);
    readColor(l["quaternary"], p.quaternaryLabel);
    const Json& s = j["system"];
    readColor(s["blue"], p.blue);
    readColor(s["red"], p.red);
    readColor(s["orange"], p.orange);
    readColor(s["yellow"], p.yellow);
    readColor(s["green"], p.green);
    readColor(s["mint"], p.mint);
    readColor(s["teal"], p.teal);
    readColor(s["cyan"], p.cyan);
    readColor(s["indigo"], p.indigo);
    readColor(s["purple"], p.purple);
    readColor(s["pink"], p.pink);
    readColor(s["brown"], p.brown);
    readColor(s["gray"], p.gray);
    p.tint = p.blue;
}

// Цвет элемента, замеренный при синем акценте, — для другого акцента. У Apple цвета элементов (controlAccentColor,
// selectedContentBackgroundColor, keyboardFocusIndicatorColor…) выведены из цвета акцента: тот же сдвиг тона, та же
// доля насыщенности и яркости. Поэтому переносим отношения «элемент / синий» на выбранный цвет (в HSB); прозрачность
// — как была. Графит (без насыщенности) даёт серые той же яркости
Color accentize(Color measured, Color blue, Color target) {
    auto hsv = [](Color c, float& h, float& s, float& v) {
        const float mx = std::max({c.r, c.g, c.b}), mn = std::min({c.r, c.g, c.b}), d = mx - mn;
        v = mx;
        s = mx > 0 ? d / mx : 0;
        if (d <= 0) h = 0;
        else if (mx == c.r) h = std::fmod((c.g - c.b) / d + 6.0f, 6.0f) / 6.0f;
        else if (mx == c.g) h = ((c.b - c.r) / d + 2.0f) / 6.0f;
        else h = ((c.r - c.g) / d + 4.0f) / 6.0f;
    };
    float hm, sm, vm, hb, sb, vb, ht, st, vt;
    hsv(measured, hm, sm, vm);
    hsv(blue, hb, sb, vb);
    hsv(target, ht, st, vt);
    const float h = std::fmod(ht + (hm - hb) + 1.0f, 1.0f);
    const float s = std::clamp(sb > 0 ? st * sm / sb : 0.0f, 0.0f, 1.0f);
    const float v = std::clamp(vb > 0 ? vt * vm / vb : vm, 0.0f, 1.0f);
    const float f = h * 6.0f, x = f - std::floor(f);
    const float p = v * (1 - s), q = v * (1 - s * x), u = v * (1 - s * (1 - x));
    Color o{0, 0, 0, measured.a};
    switch ((int)std::floor(f) % 6) {
    case 0: o.r = v, o.g = u, o.b = p; break;
    case 1: o.r = q, o.g = v, o.b = p; break;
    case 2: o.r = p, o.g = v, o.b = u; break;
    case 3: o.r = p, o.g = q, o.b = v; break;
    case 4: o.r = u, o.g = p, o.b = v; break;
    default: o.r = v, o.g = p, o.b = q; break;
    }
    return o;
}

void readFamilies(const Json& j, std::vector<std::wstring>& out) {
    if (!j.isArray()) return;
    out.clear();
    for (auto& f : j.items()) out.push_back(widen(f.str()));
}

int weightOf(const Json& j, int def) {
    if (j.isNumber()) return (int)j.num();
    static const std::pair<const char*, int> names[] = {{"ultralight", 100}, {"thin", 200}, {"light", 300}, {"regular", 400},
                                                       {"medium", 500},     {"semibold", 600}, {"bold", 700}, {"heavy", 800},
                                                       {"black", 900}};
    for (auto& [n, w] : names)
        if (j.str() == n) return w;
    return def;
}

void readTypography(const Json& j, TypographyTheme& ty) {
    readFamilies(j["textFamily"], ty.textFamilies);
    readFamilies(j["displayFamily"], ty.displayFamilies);
    readFamilies(j["symbolFamily"], ty.symbolFamilies);
    readB(j["variable"], ty.variable);
    readFamilies(j["variableFamily"], ty.variableFamilies);
    if (j["opticalSize"].size() == 2) {
        ty.opticalSizeMin = (float)j["opticalSize"][0].num(ty.opticalSizeMin);
        ty.opticalSizeMax = (float)j["opticalSize"][1].num(ty.opticalSizeMax);
    }
    readF(j["displayFrom"], ty.displayFrom);
    readB(j["tracking"], ty.tracking);
    readF(j["gamma"], ty.gamma);
    readF(j["enhancedContrast"], ty.enhancedContrast);
    readB(j["gridFit"], ty.gridFit);
    if (j["trackingTable"].isArray()) {
        ty.trackingTable.clear();
        for (auto& row : j["trackingTable"].items())
            if (row.size() >= 2) ty.trackingTable.push_back({(float)row[0].num(), (float)row[1].num()});
    }
    static const char* styleNames[11] = {"largeTitle", "title1", "title2", "title3", "headline", "body",
                                         "callout",    "subheadline", "footnote", "caption1", "caption2"};
    for (int i = 0; i < 11; ++i) {
        const Json& s = j.at(std::string("styles.") + styleNames[i]);
        if (!s.isArray() || s.size() < 2) continue;
        ty.styles[i].size = (float)s[0].num(ty.styles[i].size);
        ty.styles[i].lineHeight = (float)s[1].num(ty.styles[i].lineHeight);
        if (s.size() >= 3) ty.styles[i].weight = weightOf(s[2], ty.styles[i].weight);
    }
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

// Время записи и размер файла ({0, 0} — файла нет): по ним видно, что файл переписал кто-то другой
std::pair<ULONGLONG, ULONGLONG> fileStamp(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) return {0, 0};
    return {((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime,
            ((ULONGLONG)a.nFileSizeHigh << 32) | a.nFileSizeLow};
}

} // namespace

bool Config::load(const std::wstring& dir) {
    dir_ = dir;
    Json t, m;
    bool okT = parseFile(dir + L"\\theme.json", t);
    bool okM = parseFile(dir + L"\\motion.json", m);
    // Личные настройки пользователя поверх стандартных (%LOCALAPPDATA%\TahoeShell\user.json)
    if (ignoreUser_ || !fileExists(userPath())) {
        user_ = Json::object();
        userBroken_ = false;
        userStamp_ = {0, 0};
    } else {
        // Отметка — до чтения: запись другого процесса между ними даст лишнее перечитывание в setUser, а не потерю
        userStamp_ = fileStamp(userPath());
        Json u;
        if (parseFile(userPath(), u) && u.isObject()) {
            user_ = u;
            userBroken_ = false;
        } else {
            // Файл есть, но не разобрался: ошибка при правке руками, сохранён наполовину, пуст после сбоя питания. Раньше
            // настройки в памяти становились пустыми, и первая же запись (setUser) оставляла в user.json один ключ — все
            // личные настройки терялись. Теперь прежние (если это перечитывание) остаются в памяти, а сам файл перед
            // первой записью уходит в сторону — user.json.broken
            if (!user_.isObject()) user_ = Json::object();
            if (!userBroken_) TLOG("config: user.json cannot be parsed - settings kept in memory, the file will be saved aside before the next write");
            userBroken_ = true;
        }
    }
    if (okT) t.merge(user_["theme"]);
    if (okM) m.merge(user_["motion"]);
    if (okT) setupTheme_ = t["setup"];
    if (okM) setupMotion_ = m["setup"];
    if (okT) finderTheme_ = t["finder"];
    if (okM) finderMotion_ = m["finder"];

    if (okT) {
        Theme th;
        const auto& finderOptIn=t["finder"]["enabled"];
        th.finderEnabled=finderOptIn.type()==Json::Type::Bool && finderOptIn.boolean();
        th.appearance = t["appearance"].str("auto");
        th.language = t["language"].str("auto");
        th.iconAppearance = forcedIconAppearance_.empty() ? t["iconAppearance"].str("default") : forcedIconAppearance_;
        th.folderColor = t["folderColor"].str("auto");
        readB(t["appStoreIcons"], th.appStoreIcons);
        readF(t["slider"]["grabSlop"], th.slider.grabSlop);
        // uiScale: множитель к масштабу Windows, 1 — как на Mac (прежнее "auto" — тоже 1)
        if (!t["uiScale"].isString()) readF(t["uiScale"], th.uiScale);
        th.uiScale = std::clamp(th.uiScale, 0.5f, 3.0f);
        readF(t["cornerExponent"], th.cornerExponent);
        th.cornerExponent = std::clamp(th.cornerExponent, 2.0f, 5.0f);
        readF(t["scrollLine"], th.scrollLine);
        readB(t["desktopMenu"], th.desktopMenu);
        for (auto [key, out] : {std::pair{"active", &th.windowShadowActive}, std::pair{"inactive", &th.windowShadowInactive}})
            if (const Json& ws = t["windowShadow"][key]; ws.isArray() && ws.size() == out->size())
                for (size_t i = 0; i < out->size(); ++i) (*out)[i] = (float)ws[(int)i].num();
        for (const auto& [model, file] : t["colorProfiles"].fields())
            if (file.isString() && !file.str().empty()) th.colorProfiles.emplace_back(widen(model), widen(file.str()));
        th.titleDoubleClick = t["titleDoubleClick"].str("zoom");
        th.board=board::Options::parse(t["board"]);
        {
            static const char* names[3] = {"missionControl", "appWindows", "desktop"};
            const auto& view=t["mission"];
            for(auto [key,ptr]:{std::pair{"enabled",&th.mission.enabled},{"group",&th.mission.group},
                {"previews",&th.mission.previews},{"minimized",&th.mission.minimized},{"allScreens",&th.mission.allScreens},
                {"close",&th.mission.close}})
                if(view[key].type()==Json::Type::Bool) *ptr=view[key].boolean();
            const Json& ms = t["missionShortcuts"];
            for (size_t i = 0; i < 3; ++i) {
                const Json& v = ms[names[i]];
                th.missionShortcuts[i].key = v[0].str("");
                th.missionShortcuts[i].mouse = v[1].str("");
            }
        }
        readB(t["revealDesktopOnClick"], th.revealDesktopOnClick);
        readB(t["immersive"], th.immersive);
        readB(t["uiSounds"], th.uiSounds);
        readB(t["volumeFeedback"], th.volumeFeedback);
        if (t["hotCorners"].isArray()) {
            size_t i = 0;
            for (auto& c : t["hotCorners"].items())
                if (i < th.hotCorners.size()) th.hotCorners[i++] = c.str("");
        }
        th.scrollLine = std::clamp(th.scrollLine, 4.0f, 200.0f);
        if (t.at("font.family").isArray()) {
            th.fontFamilies.clear();
            for (auto& f : t.at("font.family").items()) th.fontFamilies.push_back(widen(f.str()));
        }
        readTypography(t["typography"], th.typography);
        th.captureVisible = t["screenCapture"].str("visible") != "hidden";
        readI(t["desktopMaxFps"], th.desktopMaxFps);
        th.desktopMaxFps = std::clamp(th.desktopMaxFps, 0, 240);
        const Json& d = t["dock"];
        auto& dt = th.dock;
        readF(d["iconSize"], dt.iconSize);
        readF(d["iconFraction"], dt.iconFraction);
        readF(d["appleIconFraction"], dt.appleIconFraction);
        readB(d["magnification"], dt.magnification);
        readF(d["magnifiedSize"], dt.magnifiedSize);
        readF(d["influenceTiles"], dt.influenceTiles);
        readF(d["gapRatio"], dt.gapRatio);
        readF(d["paddingVRatio"], dt.paddingVRatio);
        readF(d["paddingHRatio"], dt.paddingHRatio);
        readF(d["cornerRadiusRatio"], dt.cornerRadiusRatio);
        readF(d["cornerExponent"], dt.cornerExponent);
        readF(d["paddingVMax"], dt.paddingVMax);
        readF(d["paddingHMax"], dt.paddingHMax);
        readF(d["iconCornerRatio"], dt.iconCornerRatio);
        readF(d["bottomMargin"], dt.bottomMargin);
        readF(d["dotSize"], dt.dotSize);
        readF(d["dotOffset"], dt.dotOffset);
        readF(d["separatorWidth"], dt.separatorWidth);
        readF(d["dotAddDark"], dt.dotAddDark);
        readF(d["separatorAddDark"], dt.separatorAddDark);
        readF(d["separatorHeightFraction"], dt.separatorHeightFraction);
        readF(d["separatorSlot"], dt.separatorSlot);
        readF(d["plateContent"], dt.plateContent);
        readF(d["plateRim"], dt.plateRim);
        readF(d["plateRimWidth"], dt.plateRimWidth);
        readB(d["showDots"], dt.showDots);
        readB(d["showRecents"], dt.showRecents);
        readB(d["fitMonitor"], dt.fitMonitor);
        readF(d["fitMonitorMin"], dt.fitMonitorMin);
        readF(d["fitMonitorMax"], dt.fitMonitorMax);
        dt.hiddenApps.clear();
        for (const Json& h : d["hiddenApps"].items())
            if (h["key"].isString()) dt.hiddenApps.push_back({toLower(widen(h["key"].str())), widen(h["name"].str(""))});
        readI(d["recentCount"], dt.recentCount);
        dt.recentCount = std::clamp(dt.recentCount, 0, 10);
        readF(d["tooltipGap"], dt.tooltipGap);
        readF(d["tooltipFontSize"], dt.tooltipFontSize);
        readF(d["tooltipPaddingH"], dt.tooltipPaddingH);
        readF(d["tooltipPaddingV"], dt.tooltipPaddingV);
        readF(d["tooltipMaxWidth"], dt.tooltipMaxWidth);
        dt.tooltipMaxWidth = std::clamp(dt.tooltipMaxWidth, 80.0f, 800.0f);
        const std::string edge = d["position"].str("bottom");
        dt.position = edge == "left" ? DockEdge::Left : edge == "right" ? DockEdge::Right : DockEdge::Bottom;
        readB(d["reserveSpace"], dt.reserveSpace);
        const std::string mon = d["monitor"].str("all");
        dt.allMonitors = mon == "all";
        dt.followCursor = mon == "follow";
        dt.minimizeIntoAppIcon = d["minimizeInto"].str("dock") == "appIcon";
        dt.windowPreviews = d["windowPreviews"].str("hover") == "hover";
        readF(d["thumbnailRadius"], dt.thumbnailRadius);
        readF(d["thumbnailBadge"], dt.thumbnailBadge);
        readF(d["thumbnailPlaceholderIcon"], dt.thumbnailPlaceholderIcon);
        readF(d["minIconSize"], dt.minIconSize);
        readF(d["maxIconSize"], dt.maxIconSize);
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
        // Spotlight — стекло меню со своим материалом [M] (запись Mac пользователя: теплее и мутнее меню)
        th.spotlightGlassDark = th.menuGlassDark;
        th.spotlightGlassLight = th.menuGlassLight;
        readGlass(t.at("glass.spotlight.dark"), th.spotlightGlassDark);
        readGlass(t.at("glass.spotlight.light"), th.spotlightGlassLight);
        th.controlGlassDark = th.glassDark;
        th.controlGlassLight = th.glassLight;
        readGlass(t.at("glass.control.dark"), th.controlGlassDark);
        readGlass(t.at("glass.control.light"), th.controlGlassLight);
        th.windowGlassDark = th.controlGlassDark;
        th.windowGlassLight = th.controlGlassLight;
        readGlass(t.at("glass.window.dark"), th.windowGlassDark);
        readGlass(t.at("glass.window.light"), th.windowGlassLight);
        th.windowSidebarGlassDark = th.windowGlassDark;
        th.windowSidebarGlassLight = th.windowGlassLight;
        readGlass(t.at("glass.windowSidebar.dark"), th.windowSidebarGlassDark);
        readGlass(t.at("glass.windowSidebar.light"), th.windowSidebarGlassLight);
        // Переключатель программ — стекло Dock со своим материалом
        th.switcherGlassDark = th.glassDark;
        th.switcherGlassLight = th.glassLight;
        readGlass(t.at("glass.switcher.dark"), th.switcherGlassDark);
        readGlass(t.at("glass.switcher.light"), th.switcherGlassLight);
        // «Остров» всегда чёрный — его стекло одно на обе темы: основа — тёмное стекло модулей Пункта управления
        th.islandGlass = th.controlGlassDark;
        readGlass(t.at("glass.island"), th.islandGlass);
        // Плитки галереи, пустые ячейки и кружки «−» — стекло Пункта управления со своим материалом
        for (auto [key, dark, light] : {std::tuple{"galleryTile", &th.galleryTileGlassDark, &th.galleryTileGlassLight},
                                        std::tuple{"editSlot", &th.editSlotGlassDark, &th.editSlotGlassLight},
                                        std::tuple{"editBadge", &th.editBadgeGlassDark, &th.editBadgeGlassLight}}) {
            *dark = th.controlGlassDark;
            *light = th.controlGlassLight;
            readGlass(t.at(std::string("glass.") + key + ".dark"), *dark);
            readGlass(t.at(std::string("glass.") + key + ".light"), *light);
        }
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
        readF(cc["sliderRadius"], c.sliderRadius);
        readF(cc["detailRadius"], c.detailRadius);
        readF(cc["cornerExponent"], c.cornerExponent);
        c.cornerExponent = std::clamp(c.cornerExponent, 2.0f, 5.0f);
        readF(cc["backdropBlur"], c.backdropBlur);
        readF(cc["backdropMargin"], c.backdropMargin);
        readF(cc["backdropFeather"], c.backdropFeather);
        readF(cc["screenMargin"], c.screenMargin);
        readF(cc["editHeight"], c.editHeight);
        readF(cc["editPadH"], c.editPadH);
        readF(cc["editGap"], c.editGap);
        readF(cc["editTextSize"], c.editTextSize);
        readF(cc["soundTrackEndInset"], c.soundTrackEndInset);
        readF(cc["soundIconRightX"], c.soundIconRightX);
        readF(cc["outputButtonX"], c.outputButtonX);
        readF(cc["outputButtonSize"], c.outputButtonSize);
        readF(cc["outputButtonGlyph"], c.outputButtonGlyph);
        {
            const Json& dj = cc["detail"];
            auto& detail = c.detail;
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                     {"padX", &detail.padX}, {"padTop", &detail.padTop}, {"padBottom", &detail.padBottom}, {"headerHeight", &detail.headerHeight},
                     {"headerTitleSize", &detail.headerTitleSize}, {"headerBaseline", &detail.headerBaseline}, {"switchWidth", &detail.switchWidth},
                     {"switchHeight", &detail.switchHeight}, {"sectionHeight", &detail.sectionHeight}, {"sectionTitleSize", &detail.sectionTitleSize},
                     {"sectionBaseline", &detail.sectionBaseline}, {"itemHeight", &detail.itemHeight}, {"itemCircle", &detail.itemCircle},
                     {"itemSymbol", &detail.itemSymbol}, {"itemTextSize", &detail.itemTextSize}, {"itemTextX", &detail.itemTextX},
                     {"itemBaseline", &detail.itemBaseline}, {"footerHeight", &detail.footerHeight}, {"footerBaseline", &detail.footerBaseline},
                     {"separatorHeight", &detail.separatorHeight}, {"sliderHeight", &detail.sliderHeight},
                     {"highlightInset", &detail.highlightInset}, {"highlightRadius", &detail.highlightRadius},
                     {"sliderTrackStart", &detail.sliderTrackStart}, {"sliderTrackEndInset", &detail.sliderTrackEndInset},
                     {"sliderIconX", &detail.sliderIconX}, {"sliderIconRightX", &detail.sliderIconRightX}, {"appHeight", &detail.appHeight},
                     {"appIcon", &detail.appIcon}, {"appIconX", &detail.appIconX}, {"appNameX", &detail.appNameX}, {"appTitleSize", &detail.appTitleSize},
                     {"appTitleBaseline", &detail.appTitleBaseline}, {"appNameMin", &detail.appNameMin}, {"appNameMax", &detail.appNameMax},
                     {"appNameGap", &detail.appNameGap}, {"appTrackEndInset", &detail.appTrackEndInset}, {"meterHeight", &detail.meterHeight},
                     {"meterBaseline", &detail.meterBaseline}, {"meterBarY", &detail.meterBarY}, {"meterBar", &detail.meterBar}})
                readF(dj[key], *ptr);
            readI(dj["maxItems"], detail.maxItems);
            readI(dj["maxApps"], detail.maxApps);
        }
        {
            const Json& sj = cc["stats"];
            auto& st = c.stats;
            st.useArgus = sj["useArgus"].type() == Json::Type::Bool && sj["useArgus"].boolean();
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                     {"interval", &st.interval}, {"ringMedium", &st.ringMedium}, {"ringLarge", &st.ringLarge},
                     {"mediumRingY", &st.mediumRingY}, {"mediumLabelBaseline", &st.mediumLabelBaseline}, {"ringWidth", &st.ringWidth},
                     {"ringWidthLarge", &st.ringWidthLarge}, {"ringLabelSize", &st.ringLabelSize}, {"ringValueSize", &st.ringValueSize},
                     {"tempMax", &st.tempMax}, {"hotTemp", &st.hotTemp}, {"menuLabelSize", &st.menuLabelSize},
                     {"menuValueSize", &st.menuValueSize}, {"menuLabelBaseline", &st.menuLabelBaseline},
                     {"menuValueBaseline", &st.menuValueBaseline}, {"menuGap", &st.menuGap}, {"menuLabelOpacity", &st.menuLabelOpacity}})
                readF(sj[key], *ptr);
        }
        readF(cc["trackpadBattery"]["interval"], c.trackpadBattery.interval);
        c.trackpadBattery.interval = std::clamp(c.trackpadBattery.interval, 5.0f, 600.0f);
        readF(cc["tileSymbol"], c.tileSymbol);
        readF(cc["tileTextX"], c.tileTextX);
        readF(cc["titleBaseline"], c.titleBaseline);
        readF(cc["subtitleBaseline"], c.subtitleBaseline);
        readF(cc["sliderTitleX"], c.sliderTitleX);
        readF(cc["sliderTitleBaseline"], c.sliderTitleBaseline);
        readF(cc["trackY"], c.trackY);
        readF(cc["symbolDY"], c.symbolDY);
        readF(cc["trackStart"], c.trackStart);
        readF(cc["trackEndInset"], c.trackEndInset);
        readF(cc["soundTrackStart"], c.soundTrackStart);
        readF(cc["speakerIconX"], c.speakerIconX);
        readF(cc["sliderIconX"], c.sliderIconX);
        readF(cc["sliderIconRightX"], c.sliderIconRightX);
        readF(cc["sliderIconSmall"], c.sliderIconSmall);
        readF(cc["sliderIconBig"], c.sliderIconBig);
        readF(cc["speakerSmall"], c.speakerSmall);
        readF(cc["speakerBig"], c.speakerBig);
        const Json& np = cc["nowPlaying"];
        readF(np["art"], c.npArt);
        readF(np["pad"], c.npPad);
        readF(np["titleBaseline"], c.npTitleBaseline);
        readF(np["controlsY"], c.npControlsY);
        readF(np["skipDX"], c.npSkipDX);
        readF(np["play"], c.npPlay);
        readF(np["skip"], c.npSkip);
        readF(cc["hudWidth"], c.hudWidth);
        readF(cc["hudHeight"], c.hudHeight);
        readF(cc["hudTrack"], c.hudTrack);
        readF(cc["hudHold"], c.hudHold);
        readF(cc["hoverGlow"], c.hoverGlow);
        readF(cc["pressGlow"], c.pressGlow);
        readF(cc["chevronSize"], c.chevronSize);
        readF(cc["chevronRightX"], c.chevronRightX);
        readF(cc["knobWidth"], c.knobWidth);
        readF(cc["knobHeight"], c.knobHeight);
        readF(cc["knobPressWidth"], c.knobPressWidth);
        readF(cc["knobPressHeight"], c.knobPressHeight);
        readF(cc["knobPressRadius"], c.knobPressRadius);
        readF(cc["knobGlowDy"], c.knobGlowDy);
        readF(cc["knobPressDim"], c.knobPressDim);
        readF(cc["hudRadius"], c.hudRadius);
        readF(cc["hudTitleSize"], c.hudTitleSize);
        const Json& hud = cc["hud"];
        readF(hud["titleX"], c.hudTitleX);
        readF(hud["titleBaseline"], c.hudTitleBaseline);
        readF(hud["trackY"], c.hudTrackY);
        readF(hud["trackStart"], c.hudTrackStart);
        readF(hud["trackEndInset"], c.hudTrackEndInset);
        readF(hud["iconX"], c.hudIconX);
        readF(hud["iconRightX"], c.hudIconRightX);
        readF(hud["icon"], c.hudIcon);
        readF(hud["dotsDY"], c.hudDotsDY);
        for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                 {"mediumIconX", &c.mediumIconX}, {"mediumSymbol", &c.mediumSymbol}, {"mediumTitleX", &c.mediumTitleX},
                 {"mediumTitleSize", &c.mediumTitleSize}, {"mediumTitleLine", &c.mediumTitleLine}, {"mediumTitleRight", &c.mediumTitleRight}, {"largeSymbolX", &c.largeSymbolX},
                 {"largeSymbolY", &c.largeSymbolY}, {"largeSymbol", &c.largeSymbol}, {"largeTitleX", &c.largeTitleX},
                 {"largeTitleBaseline", &c.largeTitleBaseline}, {"largeTitleLine", &c.largeTitleLine},
                 {"compactTitleX", &c.compactTitleX}, {"compactTitleBaseline", &c.compactTitleBaseline},
                 {"compactTrackStart", &c.compactTrackStart}, {"compactTrackEndInset", &c.compactTrackEndInset},
                 {"compactIconX", &c.compactIconX}, {"compactButtonX", &c.compactButtonX}, {"compactButtonY", &c.compactButtonY},
                 {"batterySymbol", &c.batterySymbol}, {"batteryTextSize", &c.batteryTextSize}})
            readF(cc.at(std::string("sizes.") + key), *ptr);
        {
            const Json& ej = cc["edit"];
            readF(ej["badgeSize"], c.badgeSize);
            readF(ej["badgeOffset"], c.badgeOffset);
            readF(ej["badgeMinusWidth"], c.badgeMinusWidth);
            readF(ej["badgeMinusHeight"], c.badgeMinusHeight);
            readColor(ej["badgeFill"], c.badgeFill);
            readColor(ej["badgeGlyph"], c.badgeGlyph);
            readI(ej["rows"], c.editRows);
            readF(ej["dim"], c.editDim);
            readF(ej["liftScale"], c.liftScale);
            readF(ej["dropOpacity"], c.dropOpacity);
            readF(ej["slotOpacity"], c.slotOpacity);
            c.editRows = std::clamp(c.editRows, 1, 16);
            c.editDim = std::clamp(c.editDim, 0.0f, 0.6f);
        }
        c.columns = std::clamp(c.columns, 2, 8);
        if (cc["modules"].isArray()) {
            // Модуль — строка (id, место — по порядку) или объект { "id", "size", "col", "row" }
            c.modules.clear();
            for (auto& mj : cc["modules"].items()) {
                ModuleSlot s;
                if (mj.isString()) {
                    s.id = mj.str();
                } else if (mj.isObject() && mj["id"].isString()) {
                    s.id = mj["id"].str();
                    s.size = mj["size"].str("");
                    readI(mj["col"], s.col);
                    readI(mj["row"], s.row);
                }
                if (!s.id.empty()) c.modules.push_back(std::move(s));
            }
        }

        {
            const Json& gj = t["gallery"];
            auto& g = th.gallery;
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                     {"width", &g.width}, {"height", &g.height}, {"radius", &g.radius}, {"topFraction", &g.topFraction},
                     {"screenMargin", &g.screenMargin}, {"sidebarWidth", &g.sidebarWidth}, {"searchX", &g.searchX},
                     {"searchY", &g.searchY}, {"searchWidth", &g.searchWidth}, {"searchHeight", &g.searchHeight},
                     {"searchIconX", &g.searchIconX}, {"searchTextX", &g.searchTextX}, {"focusRing", &g.focusRing},
                     {"itemX", &g.itemX}, {"itemTop", &g.itemTop}, {"itemWidth", &g.itemWidth}, {"itemHeight", &g.itemHeight},
                     {"itemRadius", &g.itemRadius}, {"itemIcon", &g.itemIcon}, {"itemIconX", &g.itemIconX},
                     {"itemTextX", &g.itemTextX}, {"itemTextSize", &g.itemTextSize}, {"scrollbarWidth", &g.scrollbarWidth},
                     {"sidebarScrollbarX", &g.sidebarScrollbarX}, {"sidebarScrollbarTop", &g.sidebarScrollbarTop},
                     {"contentScrollbarRight", &g.contentScrollbarRight}, {"contentScrollbarTop", &g.contentScrollbarTop},
                     {"headerX", &g.headerX}, {"gridX", &g.gridX}, {"headerSize", &g.headerSize}, {"firstBaseline", &g.firstBaseline},
                     {"headerToTiles", &g.headerToTiles}, {"captionSize", &g.captionSize}, {"captionLine", &g.captionLine},
                     {"captionBaseline", &g.captionBaseline}, {"captionToDivider", &g.captionToDivider},
                     {"dividerToHeader", &g.dividerToHeader}, {"dividerRight", &g.dividerRight}, {"barTop", &g.barTop},
                     {"hintX", &g.hintX}, {"hintSize", &g.hintSize}, {"hintBaseline", &g.hintBaseline}, {"hintLine", &g.hintLine},
                     {"doneWidth", &g.doneWidth}, {"doneHeight", &g.doneHeight}, {"doneRight", &g.doneRight},
                     {"doneBottom", &g.doneBottom}, {"doneTextSize", &g.doneTextSize}, {"badgeSize", &g.badgeSize},
                     {"badgeOffset", &g.badgeOffset}})
                readF(gj[key], *ptr);
            readI(gj["columns"], g.columns);
            readColor(gj["doneColor"], g.doneColor);
            readColor(gj["addBadge"], g.addBadge);
            readColor(gj["selection"], g.selection);
            readColor(gj["separator"], g.separator);
            readColor(gj["scrollKnob"], g.scrollKnob);
            readColor(gj["scrollTrack"], g.scrollTrack);
            readColor(gj["label"], g.label);
            g.columns = std::clamp(g.columns, 2, 12);
            g.width = std::clamp(g.width, 400.0f, 1600.0f);
            g.height = std::clamp(g.height, 300.0f, 1600.0f);
        }
        {
            const Json& dj = t["desktopWindows"];
            auto& dw = th.desktopWindows;
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                     {"titleHeight", &dw.titleHeight}, {"traffic", &dw.traffic}, {"trafficPitch", &dw.trafficPitch}, {"trafficX", &dw.trafficX},
                     {"trafficY", &dw.trafficY}, {"trafficGrayDark", &dw.trafficGrayDark}, {"trafficGrayLight", &dw.trafficGrayLight},
                     {"titleSize", &dw.titleSize}, {"radius", &dw.radius}, {"panelTitleHeight", &dw.panelTitleHeight},
                     {"panelTitleSize", &dw.panelTitleSize}, {"infoWidth", &dw.infoWidth}, {"infoPad", &dw.infoPad}, {"infoIcon", &dw.infoIcon},
                     {"infoHeader", &dw.infoHeader}, {"infoSectionHeight", &dw.infoSectionHeight}, {"infoSectionSize", &dw.infoSectionSize},
                     {"infoLabelColumn", &dw.infoLabelColumn}, {"infoTextSize", &dw.infoTextSize}, {"infoLine", &dw.infoLine},
                     {"infoPreview", &dw.infoPreview}, {"infoTableRow", &dw.infoTableRow}, {"viewWidth", &dw.viewWidth}, {"viewPad", &dw.viewPad},
                     {"viewTextSize", &dw.viewTextSize}, {"viewPopupRow", &dw.viewPopupRow}, {"viewSliderRow", &dw.viewSliderRow},
                     {"viewCheckRow", &dw.viewCheckRow}, {"viewPopupX", &dw.viewPopupX}, {"viewSliderLeft", &dw.viewSliderLeft},
                     {"viewSliderRight", &dw.viewSliderRight}, {"viewKnobWidth", &dw.viewKnobWidth}, {"viewKnobHeight", &dw.viewKnobHeight},
                     {"viewKnobPressWidth", &dw.viewKnobPressWidth}, {"viewKnobPressHeight", &dw.viewKnobPressHeight},
                     {"viewKnobPressRadius", &dw.viewKnobPressRadius}, {"viewKnobGlowDy", &dw.viewKnobGlowDy},
                     {"viewTicks", &dw.viewTicks}, {"viewTickOffset", &dw.viewTickOffset}, {"viewSmallDoc", &dw.viewSmallDoc},
                     {"viewSmallDocX", &dw.viewSmallDocX}, {"viewBigDoc", &dw.viewBigDoc}, {"viewBigDocRight", &dw.viewBigDocRight},
                     {"quickLook", &dw.quickLook}, {"quickLookScreen", &dw.quickLookScreen}, {"aboutWidth", &dw.aboutWidth},
                     {"aboutTop", &dw.aboutTop}, {"aboutImageTop", &dw.aboutImageTop}, {"aboutImageWidth", &dw.aboutImageWidth},
                     {"aboutTitleSize", &dw.aboutTitleSize}, {"aboutTitleBaseline", &dw.aboutTitleBaseline},
                     {"aboutSubtitleSize", &dw.aboutSubtitleSize}, {"aboutSubtitleBaseline", &dw.aboutSubtitleBaseline},
                     {"aboutTitleInset", &dw.aboutTitleInset}, {"aboutTitleMinScale", &dw.aboutTitleMinScale},
                     {"aboutTextSize", &dw.aboutTextSize}, {"aboutLabelRight", &dw.aboutLabelRight}, {"aboutValueX", &dw.aboutValueX}, {"aboutValueRight", &dw.aboutValueRight},
                     {"aboutFirstBaseline", &dw.aboutFirstBaseline}, {"aboutLine", &dw.aboutLine}, {"aboutRowGap", &dw.aboutRowGap},
                     {"aboutButtonGap", &dw.aboutButtonGap}, {"aboutButtonHeight", &dw.aboutButtonHeight},
                     {"aboutButtonTextSize", &dw.aboutButtonTextSize}, {"aboutButtonPadH", &dw.aboutButtonPadH},
                     {"aboutButtonRadius", &dw.aboutButtonRadius}, {"aboutCopyrightSize", &dw.aboutCopyrightSize},
                     {"aboutCopyrightTop", &dw.aboutCopyrightTop}, {"aboutCopyrightLine", &dw.aboutCopyrightLine},
                     {"aboutBottom", &dw.aboutBottom},
                     {"rimTopDark", &dw.rimTopDark}, {"rimSideDark", &dw.rimSideDark}, {"outlineDark", &dw.outlineDark},
                     {"rimTopLight", &dw.rimTopLight}, {"rimSideLight", &dw.rimSideLight}, {"outlineLight", &dw.outlineLight},
                     {"aboutBlur", &dw.aboutBlur}, {"aboutRefresh", &dw.aboutRefresh}, {"shadowLight", &dw.shadowLight}})
                readF(dj[key], *ptr);
            for (auto [key, arr, n] : std::initializer_list<std::tuple<const char*, float*, size_t>>{
                     {"aboutLabDark", dw.aboutLabDark, 5}, {"aboutLabLight", dw.aboutLabLight, 5}, {"shadow", dw.shadow, 4}})
                if (const Json& a = dj[key]; a.isArray() && a.size() >= n)
                    for (size_t i = 0; i < n; ++i) arr[i] = (float)a[i].num(arr[i]);
            dw.viewTicks = std::clamp(std::round(dw.viewTicks), 2.0f, 40.0f);
        }

        const Json& sp = t["spotlight"];
        auto& s = th.spotlight;
        for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                 {"width", &s.width}, {"barHeight", &s.barHeight}, {"top", &s.top}, {"radius", &s.radius},
                 {"iconX", &s.iconX}, {"iconSize", &s.iconSize}, {"textX", &s.textX}, {"fontSize", &s.fontSize},
                 {"fontTracking", &s.fontTracking}, {"caretHeight", &s.caretHeight}, {"caretDx", &s.caretDx}, {"caretDy", &s.caretDy},
                 {"liquidSmooth", &s.liquidSmooth}, {"liquidSmoothBack", &s.liquidSmoothBack}, {"liquidStart", &s.liquidStart},
                 {"liquidOffset", &s.liquidOffset}, {"liquidCompress", &s.liquidCompress}, {"liquidDepth", &s.liquidDepth},
                 {"liquidRamp", &s.liquidRamp}, {"glyphBlur", &s.glyphBlur},
                 {"appsWidth", &s.appsWidth}, {"appsHeight", &s.appsHeight}, {"scroller", &s.scroller},
                 {"scrollerKnob", &s.scrollerKnob}, {"scrollerInset", &s.scrollerInset}, {"scrollerMinKnob", &s.scrollerMinKnob},
                 {"scrollerAlpha", &s.scrollerAlpha},
                 {"vibrantLabel", &s.vibrantLabel}, {"vibrantSecondary", &s.vibrantSecondary}, {"vibrantTertiary", &s.vibrantTertiary},
                 {"vibrantSeparator", &s.vibrantSeparator}, {"vibrantChip", &s.vibrantChip}, {"vibrantChipFill", &s.vibrantChipFill},
                 {"vibrantToken", &s.vibrantToken}, {"vibrantKeycap", &s.vibrantKeycap}, {"vibrantCompletion", &s.vibrantCompletion},
                 {"rowHeight", &s.rowHeight}, {"rowIcon", &s.rowIcon}, {"rowIconX", &s.rowIconX}, {"rowTextX", &s.rowTextX},
                 {"titleSize", &s.titleSize}, {"subtitleSize", &s.subtitleSize}, {"detailSize", &s.detailSize},
                 {"titleY", &s.titleY}, {"subtitleY", &s.subtitleY}, {"listPad", &s.listPad}, {"separatorInset", &s.separatorInset},
                 {"selectionInset", &s.selectionInset}, {"selectionInsetRight", &s.selectionInsetRight}, {"selectionRadius", &s.selectionRadius},
                 {"vibrantSelection", &s.vibrantSelection}, {"resultsGap", &s.resultsGap}, {"resultsMaxHeight", &s.resultsMaxHeight},
                 {"completionHeight", &s.completionHeight}, {"completionRadius", &s.completionRadius}, {"completionAlpha", &s.completionAlpha},
                 {"completionPad", &s.completionPad}, {"completionHint", &s.completionHint}, {"topIcon", &s.topIcon}, {"topIconRight", &s.topIconRight},
                 {"selectionAlpha", &s.selectionAlpha}, {"buttonSize", &s.buttonSize}, {"buttonGap", &s.buttonGap},
                 {"buttonIcon", &s.buttonIcon}, {"keycapSize", &s.keycapSize}, {"keycapBox", &s.keycapBox},
                 {"keycapGap", &s.keycapGap}, {"keycapRight", &s.keycapRight}, {"keycapRadius", &s.keycapRadius},
                 {"keycapAlpha", &s.keycapAlpha}, {"browseHeight", &s.browseHeight}, {"browseInset", &s.browseInset},
                 {"modeIconSize", &s.modeIconSize}, {"modeIconX", &s.modeIconX}, {"menuButton", &s.menuButton},
                 {"menuButtonRight", &s.menuButtonRight}, {"contentTop", &s.contentTop}, {"appsContentTop", &s.appsContentTop},
                 {"chipHeight", &s.chipHeight}, {"chipTop", &s.chipTop}, {"chipBelow", &s.chipBelow}, {"chipSize", &s.chipSize},
                 {"chipPadH", &s.chipPadH}, {"chipGap", &s.chipGap},
                 {"chipEdge", &s.chipEdge}, {"tokenHeight", &s.tokenHeight}, {"tokenRadius", &s.tokenRadius}, {"tokenPadH", &s.tokenPadH},
                 {"tokenGap", &s.tokenGap}, {"tokenAlpha", &s.tokenAlpha}, {"tokenX", &s.tokenX},
                 {"chipRadius", &s.chipRadius}, {"chipMinWidth", &s.chipMinWidth}, {"chipAlpha", &s.chipAlpha}, {"chipAlphaDark", &s.chipAlphaDark},
                 {"sectionSize", &s.sectionSize}, {"sectionHeight", &s.sectionHeight}, {"gridInset", &s.gridInset},
                 {"appIcon", &s.appIcon}, {"appRow", &s.appRow}, {"appIconY", &s.appIconY}, {"appLabelY", &s.appLabelY},
                 {"appLabelSize", &s.appLabelSize}, {"appSepAbove", &s.appSepAbove}, {"appSepBelow", &s.appSepBelow}, {"appSepInset", &s.appSepInset},
                 {"thumbSize", &s.thumbSize}, {"fileRow", &s.fileRow}, {"thumbY", &s.thumbY}, {"fileLabelY", &s.fileLabelY},
                 {"fileLabelLine", &s.fileLabelLine}, {"fileLabelSize", &s.fileLabelSize}, {"thumbRadius", &s.thumbRadius}, {"thumbShadow", &s.thumbShadow}, {"badgeSize", &s.badgeSize}, {"badgeInset", &s.badgeInset}, {"fileSepAbove", &s.fileSepAbove},
                 {"fileSepBelow", &s.fileSepBelow}, {"listRow", &s.listRow}, {"listIcon", &s.listIcon},
                 {"listIconX", &s.listIconX}, {"listTextX", &s.listTextX}, {"listTitleSize", &s.listTitleSize},
                 {"listSubtitleSize", &s.listSubtitleSize}, {"listTitleY", &s.listTitleY}, {"listSubtitleY", &s.listSubtitleY},
                 {"listHeader", &s.listHeader}, {"listHeaderY", &s.listHeaderY}, {"copyButton", &s.copyButton},
                 {"copyButtonRight", &s.copyButtonRight}, {"copyIcon", &s.copyIcon}, {"copyAlpha", &s.copyAlpha},
                 {"quickKeysHeight", &s.quickKeysHeight}, {"quickKeysSize", &s.quickKeysSize}, {"quickKeysPadH", &s.quickKeysPadH},
                 {"quickKeysRadius", &s.quickKeysRadius}, {"quickKeysAlpha", &s.quickKeysAlpha}})
            readF(sp[key], *ptr);
        readI(sp["maxRows"], s.maxRows);
        readI(sp["gridColumns"], s.gridColumns);
        s.gridColumns = std::clamp(s.gridColumns, 2, 8);
        readI(sp["appsColumns"], s.appsColumns);
        readI(sp["appLabelWeight"], s.appLabelWeight);
        s.appLabelWeight = std::clamp(s.appLabelWeight, 100, 900);
        s.appsColumns = std::clamp(s.appsColumns, 2, 10);
        s.liquidStart = std::clamp(s.liquidStart, 0.2f, 1.0f);
        s.liquidCompress = std::clamp(s.liquidCompress, 0.0f, 1.0f);
        s.appsList = sp["appsView"].str("icons") == "list";
        s.filesList = sp["filesView"].str("icons") == "list";
        readI(sp["quickKeysMax"], s.quickKeysMax);
        s.quickKeysMax = std::clamp(s.quickKeysMax, 1, 32);
        s.quickKeys.clear();
        for (const auto& [target, keys] : sp["quickKeys"].fields())
            if (keys.isString() && !keys.str().empty()) s.quickKeys.push_back({widen(target), widen(keys.str())});
        if (sp["hotkey"].isString()) th.spotlightHotkey = widen(sp["hotkey"].str());
        {
            const Json& res = sp["results"];
            auto& r = th.spotlightResults;
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, bool*>>{
                     {"apps", &r.apps}, {"settings", &r.settings}, {"actions", &r.actions}, {"folders", &r.folders}, {"files", &r.files}, {"calc", &r.calc}})
                if (!res[key].isNull()) *ptr = res[key].boolean(*ptr);
        }
        s.commands=sp["commands"].boolean(true);
        s.activityHistory=sp["activityHistory"].boolean(true);
        s.resultTools=sp["resultTools"].boolean(true);
        s.smartFiles=sp["smartFiles"].boolean(true);
        s.maxRows = std::clamp(s.maxRows, 1, 60);
        s.rowHeight=std::clamp(s.rowHeight,42.f,92.f);
        s.resultsMaxHeight=std::clamp(s.resultsMaxHeight,260.f,780.f);
        s.appsHeight=std::clamp(s.appsHeight,320.f,880.f);
        s.browseHeight=std::clamp(s.browseHeight,320.f,880.f);
        s.appsWidth=std::clamp(s.appsWidth,460.f,1240.f);
        s.width=std::clamp(s.width,480.f,1000.f);
        s.top=std::clamp(s.top,0.f,.8f);

        const Json& as = t["appSwitcher"];
        auto& sw = th.appSwitcher;
        if (!as["enabled"].isNull()) sw.enabled = as["enabled"].boolean(sw.enabled);
        for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                 {"cell", &sw.cell}, {"cellRadius", &sw.cellRadius}, {"gap", &sw.gap}, {"padding", &sw.padding},
                 {"cornerExponent", &sw.cornerExponent}, {"icon", &sw.icon}, {"labelSize", &sw.labelSize},
                 {"labelBaseline", &sw.labelBaseline}, {"highlight", &sw.highlight}, {"screenMargin", &sw.screenMargin},
                 {"minCell", &sw.minCell}})
            readF(as[key], *ptr);
        sw.cell = std::max(16.0f, sw.cell);
        sw.minCell = std::clamp(sw.minCell, 16.0f, sw.cell);
        sw.cornerExponent = std::clamp(sw.cornerExponent, 1.0f, 8.0f);

        const Json& ae = t["appExpose"];
        auto& ax = th.appExpose;
        for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                 {"marginTop", &ax.marginTop}, {"marginX", &ax.marginX}, {"rowGap", &ax.rowGap}, {"columnGap", &ax.columnGap},
                 {"labelGap", &ax.labelGap}, {"labelSize", &ax.labelSize}, {"bottomGap", &ax.bottomGap}, {"maxScale", &ax.maxScale},
                 {"stripHeight", &ax.stripHeight}, {"stripThumbWidth", &ax.stripThumbWidth}, {"stripThumbHeight", &ax.stripThumbHeight},
                 {"stripPitch", &ax.stripPitch}, {"stripThumbCenter", &ax.stripThumbCenter}, {"stripLabelGap", &ax.stripLabelGap},
                 {"borderWidth", &ax.borderWidth}, {"borderOffset", &ax.borderOffset}, {"windowRadius", &ax.windowRadius},
                 {"shadowSize", &ax.shadowSize}, {"shadowOpacity", &ax.shadowOpacity}})
            readF(ae[key], *ptr);
        ax.maxScale = std::clamp(ax.maxScale, 0.1f, 1.0f);

        const Json& tp = t["trayPopup"];
        auto& tr = th.trayPopup;
        for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                 {"padding", &tr.padding}, {"radius", &tr.radius}, {"offsetY", &tr.offsetY}, {"screenMargin", &tr.screenMargin},
                 {"emptyFont", &tr.emptyFont}, {"emptyPadding", &tr.emptyPadding}, {"tooltipGap", &tr.tooltipGap},
                 {"tooltipFont", &tr.tooltipFont}, {"tooltipPaddingH", &tr.tooltipPaddingH}, {"tooltipPaddingV", &tr.tooltipPaddingV},
                 {"tooltipMaxWidth", &tr.tooltipMaxWidth}, {"chevronSymbol", &tr.chevronSymbol}})
            readF(tp[key], *ptr);
        readI(tp["maxColumns"], tr.maxColumns);
        if (tp["icons"].isString()) {
            const std::string v = tp["icons"].str();
            tr.icons = v == "monochrome" ? TrayPopupTheme::Icons::Monochrome : v == "color" ? TrayPopupTheme::Icons::Color
                                                                                           : TrayPopupTheme::Icons::MenuBar;
        }
        tr.maxColumns = std::clamp(tr.maxColumns, 1, 40);

        {
            const Json& sj = t["settings"];
            auto& sg = th.settings;
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                     {"width", &sg.width}, {"height", &sg.height}, {"radius", &sg.radius}, {"zoomMargin", &sg.zoomMargin},
                     {"inset", &sg.inset}, {"sidebarWidth", &sg.sidebarWidth}, {"sidebarRadius", &sg.sidebarRadius},
                     {"traffic", &sg.traffic}, {"trafficPitch", &sg.trafficPitch}, {"trafficInset", &sg.trafficInset},
                     {"searchTop", &sg.searchTop}, {"searchHeight", &sg.searchHeight}, {"searchInset", &sg.searchInset},
                     {"searchIconX", &sg.searchIconX}, {"searchTextX", &sg.searchTextX}, {"itemGap", &sg.itemGap},
                     {"itemHeight", &sg.itemHeight}, {"itemInset", &sg.itemInset}, {"itemRadius", &sg.itemRadius},
                     {"itemIcon", &sg.itemIcon}, {"itemIconX", &sg.itemIconX}, {"itemTextGap", &sg.itemTextGap},
                     {"itemGroupGap", &sg.itemGroupGap}, {"navWidth", &sg.navWidth}, {"navHeight", &sg.navHeight},
                     {"navGap", &sg.navGap}, {"titleGap", &sg.titleGap}, {"titleSize", &sg.titleSize},
                     {"contentInset", &sg.contentInset}, {"contentTop", &sg.contentTop}, {"rowHeight", &sg.rowHeight},
                     {"iconRowHeight", &sg.iconRowHeight}, {"rowInset", &sg.rowInset}, {"groupRadius", &sg.groupRadius},
                     {"groupGap", &sg.groupGap}, {"sectionGap", &sg.sectionGap}, {"sectionBaseline", &sg.sectionBaseline},
                     {"textSize", &sg.textSize}, {"textPadV", &sg.textPadV}, {"switchWidth", &sg.switchWidth},
                     {"switchHeight", &sg.switchHeight}, {"switchKnob", &sg.switchKnob}, {"checkSize", &sg.checkSize},
                     {"checkRadius", &sg.checkRadius}, {"checkX", &sg.checkX}, {"rowIcon", &sg.rowIcon}, {"rowIconX", &sg.rowIconX},
                     {"rowTextX", &sg.rowTextX}, {"buttonHeight", &sg.buttonHeight}, {"buttonRadius", &sg.buttonRadius},
                     {"buttonPadH", &sg.buttonPadH}, {"popupCircle", &sg.popupCircle}, {"popupGap", &sg.popupGap},
                     {"segmentHeight", &sg.segmentHeight}, {"segmentPadH", &sg.segmentPadH}, {"sliderWidth", &sg.sliderWidth},
                     {"sliderTrack", &sg.sliderTrack}, {"sliderKnobW", &sg.sliderKnobW}, {"sliderKnobH", &sg.sliderKnobH}})
                readF(sj[key], *ptr);
            readColor(sj["trafficRed"], sg.trafficRed);
            readColor(sj["trafficYellow"], sg.trafficYellow);
            readColor(sj["trafficGreen"], sg.trafficGreen);
            readColor(sj["trafficRedRim"], sg.trafficRedRim);
            readColor(sj["trafficYellowRim"], sg.trafficYellowRim);
            readColor(sj["trafficGreenRim"], sg.trafficGreenRim);
            sg.width = std::clamp(sg.width, 480.0f, 1400.0f);
            sg.height = std::clamp(sg.height, 360.0f, 1400.0f);
        }
        // «Системные настройки» (src/settings): размеры, цвета и материалы стекла — колонка окна под боковой панелью
        // и сама плавающая боковая панель (по умолчанию — материалы окна галереи)
        th.prefs.read(t["prefs"]);
        th.frame.read(t["frame"]);
        th.prefsColumnGlassDark = th.windowGlassDark;
        th.prefsColumnGlassLight = th.windowGlassLight;
        readGlass(t.at("glass.prefsColumn.dark"), th.prefsColumnGlassDark);
        readGlass(t.at("glass.prefsColumn.light"), th.prefsColumnGlassLight);
        th.prefsSidebarGlassDark = th.windowSidebarGlassDark;
        th.prefsSidebarGlassLight = th.windowSidebarGlassLight;
        readGlass(t.at("glass.prefsSidebar.dark"), th.prefsSidebarGlassDark);
        readGlass(t.at("glass.prefsSidebar.light"), th.prefsSidebarGlassLight);
        th.prefsColumnGlassDarkInactive = th.prefsColumnGlassDark;
        th.prefsColumnGlassLightInactive = th.prefsColumnGlassLight;
        th.prefsSidebarGlassDarkInactive = th.prefsSidebarGlassDark;
        th.prefsSidebarGlassLightInactive = th.prefsSidebarGlassLight;
        readGlass(t.at("glass.prefsColumn.darkInactive"), th.prefsColumnGlassDarkInactive);
        readGlass(t.at("glass.prefsColumn.lightInactive"), th.prefsColumnGlassLightInactive);
        readGlass(t.at("glass.prefsSidebar.darkInactive"), th.prefsSidebarGlassDarkInactive);
        readGlass(t.at("glass.prefsSidebar.lightInactive"), th.prefsSidebarGlassLightInactive);
        th.prefsWindowGlassDark = th.prefsWindowGlassLight = GlassStyle{};
        th.prefsWindowGlassDark.labScale = th.prefsWindowGlassLight.labScale = 0; // без «lab» — ровный фон windowGlass
        readGlass(t.at("glass.prefsWindow.dark"), th.prefsWindowGlassDark);
        readGlass(t.at("glass.prefsWindow.light"), th.prefsWindowGlassLight);

        const Json& st = t["stack"];
        auto& sk = th.stack;
        for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                 {"cell", &sk.cell}, {"icon", &sk.icon}, {"radius", &sk.radius}, {"headerHeight", &sk.headerHeight},
                 {"labelSize", &sk.labelSize}, {"gap", &sk.gap}})
            readF(st[key], *ptr);
        readI(st["columns"], sk.columns);
        readI(st["maxRows"], sk.maxRows);
        readI(st["maxItems"], sk.maxItems);
        sk.columns = std::clamp(sk.columns, 2, 10);
        sk.maxRows = std::clamp(sk.maxRows, 1, 10);
        sk.maxItems = std::clamp(sk.maxItems, 1, 500);
        {
            const Json& wp = t["windowPreview"];
            auto& w = th.windowPreview;
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                     {"pictureHeight", &w.pictureHeight}, {"pictureWidth", &w.pictureWidth}, {"minAspect", &w.minAspect},
                     {"maxAspect", &w.maxAspect}, {"padding", &w.padding}, {"cellPadding", &w.cellPadding}, {"gap", &w.gap},
                     {"pictureRadius", &w.pictureRadius}, {"cornerExponent", &w.cornerExponent}, {"labelGap", &w.labelGap},
                     {"labelSize", &w.labelSize}, {"labelHeight", &w.labelHeight}, {"highlight", &w.highlight},
                     {"labelDim", &w.labelDim}, {"shadowSize", &w.shadowSize}, {"shadowOpacity", &w.shadowOpacity},
                     {"outline", &w.outline}, {"closeSize", &w.closeSize}, {"closeSymbol", &w.closeSymbol},
                     {"minimizedOpacity", &w.minimizedOpacity}, {"gapToDock", &w.gapToDock}, {"screenMargin", &w.screenMargin},
                     {"minScale", &w.minScale}, {"aimSlack", &w.aimSlack}, {"aimStep", &w.aimStep}})
                readF(wp[key], *ptr);
            readI(wp["maxCards"], w.maxCards);
            readI(wp["refreshMs"], w.refreshMs);
            w.maxCards = std::clamp(w.maxCards, 1, 30);
            w.refreshMs = std::clamp(w.refreshMs, 0, 1000);
            w.pictureHeight = std::clamp(w.pictureHeight, 40.0f, 400.0f);
            w.pictureWidth = std::clamp(w.pictureWidth, 60.0f, 500.0f);
            w.minAspect = std::clamp(w.minAspect, 0.2f, 1.0f);
            w.maxAspect = std::clamp(w.maxAspect, 1.0f, 5.0f);
            w.minScale = std::clamp(w.minScale, 0.2f, 1.0f);
        }

        {
            const Json& is = t["island"];
            auto& i = th.island;
            readB(is["enabled"], i.enabled);
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, std::string*>>{
                     {"idle", &i.idle}, {"openOn", &i.openOn}, {"monitor", &i.monitor}, {"size", &i.size}, {"shelfMode", &i.shelfMode},
                     {"captureSaveTo", &i.captureSaveTo}, {"capturePrivacy", &i.capturePrivacy},
                     {"recordFormat", &i.recordFormat}})
                if (is[key].isString()) *ptr = is[key].str();
            if (is["hotkey"].isString()) i.hotkey = widen(is["hotkey"].str());
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, bool*>>{
                     {"media", &i.media}, {"notifications", &i.notifications}, {"notifyPreview", &i.notifyPreview}, {"notifyReply", &i.notifyReply}, {"shelf", &i.shelf},
                     {"shelfPersist", &i.shelfPersist}, {"shelfShake",&i.shelfShake}, {"shelfNotes",&i.shelfNotes}, {"timer", &i.timer}, {"hudVolume", &i.hudVolume}, {"hudKeyboard", &i.hudKeyboard},
                     {"showThird",&i.showThird}, {"downloadHistory",&i.downloadHistory}, {"downloadSpeed",&i.downloadSpeed},
                     {"audioEvents",&i.audioEvents}, {"networkEvents",&i.networkEvents},
                     {"downloads", &i.downloads}, {"screenshots", &i.screenshots}, {"charging", &i.charging}, {"privacy", &i.privacy},
                     {"split", &i.split}, {"sounds", &i.sounds}, {"peekOnTrackChange", &i.peekOnTrackChange},
                     {"replaceBanners", &i.replaceBanners}, {"replaceVolumeOsd", &i.replaceVolumeOsd}, {"captureKeys", &i.captureKeys},
                     {"captureCursor", &i.captureCursor}, {"captureLoupe", &i.captureLoupe},
                     {"recordAudio", &i.recordAudio}, {"recordMic", &i.recordMic}})
                readB(is[key], *ptr);
        auto optIn=[&](const char* key){return is[key].type()==Json::Type::Bool && is[key].boolean();};
        i.steamDownloads=optIn("steamDownloads");
        i.usbEvents=optIn("usbEvents");
        i.bluetoothEvents=optIn("bluetoothEvents");
        i.gamepadEvents=optIn("gamepadEvents");
        i.shelfLifetime=is["shelfLifetime"].str("never");
        if(i.shelfLifetime!="hour" && i.shelfLifetime!="day" && i.shelfLifetime!="week") i.shelfLifetime="never";
        i.priority=is["priority"].str("auto");
        if (i.priority!="timer" && i.priority!="media" && i.priority!="download") i.priority="auto";
        i.focusUntil = focus::parse(is["focusUntil"].num());
            if (is["notifyBlocked"].isArray())
                for (const Json& a : is["notifyBlocked"].items())
                    if (a.isString()) i.notifyBlocked.push_back(widen(a.str()));
            readColor(is["orange"], i.orange);
            readColor(is["green"], i.green);
            readColor(is["red"], i.red);
            readColor(is["blue"], i.blue);
            readColor(is["timerOrange"], i.timerOrange);
            readColor(is["rulerLit"], i.rulerLit);
            readColor(is["rulerHaloColor"], i.rulerHaloColor);
            i.eachFloat([&](const char* key, float& v) { readF(is[key], v); });
            i.shelfHeight=std::max(i.shelfHeight,i.contentTop+i.tileIcon+2*i.tilePad+i.tileName+2*i.tileLine+50.f);
            i.waveBars = std::clamp(i.waveBars, 1.0f, 9.0f);
        }
        {
            const Json& mk = t["markup"];
            th.markup.eachFloat([&](const char* key, float& v) { readF(mk[key], v); });
        }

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
        readF(mb["spotlightSymbol"], b.spotlightSymbol);
        readF(mb["controlCenterSymbol"], b.controlCenterSymbol);
        if (mb["trayIcons"].isString()) b.trayMonochrome = mb["trayIcons"].str() != "color";
        readF(mb["trayDetail"], b.trayDetail);
        readF(mb["trayIconSize"], b.trayIconSize);
        b.trayDetail = std::clamp(b.trayDetail, 0.0f, 1.0f);
        readF(mb["highlightHeight"], b.highlightHeight);
        readF(mb["highlightRadius"], b.highlightRadius);
        readF(mb["activePaddingH"], b.activePaddingH);
        b.glassBackground = mb["background"].str("transparent") == "glass";
        readF(mb["textShadow"], b.textShadow);
        readF(mb["highlightOnLight"], b.highlightOnLight);
        readF(mb["highlightOnDark"], b.highlightOnDark);
        readF(mb["topGradient"], b.topGradient);
        readF(mb["topGradientHeight"], b.topGradientHeight);
        readF(mb["darkTextAbove"], b.darkTextAbove);
        readF(mb["lightTextBelow"], b.lightTextBelow);
        readF(mb["textToneJump"], b.textToneJump);
        readF(mb["immersiveSample"], b.immersiveSample);
        readF(mb["immersiveRows"], b.immersiveRows);
        readF(mb["immersiveSpread"], b.immersiveSpread);
        readF(mb["immersiveReject"], b.immersiveReject);
        b.immersiveSample = std::clamp(b.immersiveSample, 0.0f, 16.0f);
        b.immersiveRows = std::clamp(b.immersiveRows, 1.0f, 12.0f);
        b.immersiveSpread = std::clamp(b.immersiveSpread, 0.0f, 96.0f);
        b.immersiveReject = std::clamp(b.immersiveReject, 0.0f, 1.0f);
        const auto& cap = mb["caption"];
        readF(cap["icon"], b.caption.icon);
        readF(cap["close"], b.caption.close);
        readF(cap["group"], b.caption.group);
        readF(cap["clearance"], b.caption.clearance);
        b.caption.icon = std::clamp(b.caption.icon, 0.f, 96.f);
        b.caption.close = std::clamp(b.caption.close, 0.f, 192.f);
        b.caption.group = std::clamp(b.caption.group, b.caption.close, 320.f);
        b.caption.clearance = std::clamp(b.caption.clearance, 0.f, 24.f);
        b.trayTemplateMono = mb["trayTemplateMono"].boolean(b.trayTemplateMono);
        if (mb["dateFormat"].isString()) b.dateFormat = widen(mb["dateFormat"].str());
        if (mb["dateLocale"].isString()) b.dateLocale = widen(mb["dateLocale"].str());
        readB(mb["allMonitors"], b.allMonitors);
        if (mb["recentItems"].isNumber()) b.recentItems = std::clamp((int)mb["recentItems"].num(), 0, 50);
        if (mb["recentClearedAt"].isNumber()) b.recentClearedAt = mb["recentClearedAt"].num();
        if (mb["autohide"].isString()) {
            const std::string a = mb["autohide"].str();
            if (a == "always" || a == "desktop" || a == "fullscreen" || a == "never") b.autohide = a;
        }
        if (mb["controls"].isArray()) {
            b.controls.clear();
            for (auto& id : mb["controls"].items())
                if (id.isString() && std::find(b.controls.begin(), b.controls.end(), id.str()) == b.controls.end())
                    b.controls.push_back(id.str());
        }
        readF(mb["controlSymbol"], b.controlSymbol);
        if (mb["controlModes"].isObject())
            for (const auto& [k, v] : mb["controlModes"].fields())
                if (v.isString()) b.controlModes[k] = v.str();
        readB(mb["showSpotlight"], b.showSpotlight);
        readB(mb["showKeyboardLayout"], b.showKeyboardLayout);
        // До первого явного выбора уважаем отключение старого индикатора и всего острова.
        b.showPrivacy = th.island.enabled && th.island.privacy;
        readB(mb["showPrivacy"], b.showPrivacy);
        readF(mb["privacyRim"], b.privacyRim);
        readF(mb["privacyInset"], b.privacyInset);
        b.privacyRim = std::clamp(b.privacyRim, 0.f, 2.f);
        b.privacyInset = std::clamp(b.privacyInset, 0.f, 1.f);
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
        readF(mn["imageSize"], me.imageSize);
        readF(mn["iconSize"], me.iconSize);
        readF(mn["checkCenter"], me.checkCenter);
        readF(mn["titleIconCenter"], me.titleIconCenter);
        readF(mn["titleIconAdvance"], me.titleIconAdvance);
        readF(mn["headerSize"], me.headerSize);
        readF(mn["rightInset"], me.rightInset);
        readF(mn["shortcutGap"], me.shortcutGap);
        readF(mn["separatorHeight"], me.separatorHeight);
        readF(mn["separatorInset"], me.separatorInset);
        readF(mn["minWidth"], me.minWidth);
        readF(mn["cornerRadius"], me.cornerRadius);
        readF(mn["gap"], me.gap);
        readF(mn["dockGap"], me.dockGap);
        readF(mn["searchHeight"], me.searchHeight);
        readF(mn["searchFieldHeight"], me.searchFieldHeight);
        readF(mn["searchFieldRadius"], me.searchFieldRadius);
        readI(mn["searchResults"], me.searchResults);
        me.macShortcuts = mn["shortcutStyle"].str("mac") != "windows";
        const Json& tg = t.at("glass.tooltip");
        readF(tg["blur"], th.tooltipGlass.blur);
        readF(tg["tintBoost"], th.tooltipGlass.tintBoost);
        readF(tg["bezel"], th.tooltipGlass.bezel);
        readF(tg["refraction"], th.tooltipGlass.refraction);
        // Материал самого Dock — поверх общей основы: от неё уже взяли меню, Пункт управления, переключатель
        readGlass(t.at("glass.dockDark"), th.glassDark);
        readGlass(t.at("glass.dockLight"), th.glassLight);
        readPalette(t.at("colors.dark"), th.dark);
        readVibrant(t.at("vibrant.lightContent"), th.vibrantLight);
        readVibrant(t.at("vibrant.darkContent"), th.vibrantDark);
        {
            const Json& pn = t["panel"];
            auto& p = th.panel;
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, float*>>{
                     {"padding", &p.padding}, {"titleSize", &p.titleSize}, {"sectionSize", &p.sectionSize},
                     {"sectionHeight", &p.sectionHeight}, {"itemInset", &p.itemInset}, {"hoverAlpha", &p.hoverAlpha},
                     {"pressAlpha", &p.pressAlpha}, {"cellRadius", &p.cellRadius}, {"buttonHeight", &p.buttonHeight},
                     {"buttonSize", &p.buttonSize},
                     {"buttonPadH", &p.buttonPadH}, {"buttonFillAlpha", &p.buttonFillAlpha}})
                readF(pn[key], *ptr);
        }
        readPalette(t.at("colors.light"), th.light);

        // Акцент: цвета элементов, замеренные при синем, — в выбранный цвет (Палитра оболочки и «Системные настройки»)
        th.accent = forcedAccent_.empty() ? t["accent"].str("multicolor") : forcedAccent_;
        th.accents = {{"multicolor", {0.0f, 0.48f, 1.0f, 1}}, {"blue", {0.063f, 0.431f, 0.973f, 1}}, {"purple", {0.549f, 0.275f, 0.549f, 1}},
                      {"pink", {0.969f, 0.329f, 0.584f, 1}}, {"red", {0.859f, 0.208f, 0.216f, 1}}, {"orange", {0.969f, 0.475f, 0.231f, 1}},
                      {"yellow", {0.996f, 0.761f, 0.231f, 1}}, {"green", {0.341f, 0.698f, 0.239f, 1}},
                      {"graphite", {0.557f, 0.557f, 0.557f, 1}}};
        for (AccentSwatch& a : th.accents) readColor(t["accents"][a.key], a.color);
        {
            const Color* blue = nullptr;
            const Color* target = nullptr;
            for (const AccentSwatch& a : th.accents) {
                if (a.key == "blue") blue = &a.color;
                if (a.key == th.accent) target = &a.color;
            }
            if (blue && target && th.accent != "blue" && th.accent != "multicolor") {
                for (Palette* p : {&th.dark, &th.light}) {
                    p->accent = accentize(p->accent, *blue, *target);
                    p->menuHighlight = accentize(p->menuHighlight, *blue, *target);
                    p->tint = accentize(p->tint, *blue, *target);
                    p->textSelection = accentize(p->textSelection, *blue, *target);
                }
                for (PrefsColors* colors : {&th.prefs.light, &th.prefs.dark})
                    for (Color* x : {&colors->sidebarSelection, &colors->wallSelectionFocus, &colors->buttonDefault, &colors->switchOn, &colors->sliderFill,
                                     &colors->sliderFillPressed, &colors->checkOn, &colors->link, &colors->segmentSelected, &colors->focusRing})
                        *x = accentize(*x, *blue, *target);
            }
        }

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
        readD(m["caretBlink"], mo.caretBlink);
        mo.caretBlink = std::clamp(mo.caretBlink, 0.1, 2.0);
        readSpring(m.at("settings.switch"), mo.switchKnob);
        readSpring(m.at("scroll.wheel"), mo.scroll);
        readSpring(m.at("slider.knobGlass"), mo.slider.knobGlass);
        {
            const Json& p = m["prefs"];
            auto& mp = mo.prefs;
            readSpring(p["sheetOpen"], mp.sheetOpen);
            readSpring(p["sheetClose"], mp.sheetClose);
            readSpring(p["hover"], mp.hover);
            readSpring(p["press"], mp.press);
            readSpring(p["segment"], mp.segment);
            readSpring(p["check"], mp.check);
            readSpring(p["switchKnob"], mp.switchKnob);
            readSpring(p["switchColor"], mp.switchColor);
            readSpring(p["edge"], mp.edge);
            readSpring(p["scrollbarShow"], mp.scrollbarShow);
            readSpring(p["scrollbarHide"], mp.scrollbarHide);
            readD(p["scrollbarHideDelay"], mp.scrollbarHideDelay);
            readD(p["spinnerPeriod"], mp.spinnerPeriod);
            readD(p["searchDelay"], mp.searchDelay);
            readD(p["displayRevert"], mp.displayRevert);
        }
        {
            const Json& f = m["frame"];
            auto& mf = mo.frame;
            readSpring(f["toolHover"], mf.toolHover);
            readSpring(f["toolPress"], mf.toolPress);
            readSpring(f["toolSegment"], mf.toolSegment);
            readSpring(f["searchOpen"], mf.searchOpen);
        }
        const Json& d = m["dock"];
        auto& md = mo.dock;
        readSpring(d.at("magnify.enter"), md.magnifyEnter);
        readSpring(d.at("magnify.exit"), md.magnifyExit);
        readB(d.at("launchBounce.enabled"), md.launchBounce);
        readD(d.at("launchBounce.heightTiles"), md.launchHeightTiles);
        readD(d.at("launchBounce.period"), md.launchPeriod);
        readD(d.at("launchBounce.timeout"), md.launchTimeout);
        readD(d.at("attentionBounce.heightTiles"), md.attentionHeightTiles);
        readD(d.at("attentionBounce.decay"), md.attentionDecay);
        readD(d.at("attentionBounce.firstPeriod"), md.attentionFirstPeriod);
        readD(d.at("attentionBounce.repeat"), md.attentionRepeat);
        readI(d.at("attentionBounce.bounces"), md.attentionBounces);
        readI(d.at("attentionBounce.maxSeries"), md.attentionMaxSeries);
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
        md.autohideShowDelay = std::clamp(md.autohideShowDelay, 0.0, 2.0);
        readD(d["moveDelay"], md.moveDelay);
        readD(d.at("poof.duration"), md.poofDuration);
        readSpring(d.at("flyBack"), md.flyBack);
        readB(d.at("springLoad.enabled"), md.springLoad.enabled);
        readD(d.at("springLoad.delay"), md.springLoad.delay);
        readD(d.at("springLoad.blinkPeriod"), md.springLoad.blinkPeriod);
        readI(d.at("springLoad.blinks"), md.springLoad.blinks);
        md.springLoad.delay = std::clamp(md.springLoad.delay, 0.0, 5.0);
        md.springLoad.blinkPeriod = std::clamp(md.springLoad.blinkPeriod, 0.02, 1.0);
        md.springLoad.blinks = std::clamp(md.springLoad.blinks, 0, 5);
        readB(d.at("genie.enabled"), md.genie.enabled);
        readD(d.at("genie.duration"), md.genie.duration);
        readD(d.at("genie.pullFraction"), md.genie.pullFraction);
        readD(d.at("genie.slideStart"), md.genie.slideStart);
        readD(d.at("genie.fadeStart"), md.genie.fadeStart);
        md.genie.duration = std::clamp(md.genie.duration, 0.1, 3.0);
        md.genie.pullFraction = std::clamp(md.genie.pullFraction, 0.1, 1.0);
        md.genie.slideStart = std::clamp(md.genie.slideStart, 0.0, 0.9);
        md.genie.fadeStart = std::clamp(md.genie.fadeStart, 0.5, 1.0);
        readD(d.at("preview.delay"), md.previewDelay);
        readD(d.at("preview.closeDelay"), md.previewCloseDelay);
        md.previewDelay = std::clamp(md.previewDelay, 0.0, 3.0);
        md.previewCloseDelay = std::clamp(md.previewCloseDelay, 0.05, 3.0);
        readSpring(d.at("preview.morph"), md.previewMorph);
        readSpring(d.at("preview.fade"), md.previewFade);
        readSpring(d.at("preview.lift"), md.previewLift);
        readD(d.at("preview.liftScale"), md.previewLiftScale);
        md.previewLiftScale = std::clamp(md.previewLiftScale, 1.0, 1.3);
        readD(d.at("preview.aimHold"), md.previewAimHold);
        readD(d.at("preview.aimMax"), md.previewAimMax);
        md.previewAimHold = std::clamp(md.previewAimHold, 0.05, 2.0);
        md.previewAimMax = std::clamp(md.previewAimMax, 0.1, 5.0);
        readD(d.at("preview.aimLookback"), md.previewAimLookback);
        md.previewAimLookback = std::clamp(md.previewAimLookback, 0.02, 0.5);
        if (d["hoverCheckMs"].isNumber()) md.hoverCheckMs = (UINT)std::clamp(d["hoverCheckMs"].num(), 30.0, 1000.0);
        readSpring(m.at("menu.open"), mo.menu.open);
        readSpring(m.at("menu.close"), mo.menu.close);
        {
            auto& effects=mo.effects;
            readD(m.at("effects.softDuration"),effects.softDuration);
            readD(m.at("effects.riseDuration"),effects.riseDuration);
            readD(m.at("effects.smoothDuration"),effects.smoothDuration);
            readD(m.at("effects.quickDuration"),effects.quickDuration);
            readF(m.at("effects.softScale"),effects.softScale);
            readF(m.at("effects.riseScale"),effects.riseScale);
            readF(m.at("effects.maxInset"),effects.maxInset);
            readF(m.at("effects.risePt"),effects.risePt);
            readF(m.at("effects.menuScale"),effects.menuScale);
            readF(m.at("effects.menuTravel"),effects.menuTravel);
            readB(m.at("effects.notices"),effects.notices);
            readB(m.at("effects.theme"),effects.theme);
            readD(m.at("effects.themeDuration"),effects.themeDuration);
            effects.sanitize();
        }
        mo.menu.style=m.at("menu.style").str("reveal");
        if (tahoe::motion::menu(mo.menu.style)==tahoe::motion::Menu::Fade) mo.menu.style="fade";
        readD(m.at("menu.blink"), mo.menu.blink);
        readD(m.at("menu.submenuDelay"), mo.menu.submenuDelay);
        readD(m.at("menu.asyncWait"), mo.menu.asyncWait);
        mo.menu.asyncWait = std::clamp(mo.menu.asyncWait, 0.0, 2.0);
        readD(m.at("menu.clickToOpen"), mo.menu.clickToOpen);
        mo.menu.clickToOpen = std::clamp(mo.menu.clickToOpen, 0.0, 2.0);
        readD(m.at("menu.typeSelectPause"), mo.menu.typeSelectPause);
        mo.menu.typeSelectPause = std::clamp(mo.menu.typeSelectPause, 0.2, 5.0);
        readD(m.at("trayPopup.tooltipDelay"), mo.trayPopup.tooltipDelay);
        mo.trayPopup.tooltipDelay = std::clamp(mo.trayPopup.tooltipDelay, 0.0, 5.0);
        readSpring(m.at("menuBar.textColor"), mo.menu.barTextColor);
        readSpring(m.at("menuBar.immersive"), mo.menu.barImmersive);
        readD(m.at("menuBar.autohide.showDelay"), mo.menu.barShowDelay);
        readD(m.at("menuBar.autohide.hideDelay"), mo.menu.barHideDelay);
        readSpring(m.at("menuBar.autohide.slide"), mo.menu.barSlide);
        mo.menu.barShowDelay = std::clamp(mo.menu.barShowDelay, 0.0, 3.0);
        mo.menu.barHideDelay = std::clamp(mo.menu.barHideDelay, 0.0, 3.0);
        readSpring(m.at("controlCenter.open"), mo.controlCenter.open);
        readSpring(m.at("controlCenter.close"), mo.controlCenter.close);
        readD(m.at("controlCenter.appearScale"), mo.controlCenter.appearScale);
        mo.controlCenter.appearScale = std::clamp(mo.controlCenter.appearScale, 0.5, 1.0);
        readSpring(m.at("controlCenter.detailOpen"), mo.controlCenter.detailOpen);
        readSpring(m.at("controlCenter.detailClose"), mo.controlCenter.detailClose);
        readSpring(m.at("controlCenter.press"), mo.controlCenter.press);
        readSpring(m.at("controlCenter.toggle"), mo.controlCenter.toggle);
        readD(m.at("controlCenter.pressScale"), mo.controlCenter.pressScale);
        readSpring(m.at("controlCenter.hoverIn"), mo.controlCenter.hoverIn);
        readSpring(m.at("controlCenter.hoverOut"), mo.controlCenter.hoverOut);
        readD(m.at("controlCenter.hoverDelay"), mo.controlCenter.hoverDelay);
        mo.controlCenter.hoverDelay = std::clamp(mo.controlCenter.hoverDelay, 0.0, 1.0);
        readSpring(m.at("controlCenter.endBounceUp"), mo.controlCenter.endBounceUp);
        readSpring(m.at("controlCenter.endBounceDown"), mo.controlCenter.endBounceDown);
        readD(m.at("controlCenter.endBounceAmplitude"), mo.controlCenter.endBounceAmplitude);
        mo.controlCenter.endBounceAmplitude = std::clamp(mo.controlCenter.endBounceAmplitude, 0.0, 1.0);
        readSpring(m.at("controlCenter.edit.badges"), mo.controlCenter.edit);
        readSpring(m.at("controlCenter.edit.slots"), mo.controlCenter.editSlots);
        readD(m.at("controlCenter.edit.slotsDelay"), mo.controlCenter.editSlotsDelay);
        readSpring(m.at("controlCenter.edit.galleryOpen"), mo.controlCenter.galleryOpen);
        readSpring(m.at("controlCenter.edit.galleryClose"), mo.controlCenter.galleryClose);
        readD(m.at("controlCenter.edit.galleryScale"), mo.controlCenter.galleryScale);
        mo.controlCenter.galleryScale = std::clamp(mo.controlCenter.galleryScale, 0.5, 1.0);
        readSpring(m.at("controlCenter.edit.move"), mo.controlCenter.move);
        readSpring(m.at("controlCenter.edit.lift"), mo.controlCenter.lift);
        readSpring(m.at("controlCenter.edit.remove"), mo.controlCenter.remove);
        readSpring(m.at("controlCenter.edit.resize"), mo.controlCenter.resize);
        readD(m.at("controlCenter.edit.slotsReappear"), mo.controlCenter.slotsReappear);
        mo.controlCenter.slotsReappear = std::clamp(mo.controlCenter.slotsReappear, 0.0, 5.0);
        readD(m.at("controlCenter.edit.dragThreshold"), mo.controlCenter.dragThreshold);
        mo.controlCenter.editSlotsDelay = std::clamp(mo.controlCenter.editSlotsDelay, 0.0, 3.0);
        mo.controlCenter.dragThreshold = std::clamp(mo.controlCenter.dragThreshold, 1.0, 30.0);
        readSpring(m.at("spotlight.show"), mo.spotlight.show);
        readSpring(m.at("spotlight.hide"), mo.spotlight.hide);
        readSpring(m.at("spotlight.hideCollapse"), mo.spotlight.hideCollapse);
        readSpring(m.at("spotlight.expand"), mo.spotlight.expand);
        readSpring(m.at("spotlight.collapse"), mo.spotlight.collapse);
        readSpring(m.at("spotlight.browseExpand"), mo.spotlight.browseExpand);
        readSpring(m.at("spotlight.openWidth"), mo.spotlight.openWidth);
        readD(m.at("spotlight.expandWidth"), mo.spotlight.expandWidth);
        readD(m.at("spotlight.openWidthFrom"), mo.spotlight.openWidthFrom);
        readD(m.at("spotlight.closeScale"), mo.spotlight.closeScale);
        mo.spotlight.openWidthFrom = std::clamp(mo.spotlight.openWidthFrom, 1.0, 1.5);
        mo.spotlight.closeScale = std::clamp(mo.spotlight.closeScale, 0.5, 1.0);
        auto& sb = mo.spotlight;
        readSpring(m.at("spotlight.buttonsBar"), sb.buttonsBar);
        readSpring(m.at("spotlight.buttonsBarBack"), sb.buttonsBarBack);
        readSpring(m.at("spotlight.buttonsBack"), sb.buttonsBack);
        readSpring(m.at("spotlight.buttonsAbsorb"), sb.buttonsAbsorb);
        for (auto [key, ptr] : std::initializer_list<std::pair<const char*, double*>>{
                 {"buttonsFirst", &sb.buttonsFirst}, {"buttonsLast", &sb.buttonsLast}, {"buttonsDamping", &sb.buttonsDamping},
                 {"buttonsDelay", &sb.buttonsDelay}, {"buttonsCircles", &sb.buttonsCircles}, {"buttonsBackDelay", &sb.buttonsBackDelay},
                 {"liquidFrom", &sb.liquidFrom}, {"liquidStep", &sb.liquidStep}, {"liquidTime", &sb.liquidTime},
                 {"glyphFrom", &sb.glyphFrom}, {"glyphTime", &sb.glyphTime}, {"liquidMerge", &sb.liquidMerge},
                 {"resultsAfterBar", &sb.resultsAfterBar}})
            readD(m.at(std::string("spotlight.") + key), *ptr);
        sb.buttonsFirst = std::clamp(sb.buttonsFirst, 0.02, 2.0);
        sb.buttonsLast = std::clamp(sb.buttonsLast, 0.02, 2.0);
        sb.buttonsDamping = std::clamp(sb.buttonsDamping, 0.1, 1.0);
        sb.buttonsDelay = std::clamp(sb.buttonsDelay, 0.0, 1.0);
        sb.buttonsCircles = std::clamp(sb.buttonsCircles, 0.0, 1.0);
        sb.buttonsBackDelay = std::clamp(sb.buttonsBackDelay, 0.0, 1.0);
        sb.liquidTime = std::max(sb.liquidTime, 0.01);
        sb.glyphTime = std::max(sb.glyphTime, 0.01);
        readD(m.at("appSwitcher.showDelay"), mo.appSwitcher.showDelay);
        {
            const Json& is = m["island"];
            auto& mi = mo.island;
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, SpringParams*>>{
                     {"appear", &mi.appear}, {"vanish", &mi.vanish}, {"open", &mi.open}, {"close", &mi.close}, {"bubble", &mi.bubble},
                     {"contentIn", &mi.contentIn}, {"contentOut", &mi.contentOut}, {"hover", &mi.hover}, {"press", &mi.press},
                     {"magnet", &mi.magnet}, {"tile", &mi.tile}, {"artFade", &mi.artFade}, {"reduced", &mi.reduced},
                     {"level", &mi.level}, {"bump", &mi.bump}, {"captureDim", &mi.captureDim},
                     {"captureHandles", &mi.captureHandles}, {"captureHover", &mi.captureHover}, {"buttonDown", &mi.buttonDown},
                     {"buttonUp", &mi.buttonUp}, {"tab", &mi.tab}, {"tileSlide", &mi.tileSlide}, {"glyphIn", &mi.glyphIn},
                     {"glyphFade", &mi.glyphFade}, {"tickLit", &mi.tickLit}, {"tickFade", &mi.tickFade}, {"artPause", &mi.artPause},
                     {"artDim", &mi.artDim}, {"artFlip", &mi.artFlip}, {"skipBounce", &mi.skipBounce},
                     {"livePopIn", &mi.livePopIn}, {"livePopOut", &mi.livePopOut}, {"livePopSwap", &mi.livePopSwap}, {"livePopSettle", &mi.livePopSettle}, {"livePopPuff", &mi.livePopPuff}, {"liveSelect", &mi.liveSelect}, {"liveTip", &mi.liveTip},
                     {"pressUp", &mi.pressUp}, {"tileOut", &mi.tileOut}})
                readSpring(is[key], *ptr);
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, double*>>{
                     {"hoverDelay", &mi.hoverDelay}, {"leaveDelay", &mi.leaveDelay}, {"revealDelay", &mi.revealDelay}, {"liveTipDelay", &mi.liveTipDelay}, {"livePopOutThrough", &mi.livePopOutThrough},
                     {"liveTipWarm", &mi.liveTipWarm}, {"bumpKick", &mi.bumpKick}, {"swipeFlick", &mi.swipeFlick},
                     {"rollOut", &mi.rollOut}, {"rollInDelay", &mi.rollInDelay}, {"rollIn", &mi.rollIn},
                     {"confirmHold", &mi.confirmHold}, {"timerDoneHold", &mi.timerDoneHold}, {"bannerHoldMin", &mi.bannerHoldMin},
                     {"rollFresh", &mi.rollFresh}, {"liveToastHold", &mi.liveToastHold}, {"liveToastBusy", &mi.liveToastBusy},
                     {"contentDelay", &mi.contentDelay}, {"collapseDelay", &mi.collapseDelay}, {"cascade", &mi.cascade},
                     {"revealAt", &mi.revealAt}, {"contentGone", &mi.contentGone}, {"swapGone", &mi.swapGone}, {"collapseAt", &mi.collapseAt},
                     {"collapseMax", &mi.collapseMax}, {"bannerHoldQueued", &mi.bannerHoldQueued},
                     {"bannerHold", &mi.bannerHold}, {"startHold", &mi.startHold}, {"hudHold", &mi.hudHold}, {"peekHold", &mi.peekHold}, {"shotHold", &mi.shotHold},
                     {"chargeHold", &mi.chargeHold}, {"pausedHold", &mi.pausedHold}, {"goneDelay", &mi.goneDelay}, {"downloadStale", &mi.downloadStale},
                     {"progressTick", &mi.progressTick}, {"notifyPoll", &mi.notifyPoll}, {"missedBanners", &mi.missedBanners}, {"notifyOpenWait", &mi.notifyOpenWait}, {"notifyPollFast", &mi.notifyPollFast}, {"marqueeSpeed", &mi.marqueeSpeed},
                     {"marqueePause", &mi.marqueePause}, {"spin", &mi.spin}, {"waveAttack", &mi.waveAttack}, {"waveRelease", &mi.waveRelease},
                     {"waveCeilFall", &mi.waveCeilFall}, {"waveFloorRise", &mi.waveFloorRise}, {"waveStale", &mi.waveStale}, {"waveFps", &mi.waveFps},
                     {"seekSettle", &mi.seekSettle}, {"positionSlack", &mi.positionSlack}, {"buttonOffDelay", &mi.buttonOffDelay},
                     {"glyphOut", &mi.glyphOut}, {"glyphFrom", &mi.glyphFrom}, {"glyphDim", &mi.glyphDim}, {"tickHold", &mi.tickHold},
                     {"flipBlurHold", &mi.flipBlurHold}, {"flipBlurFade", &mi.flipBlurFade}, {"flipWashFade", &mi.flipWashFade},
                     {"skipShift", &mi.skipShift}, {"skipKick", &mi.skipKick}, {"skipOut", &mi.skipOut},
                     {"skipIn", &mi.skipIn}, {"skipFrom", &mi.skipFrom}, {"skipDim", &mi.skipDim}, {"skipGlow", &mi.skipGlow}})
                readD(is[key], *ptr);
        }
        {
            const Json& mk = m["markup"];
            for (auto [key, ptr] : std::initializer_list<std::pair<const char*, SpringParams*>>{
                     {"hover", &mo.markup.hover}, {"press", &mo.markup.press}, {"bar", &mo.markup.bar}, {"select", &mo.markup.select},
                     {"pinZoom", &mo.markup.pinZoom}})
                readSpring(mk[key], *ptr);
            readD(mk["toastHold"], mo.markup.toastHold);
        }
        readSpring(m.at("windows.open"), mo.windows.open);
        readSpring(m.at("windows.close"), mo.windows.close);
        readD(m.at("windows.openScale"), mo.windows.openScale);
        readD(m.at("windows.closeScale"), mo.windows.closeScale);
        {
            auto& wt = mo.windowTransition;
            readB(m.at("windowTransition.enabled"), wt.enabled);
            readB(m.at("windowTransition.respectWindows"), wt.respectWindows);
            wt.openStyle=m.at("windowTransition.openStyle").str("classic");
            if (tahoe::motion::opening(wt.openStyle)==tahoe::motion::Open::Classic) wt.openStyle="classic";
            wt.resizeStyle=m.at("windowTransition.resizeStyle").str("system");
            if (tahoe::motion::sizing(wt.resizeStyle)==tahoe::motion::Resize::System) wt.resizeStyle="system";
            wt.closeStyle = m.at("windowTransition.closeStyle").str("classic");
            if (closeStyle(wt.closeStyle) == CloseStyle::Classic) wt.closeStyle = "classic";
            auto& ct = wt.closeTuning;
            readF(m.at("windowTransition.depthScale"), ct.depthScale);
            readF(m.at("windowTransition.depthMaxInset"), ct.depthMaxInset);
            readF(m.at("windowTransition.liftScale"), ct.liftScale);
            readF(m.at("windowTransition.liftFraction"), ct.liftFraction);
            readF(m.at("windowTransition.liftMax"), ct.liftMax);
            ct.depthScale = std::clamp(ct.depthScale, 0.8f, 1.0f);
            ct.depthMaxInset = std::clamp(ct.depthMaxInset, 0.0f, 120.0f);
            ct.liftScale = std::clamp(ct.liftScale, 0.8f, 1.0f);
            ct.liftFraction = std::clamp(ct.liftFraction, 0.0f, 0.1f);
            ct.liftMax = std::clamp(ct.liftMax, 0.0f, 60.0f);
            readSpring(m.at("windowTransition.spring"), wt.spring);
            readD(m.at("windowTransition.scale"), wt.scale);
            readD(m.at("windowTransition.openSkip"), wt.openSkip);
            readD(m.at("windowTransition.openDuration"), wt.openDuration);
            readD(m.at("windowTransition.closeDuration"), wt.closeDuration);
            readD(m.at("windowTransition.hold"), wt.hold);
            readD(m.at("windowTransition.holdMax"), wt.holdMax);
            readD(m.at("windowTransition.settleQuiet"), wt.settleQuiet);
            readD(m.at("windowTransition.fillDark"), wt.fillDark);
            readD(m.at("windowTransition.fillLight"), wt.fillLight);
            readD(m.at("windowTransition.unhideMargin"), wt.unhideMargin);
            readD(m.at("windowTransition.alertGrow"), wt.alertGrow);
            readD(m.at("windowTransition.alertSettle"), wt.alertSettle);
            readD(m.at("windowTransition.alertPeak"), wt.alertPeak);
            readD(m.at("windowTransition.alertPower"), wt.alertPower);
            readD(m.at("windowTransition.shadowOpacity"), wt.shadow[0]);
            readD(m.at("windowTransition.shadowSigma"), wt.shadow[1]);
            readD(m.at("windowTransition.shadowOffsetY"), wt.shadow[2]);
            wt.scale = std::clamp(wt.scale, 0.5, 1.0);
            wt.shadow[0] = std::clamp(wt.shadow[0], 0.0, 1.0);
            wt.shadow[1] = std::clamp(wt.shadow[1], 1.0, 64.0);
            wt.shadow[2] = std::clamp(wt.shadow[2], -32.0, 48.0);
            wt.hold = std::clamp(wt.hold,0.0,0.25);
            wt.openSkip = std::clamp(wt.openSkip,0.0,0.1);
            wt.alertPower = std::clamp(wt.alertPower,0.25,6.0);
            wt.alertPeak = std::clamp(wt.alertPeak,1.0,1.25);
            wt.unhideMargin = std::clamp(wt.unhideMargin,0.0,0.08);
            // Спрятанное окно держит крючок: дольше он не держит (hook/HookProtocol.h, kTransitionMaxMs)
            wt.openDuration = std::clamp(wt.openDuration, 0.01, 0.15);
            wt.holdMax = std::clamp(wt.holdMax, wt.hold, 0.25);
            wt.closeDuration = wt.closeDuration <= 0 ? 0 : std::clamp(wt.closeDuration, 0.01, 0.3);
            wt.alertGrow = std::clamp(wt.alertGrow, 0.01, 0.2);
            wt.alertSettle = std::clamp(wt.alertSettle, 0.01, 0.15);
        }
        readD(m.at("appSwitcher.fadeOut"), mo.appSwitcher.fadeOut);
        readD(m.at("appExpose.duration"), mo.appExpose.duration);
        readD(m.at("appExpose.waitFrames"), mo.appExpose.waitFrames);
        mo.appExpose.duration = std::clamp(mo.appExpose.duration, 0.05, 2.0);
        mo.appSwitcher.showDelay = std::clamp(mo.appSwitcher.showDelay, 0.0, 1.0);
        mo.appSwitcher.fadeOut = std::clamp(mo.appSwitcher.fadeOut, 0.0, 2.0);
        md.launchPeriod = std::max(0.1, md.launchPeriod);
        md.attentionFirstPeriod = std::max(0.1, md.attentionFirstPeriod);
        md.attentionDecay = std::clamp(md.attentionDecay, 0.05, 1.0);
        md.attentionBounces = std::clamp(md.attentionBounces, 1, 10);
        md.attentionRepeat = std::max(0.5, md.attentionRepeat);
        motion_ = mo;
    }
    refreshAppearance();
    lang::configure(dir, theme_.language);
    TLOG("config: loaded theme=%d motion=%d dark=%d lang=%s", okT, okM, dark_, lang::en() ? "en" : "ru");
    return okT && okM;
}

std::wstring Config::userPath() { return appDataDir() + L"\\user.json"; }

bool Config::userFileChanged() const { return !ignoreUser_ && userStamp_ != fileStamp(userPath()); }

void Config::setUser(const std::string& path, Json value) {
    // Файл переписал другой процесс после нашего чтения или записи (оболочка и «Системные настройки» пишут его оба): ключ
    // ложится на его свежую копию. Раньше на диск уходило всё дерево из памяти — правка другого процесса, сделанная
    // с тех пор (до его команды «перечитать»), затиралась. Файл удалили — как раньше, из памяти. Не разобрался — как при
    // чтении (load): в сторону, на его место — настройки из памяти
    if (!ignoreUser_) {
        const auto stamp = fileStamp(userPath());
        if (!stamp.first && stamp != userStamp_ && GetFileAttributesW(userPath().c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND) {
            user_ = Json::object();
            userBroken_ = false;
            userStamp_=stamp;
        } else if (stamp.first != 0 && stamp != userStamp_) {
            Json fresh;
            if (parseFile(userPath(), fresh) && fresh.isObject()) {
                user_ = std::move(fresh);
                userBroken_ = false;
            } else {
                userBroken_ = true;
            }
            userStamp_ = stamp;
        }
    }
    user_.setPath(path, std::move(value));
    // «Без личных настроек» (снимки, проверки ассистента): только в памяти — настоящий user.json не читали, и запись
    // оставила бы в нём один этот ключ
    if (ignoreUser_) return;
    if (userBroken_) {
        // Неразобранный файл — в сторону (его можно починить руками), на его место — настройки из памяти
        const std::wstring aside = userPath() + L".broken";
        const bool kept = CopyFileW(userPath().c_str(), aside.c_str(), FALSE) != FALSE;
        TLOG("config: unreadable user.json %s before writing", kept ? "saved as user.json.broken" : "could not be saved aside");
        userBroken_ = false;
    }
    if (!writeFileUtf8(userPath(), user_.dump(2))) TLOG("config: user.json was not written (%lu)", GetLastError());
    else userStamp_ = fileStamp(userPath()); // своя запись — не «чужая правка» в следующий раз
}

const Json& Config::user(const std::string& path) const { return user_.at(path); }

void Config::refreshAppearance() {
    if (!forcedAppearance_.empty()) { dark_ = forcedAppearance_ == "dark"; return; }
    // Одна настройка, как на Mac: оформление TahoeShell — всегда тема Windows. «Светлое» и «Тёмное» в Системных
    // настройках и «Тёмный режим» в Пункте управления меняют саму тему Windows (theme.appearance помнит лишь выбор
    // плитки «Автоматически»); закреплённое отдельно от Windows оформление не давало переключателю в Пункте управления
    // и в Параметрах Windows сменить оболочку
    DWORD value = 0, size = sizeof(value);
    // Dock и Menu Bar — системные поверхности → «режим Windows», а не «режим приложений»
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS)
        dark_ = value == 0;
    else
        dark_ = true;
}

} // namespace tahoe
