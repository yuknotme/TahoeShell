#pragma once
#include "core/Json.h"
#include "design/Design.h"
#include "ui/GlassPopup.h"

namespace tahoe {

// Настройки TahoeShell в стиле «Системных настроек» Tahoe: обычное окно со светофором,
// плавающая боковая панель с цветными значками разделов, сгруппированные строки
// (переключатели, ползунки, выбор вариантов). Изменения пишутся в user.json.
class SettingsWindow : public GlassPopup {
public:
    SettingsWindow() {
        windowMode = true;
        dismissOnOutsideClick = false;
        windowTitle = L"Настройки TahoeShell";
    }
    std::function<void(const std::string& path, Json value)> onChange;
    std::function<bool()> autostartGet;
    std::function<void(bool)> autostartSet;
    std::function<void()> onQuit, onOpenConfigFolder;

    void openCentered(const MonitorInfo& monitor);
    void testSelectPane(int pane);

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;

private:
    enum class RowKind { Switch, Slider, Segmented, Button, Info };
    struct Row {
        RowKind kind;
        std::wstring label;
        std::string path;                       // путь в user.json ("theme.dock.iconSize")
        float minV = 0, maxV = 1;               // ползунок
        std::vector<std::pair<std::string, std::wstring>> options; // варианты: значение → подпись
        std::function<void()> action;           // кнопка
        std::wstring info;                      // строка-сведение
        bool group = false;                     // начать новую группу
        RectF rect, control;                    // раскладка (px)
    };
    struct Pane {
        std::wstring title;
        const char* glyph;  // имя SF Symbol
        Color tint;
        std::vector<Row> rows;
    };
    void buildPanes();
    void layoutPane();
    bool switchValue(const Row& r) const;
    float sliderValue(const Row& r) const;
    std::string segmentValue(const Row& r) const;
    void ensureFormats();

    std::vector<Pane> panes_;
    int pane_ = 0;
    float width_ = 0, height_ = 0;
    RectF sidebar_;
    int dragRow_ = -1;
    float dragValue_ = 0;
    bool movingWindow_ = false;
    POINT moveStart_{};
    Font text_, title_, small_, center_;
};

} // namespace tahoe
