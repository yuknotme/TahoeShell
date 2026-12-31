#pragma once
#include "design/Design.h"

namespace tahoe {

// Однострочное поле ввода, как NSTextField у Mac: курсор ставится в любое место текста (щелчком и стрелками),
// выделение — Shift+стрелки, Shift+щелчок, протягивание, двойной щелчок (слово) и тройной (всё поле); Ctrl+A/C/X/V/Z
// (⌘ = Ctrl), Home/End, по словам — Ctrl+←/→ и Ctrl+Backspace/Delete (привычка Windows: ⌥←/→ Mac — это Alt+стрелки,
// а они у окон заняты переходом «назад / вперёд»). Текст длиннее поля прокручивается за курсором: у поля в фокусе
// многоточия нет. Набранное подряд отменяется одним Ctrl+Z (как у Mac — группой). Только модель и рисование: клавиши и
// мышь передаёт владелец, он же рисует подсказку пустого поля и решает, что делают Enter, Esc, Tab и ↑/↓
class TextEdit {
public:
    enum class Result { Ignored, Moved, Changed }; // Moved — сдвинулись только курсор или выделение

    const std::wstring& text() const { return text_; }
    bool empty() const { return text_.empty(); }
    // Текст снаружи (открыли поле, очистили поиск): курсор в конце, без выделения, отмена — с чистого листа.
    // Тот же текст — ничего не меняется (курсор остаётся на месте)
    void set(std::wstring text);
    // То же, но всегда с чистого листа (другое поле получило фокус)
    void reset(std::wstring text);
    void selectAll();
    void selectStem(size_t n) {
        selectAll();
        caret_=std::min(n,text_.size());
    }
    void moveToEnd(); // курсор в конец, без выделения (печать в поле, которое было не в фокусе)
    bool hasSelection() const { return caret_ != anchor_; }
    // Пароль: точки вместо букв, копировать и вырезать нельзя
    void setSecure(bool on) { secure_ = on; }

    // WM_KEYDOWN; mods −1 — Shift и Ctrl с клавиатуры (GetKeyState), иначе kShift | kCtrl (самопроверка)
    static constexpr int kShift = 1, kCtrl = 2;
    Result keyDown(WPARAM vk, int mods = -1);
    Result character(wchar_t c); // WM_CHAR
    // Мышь — в координатах, где поле нарисовано последний раз (draw). clicks: 1, 2 — слово, 3 — всё поле; 0 — считать
    // самому (щелчки подряд за время двойного щелчка Windows, рядом друг с другом)
    Result mouseDown(float x, bool shift, int clicks = 0);
    Result mouseDrag(float x);

    struct Style {
        D2D1_COLOR_F text{0, 0, 0, 1}, selection{0, 0, 0, 0}, caret{0, 0, 0, 1};
        float caretWidth = 1;
        float caretTop = 0, caretBottom = 0; // px; оба равны — по высоте строки текста
        float caretDx = 0;                   // середина курсора правее границы букв на столько px (обычно 0 — на границе)
        float emptyCaretDx = 0;              // у пустого поля — середина от начала текста (минус — левее, перед подсказкой)
        float endPad = 0;                    // запас справа от курсора при прокрутке, px
        bool focused = true;                 // не в фокусе — без курсора, с начала текста (выделение — если есть)
        bool caretOn = true;                 // фаза мигания
    };
    // Текст по левому краю box, по высоте — по центру box (как Design::drawTextRaw); выделение под текстом, курсор поверх
    void draw(ID2D1DeviceContext* d2d, ID2D1SolidColorBrush* brush, const Font& font, RectF box, const Style& s);
    // Раскладка без рисования, с начала текста: поле только что получило фокус щелчком — курсор встаёт по месту щелчка
    // (нарисовано оно было без фокуса — тоже с начала)
    void place(const Font& font, RectF box);

    // Самопроверка
    size_t caret() const { return caret_; }
    size_t selStart() const { return std::min(caret_, anchor_); }
    size_t selEnd() const { return std::max(caret_, anchor_); }

private:
    struct Snapshot {
        std::wstring text;
        size_t caret = 0, anchor = 0;
    };
    enum class EditKind { None, Typing, Deleting, Other };
    void replaceSelection(std::wstring_view with, EditKind kind);
    void remember(EditKind kind); // снимок для отмены перед правкой (подряд набранное — одним снимком)
    void undo(bool redo);
    void moveTo(size_t pos, bool extend);
    size_t prevChar(size_t pos) const;
    size_t nextChar(size_t pos) const;
    size_t prevWord(size_t pos) const;
    size_t nextWord(size_t pos) const;
    void wordAt(size_t pos, size_t& from, size_t& to) const;
    bool copy(bool cut);
    bool paste();
    std::wstring shown() const; // что рисуется: текст или точки пароля
    void relayout(const Font& font, float height);
    float xOf(size_t pos) const; // px от начала текста
    size_t posAt(float x) const; // x — px окна (по последнему кадру)

    std::wstring text_;
    size_t caret_ = 0, anchor_ = 0;
    bool secure_ = false;
    std::vector<Snapshot> undo_, redo_;
    EditKind lastEdit_ = EditKind::None;
    // Последний кадр: раскладка и где она стояла (для мыши); прокрутка длинного текста
    ComPtr<IDWriteTextLayout> layout_;
    std::wstring layoutText_;
    float layoutH_ = 0, originX_ = 0, scroll_ = 0;
    // Протягивание после двойного щелчка — по словам; счёт щелчков подряд
    bool dragWords_ = false;
    size_t wordFrom_ = 0, wordTo_ = 0;
    ULONGLONG lastClickAt_ = 0;
    float lastClickX_ = 0;
    int clickRun_ = 0;
};

// Мигание курсора ввода без кадров в простое: будильник окна раз в полупериод (motion.caretBlink). Пока печатают и
// водят курсор, он виден — отсчёт начинается заново
class CaretBlink {
public:
    // Поле получило фокус (окно активно); тот же будильник — просто заново с фазы «виден»
    void start(HWND hwnd, UINT_PTR id, double halfPeriod) {
        hwnd_ = hwnd;
        id_ = id;
        half_ = halfPeriod;
        restart();
    }
    void stop() {
        if (running_ && hwnd_) KillTimer(hwnd_, id_);
        running_ = false;
        on_ = true;
    }
    void restart() {
        on_ = true;
        if (!hwnd_) return;
        SetTimer(hwnd_, id_, (UINT)std::max(50.0, half_ * 1000), nullptr);
        running_ = true;
    }
    // WM_TIMER: true — фаза сменилась, пора перерисовать
    bool onTimer(UINT_PTR id) {
        if (!running_ || id != id_) return false;
        on_ = !on_;
        return true;
    }
    bool on() const { return on_; }
    bool running() const { return running_; }

private:
    HWND hwnd_ = nullptr;
    UINT_PTR id_ = 0;
    double half_ = 0.53;
    bool on_ = true, running_ = false;
};

} // namespace tahoe
