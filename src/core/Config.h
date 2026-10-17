#pragma once
#include "common.h"
#include "core/Json.h"
#include "core/Spring.h"

namespace tahoe {

// Параметры стекла (docs/tahoe-reference.md → «Liquid Glass — как устроено»)
struct GlassStyle {
    Color tint{1, 1, 1, 0.15f};
    float saturation = 1.15f;
    float brightness = 0.0f;
    float blur = 1.5f;            // pt
    float bezel = 12.0f;          // ширина выпуклой кромки, pt
    float thickness = 12.0f;      // толщина стекла, pt (чем толще — тем сильнее линза)
    float ior = 1.5f;             // показатель преломления
    float refraction = 1.0f;      // множитель к физическому смещению (1 — как по Снеллу)
    float chroma = 0.04f;         // хроматическая аберрация (доля смещения)
    float specular = 0.25f;       // направленный блик
    float lightAngle = -60.0f;    // градусы, 0 = справа, -90 = сверху
    float rim = 0.22f;            // ровная светлая кромка
    float rimWidth = 1.0f;        // pt
    float innerGlow = 0.0f;
    Color outline{0, 0, 0, 0};    // тонкий контур 1 px снаружи (у меню в светлой теме — тёмный)
    float shadowRadius = 12.0f;
    float shadowOpacity = 0.10f;
    float shadowOffsetY = 3.0f;
};

struct Palette {
    Color dot{1, 1, 1, 0.62f};
    Color separator{1, 1, 1, 0.22f};
    Color tooltipText{1, 1, 1, 0.92f};
    Color plateTop{0.27f, 0.27f, 0.29f, 1};
    Color plateBottom{0.17f, 0.17f, 0.19f, 1};
    Color menuText{1, 1, 1, 0.88f};
    Color menuSecondary{1, 1, 1, 0.5f};
    Color menuDisabled{1, 1, 1, 0.28f};
    Color menuSeparator{1, 1, 1, 0.12f};
    Color accent{0.04f, 0.52f, 1.0f, 1};
    Color accentText{1, 1, 1, 1};
    Color windowBackground{0.12f, 0.12f, 0.13f, 1};
    Color sidebar{0.17f, 0.17f, 0.18f, 1};
    Color group{0.17f, 0.17f, 0.18f, 1};
    Color control{0.32f, 0.32f, 0.34f, 1};
};

struct MenuBarTheme {
    float height = 24;
    float fontSize = 13;
    std::wstring logoGlyph = L"\xF8FF";
    float logoFontSize = 16;
    float leftInset = 10;
    float itemPaddingH = 9;
    float rightInset = 10;
    float statusSpacing = 6;
    float highlightHeight = 22;
    float highlightRadius = 6;
    bool glassBackground = false;
    float highlightOnLight = 0.07f;
    float highlightOnDark = 0.14f;
    float topGradient = 0.22f;
    float topGradientHeight = 1.6f;
    float textShadow = 0.18f;
    float darkTextAbove = 0.62f;
    float lightTextBelow = 0.5f;
    std::wstring dateFormat = L"ddd d MMM";
    bool allMonitors = true;
};

struct MenuTheme {
    float itemHeight = 22;
    float fontSize = 13;
    float paddingV = 5;
    float highlightInset = 5;
    float highlightRadius = 6;
    float textInset = 22;
    float textInsetIcons = 37;
    float iconCenter = 23;
    float iconSize = 13;
    float rightInset = 15;
    float shortcutGap = 32;
    float separatorHeight = 11;
    float separatorInset = 10;
    float minWidth = 200;
    float cornerRadius = 12;
    float gap = 3;
    bool macShortcuts = true;
};

enum class IconStyle { Auto, Plate, Original };
enum class GlassDebug { Off = 0, Mask, Normals, Displacement, Specular };

// Геометрия Dock в пропорциях от видимого размера иконки — так в Tahoe (замер [M])
struct DockTheme {
    float iconSize = 40;           // видимый сквиркл, pt
    float iconFraction = 0.82f;    // доля картинки иконки, занятая сквирклом
    bool magnification = true;
    float magnifiedSize = 80;
    float influenceTiles = 3.0f;
    float gapRatio = 0.32f;
    float paddingVRatio = 0.32f;
    float paddingHRatio = 0.24f;
    float cornerRadiusRatio = 0.40f;
    float bottomMargin = 4;
    float dotSize = 4;
    float dotOffset = 6;
    float separatorWidth = 1;
    float separatorHeightFraction = 0.75f;
    float separatorSlot = 0.45f;
    float plateContent = 0.71f;
    bool showDots = true;

