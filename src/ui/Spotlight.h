#pragma once
#include "design/Design.h"
#include "platform/IconLoader.h"
#include "platform/SearchService.h"
#include "ui/GlassPopup.h"
#include "ui/TextEdit.h"

namespace tahoe {

// Spotlight Tahoe: стеклянная капсула поиска по центру экрана; с первой буквой раскрывается в панель
// результатов (приложения, действия, настройки, файлы, калькулятор — всё вместе, по релевантности).
// Размеры и пружины — замеры по записи экрана WWDC25 (theme.json → spotlight, motion.json → spotlight).
class Spotlight : public GlassPopup {
public:
    Spotlight() {
        takesFocus = true;
        windowTitle = L"Spotlight";
    }
    void setServices(SearchService* search, IconLoader* icons) {
        search_ = search;
        icons_ = icons;
    }
    // Действия «действие:имя» (заблокировать, выключить, настройки TahoeShell …) выполняет App
    std::function<void(const std::string& action)> onAction;

    void toggle(const MonitorInfo& monitor, Backdrop* backdrop);
    void filesReady(uint64_t generation);
    bool onIconReady(uint64_t id, IconImage& img);
    // Самопроверка
    void testType(const std::wstring& text);
    void testKey(WPARAM vk) { onKeyMsg(WM_KEYDOWN, vk); }
    const TextEdit& testEdit() const { return edit_; }
    int resultCount() const { return (int)results_.size(); }
    std::wstring resultTitle(int i) const { return i >= 0 && i < (int)results_.size() ? results_[i].title : L""; }

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    LPCWSTR cursorAt(POINT local) override; // над строкой поиска — курсор ввода текста
    bool onKeyMsg(UINT msg, WPARAM wp) override;
    bool tickContent(double dt) override;
    void onTimer(UINT_PTR id) override;

private:
    struct Icon {
        uint64_t request = 0;
        ComPtr<ID2D1Bitmap> bitmap;
    };
    void setQuery(std::wstring q);
    void edited(TextEdit::Result r); // поле поиска изменилось (или сдвинулся курсор)
    void rebuild();
    bool wanted(const SearchItem& it) const; // результат этого вида включён в настройках Spotlight
    void launch(int index);
    void reveal(int index); // показать в Проводнике (⌘↩)
    RectF panelRect(float appear) const; // текущая форма (px, координаты содержимого)
    float targetHeightPt() const;
    int rowAt(POINT p) const;
    ID2D1Bitmap* iconFor(const SearchItem& it);

    SearchService* search_ = nullptr;
    IconLoader* icons_ = nullptr;
    std::wstring query_;
    TextEdit edit_;               // поле поиска (курсор, выделение); query_ — то, что уже ищется
    bool selectingText_ = false;  // протягивают выделение в поле
    std::vector<SearchItem> quick_, files_, results_;
    uint64_t fileGen_ = 0;
    int sel_ = 0;
    Spring height_{0}, width_{0}; // pt
    CaretBlink blink_;            // мигание курсора ввода (будильник окна, без кадров в простое)
    static constexpr UINT_PTR kCaretTimer = 1;
    float maxW_ = 0, maxH_ = 0;   // pt — размер окна под самую большую панель
    std::unordered_map<std::wstring, Icon> iconCache_;
};

} // namespace tahoe
