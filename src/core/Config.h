#pragma once
#include "common.h"
#include "core/Json.h"
#include "core/Spring.h"

namespace tahoe {

struct GlassStyle {
    Color tint{0.08f, 0.08f, 0.09f, 0.22f};
    float saturation = 1.6f;
    float brightness = -0.02f;
    float blur = 3.0f;
    float bezel = 16.0f;
    float refraction = 22.0f;
    float refractionPower = 2.6f;
    float chroma = 0.08f;
    float specular = 0.55f;
    float specularWidth = 1.4f;
    float lightAngle = -50.0f;
    float innerGlow = 0.10f;
    float edgeHighlight = 0.18f;
    float shadowRadius = 20.0f;
    float shadowOpacity = 0.32f;
    float shadowOffsetY = 6.0f;
};

struct Palette {
    Color dot{1, 1, 1, 0.62f};
    Color separator{1, 1, 1, 0.22f};
    Color tooltipText{1, 1, 1, 0.92f};
    Color plateTop{0.27f, 0.27f, 0.29f, 1};
    Color plateBottom{0.17f, 0.17f, 0.19f, 1};
};

enum class IconStyle { Auto, Plate, Original };
enum class GlassDebug { Off = 0, Mask, Normals, Displacement, Specular };

struct DockTheme {
    float tileSize = 48;
    float iconFraction = 0.82f;
    bool magnification = true;
    float magnifiedSize = 96;
    float influenceTiles = 3.0f;
    float paddingH = 6;
    float paddingV = 5;
    float cornerRadius = 22;
    float bottomMargin = 4;
    float dotSize = 4;
    float dotOffset = 3;
    float separatorWidth = 1;
    float separatorHeightFraction = 0.62f;
    float separatorSlot = 0.32f;
    float cornerExponent = 2.8f;
    float plateContent = 0.70f;
    float tooltipGap = 10;
    float tooltipFontSize = 13;
    float tooltipPaddingH = 10;
    float tooltipPaddingV = 4;
    IconStyle iconStyle = IconStyle::Auto;
    bool reserveSpace = true;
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
    GlassStyle glassDark, glassLight;
    TooltipGlass tooltipGlass;
    Palette dark, light;
    bool fpsOverlay = false;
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
    } dock;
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
    void setGlassDebug(GlassDebug mode) { theme_.glassDebug = mode; }
    const GlassStyle& glass() const { return isDark() ? theme_.glassDark : theme_.glassLight; }
    const Palette& palette() const { return isDark() ? theme_.dark : theme_.light; }

private:
    std::wstring dir_;
    Theme theme_;
    Motion motion_;
    bool dark_ = true;
};

std::string readFileUtf8(const std::wstring& path, bool* ok = nullptr);
bool writeFileUtf8(const std::wstring& path, const std::string& data);

} // namespace tahoe