    float slot() const { return iconSize * (1 + gapRatio); }               // шаг иконок
    float platterHeight() const { return iconSize * (1 + 2 * paddingVRatio); }
    float magnifiedSlot() const { return magnifiedSize * (1 + gapRatio); }
    float tooltipGap = 10;
    float tooltipFontSize = 13;
    float tooltipPaddingH = 10;
    float tooltipPaddingV = 4;
    IconStyle iconStyle = IconStyle::Auto;
    bool reserveSpace = true;
};

// Пункт управления и индикатор громкости [M] по apple-press/control-center.jpg и tahoe-2025/ms-volume-brightness.png
struct ControlCenterTheme {
    float cell = 57;          // размер ячейки сетки (круглая кнопка)
    float gap = 11;
    int columns = 4;
    float offsetY = 6;        // от строки меню до первого ряда
    float moduleRadius = 0.36f; // радиус больших модулей в долях ячейки
    float iconCircle = 32;    // круг со значком в широких плитках
    float glyph = 20;         // значок в круглой кнопке
    float titleSize = 13;
    float subtitleSize = 11;
    float trackHeight = 6;    // полоса слайдера
    float hudWidth = 263, hudHeight = 56, hudTrack = 3;
    float hudHold = 1.5f;     // сколько индикатор висит после изменения, с
};

struct TooltipGlass {
    float blur = 12;
    float tintBoost = 0.35f;
    float bezel = 8;
    float refraction = 8;
};

struct Theme {
    std::string appearance = "auto";
    float uiScale = 1.0f;
    std::vector<std::wstring> fontFamilies{L"SF Pro", L"SF Pro Text", L"Segoe UI Variable Text", L"Segoe UI"};
    DockTheme dock;
    MenuBarTheme menuBar;
    MenuTheme menu;
    GlassStyle glassDark, glassLight;
    GlassStyle menuGlassDark, menuGlassLight;
    GlassStyle controlGlassDark, controlGlassLight;
    ControlCenterTheme controlCenter;
    TooltipGlass tooltipGlass;
    Palette dark, light;
    bool fpsOverlay = false;
    bool statsLog = false;
    GlassDebug glassDebug = GlassDebug::Off;
};

struct Motion {
    SpringParams smooth{0.5, 1.0}, snappy{0.5, 0.85}, bouncy{0.5, 0.7}, interactive{0.15, 0.86};
    double restDistance = 0.001;
    struct {
        SpringParams magnifyEnter{0.18, 0.95}, magnifyExit{0.28, 1.0};
        double launchHeightTiles = 0.55, launchPeriod = 0.62, launchTimeout = 12.0;
        double attentionHeightTiles = 0.9, attentionPeriod = 0.7, attentionPause = 0.35;
        int attentionMaxBounces = 10;
        double pressDarken = 0.35;
        SpringParams press{0.10, 1.0};
        SpringParams slot{0.38, 0.9};
        SpringParams tooltipFade{0.12, 1.0}, tooltipMove{0.12, 1.0};
        SpringParams dot{0.25, 1.0};
        bool autohide = false;
        double autohideShowDelay = 0.5, autohideHideDelay = 0.35;
        SpringParams autohideSlide{0.45, 1.0};
        double poofDuration = 0.35;
    } dock;
    struct {
        SpringParams open{0.10, 1.0}, close{0.20, 1.0};
        double blink = 0.065;
        double submenuDelay = 0.08;
        SpringParams barTextColor{0.35, 1.0};
    } menu;
    struct {
        SpringParams open{0.32, 0.82}, close{0.18, 1.0};
    } controlCenter;
};

class Config {
public:
    // Читает motion.json и theme.json из каталога. При ошибке разбора оставляет прежние значения.
    bool load(const std::wstring& dir);
    const Theme& theme() const { return theme_; }
    const Motion& motion() const { return motion_; }
    const std::wstring& dir() const { return dir_; }

    // Тёмное ли оформление сейчас (с учётом appearance = auto → настройка Windows).
    // Значение кэшируется; refreshAppearance() — при WM_SETTINGCHANGE и после load().
    bool isDark() const { return dark_; }
    void refreshAppearance();

    // Переключатели отладки из меню трея (живут до следующей перезагрузки конфига)
    void setFpsOverlay(bool on) { theme_.fpsOverlay = on; }

    // Личные настройки (user.json): путь вида "theme.dock.magnification". После записи нужен load().
    void setUser(const std::string& path, Json value);
    const Json& user(const std::string& path) const;
    static std::wstring userPath();
    void setGlassDebug(GlassDebug mode) { theme_.glassDebug = mode; }
    void setAutohideForTest(bool on) { motion_.dock.autohide = on; }
    const GlassStyle& glass() const { return isDark() ? theme_.glassDark : theme_.glassLight; }
    const Palette& palette() const { return isDark() ? theme_.dark : theme_.light; }
    const GlassStyle& menuGlass() const { return isDark() ? theme_.menuGlassDark : theme_.menuGlassLight; }
    const GlassStyle& controlGlass() const { return isDark() ? theme_.controlGlassDark : theme_.controlGlassLight; }

private:
    std::wstring dir_;
    Theme theme_;
    Motion motion_;
    bool dark_ = true;
    Json user_;
};

std::string readFileUtf8(const std::wstring& path, bool* ok = nullptr);
bool writeFileUtf8(const std::wstring& path, const std::string& data);

} // namespace tahoe
