#include "ui/TextEdit.h"

namespace tahoe {

namespace {

bool lowSurrogate(wchar_t c) { return c >= 0xDC00 && c <= 0xDFFF; }
// Знак, который не стоит отдельно от предыдущей буквы: ударение, вариант эмодзи, склейка
bool joiner(wchar_t c) {
    return (c >= 0x0300 && c <= 0x036F) || (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE00 && c <= 0xFE0F) ||
           c == 0x200D;
}
// Буква слова — буквы и цифры любого алфавита и подчёркивание (как у Mac: «file_name2» — одно слово)
bool wordChar(wchar_t c) { return c == L'_' || IsCharAlphaNumericW(c); }
bool spaceChar(wchar_t c) { return c == L' ' || c == 0x00A0 || c == L'\t'; }

} // namespace

void TextEdit::set(std::wstring text) {
    if (text == text_) return;
    text_ = std::move(text);
    caret_ = anchor_ = text_.size();
    undo_.clear();
    redo_.clear();
    lastEdit_ = EditKind::None;
}

void TextEdit::reset(std::wstring text) {
    text_ = std::move(text);
    caret_ = anchor_ = text_.size();
    undo_.clear();
    redo_.clear();
    lastEdit_ = EditKind::None;
    scroll_ = 0;
}

void TextEdit::moveToEnd() { moveTo(text_.size(), false); }

void TextEdit::selectAll() {
    anchor_ = 0;
    caret_ = text_.size();
    lastEdit_ = EditKind::None;
}

size_t TextEdit::prevChar(size_t pos) const {
    if (pos == 0) return 0;
    --pos;
    while (pos > 0 && (lowSurrogate(text_[pos]) || joiner(text_[pos]))) --pos;
    return pos;
}

size_t TextEdit::nextChar(size_t pos) const {
    const size_t n = text_.size();
    if (pos >= n) return n;
    ++pos;
    while (pos < n && (lowSurrogate(text_[pos]) || joiner(text_[pos]))) ++pos;
    return pos;
}

size_t TextEdit::prevWord(size_t pos) const {
    // Назад: пробелы и знаки до слова, потом само слово — к его началу
    while (pos > 0 && !wordChar(text_[prevChar(pos)])) pos = prevChar(pos);
    while (pos > 0 && wordChar(text_[prevChar(pos)])) pos = prevChar(pos);
    return pos;
}

size_t TextEdit::nextWord(size_t pos) const {
    // Вперёд, как Ctrl+→ у Windows: остаток слова и пробелы после него — к началу следующего слова
    const size_t n = text_.size();
    while (pos < n && wordChar(text_[pos])) pos = nextChar(pos);
    while (pos < n && !wordChar(text_[pos])) pos = nextChar(pos);
    return pos;
}

void TextEdit::wordAt(size_t pos, size_t& from, size_t& to) const {
    const size_t n = text_.size();
    from = to = std::min(pos, n);
    if (n == 0) return;
    if (from == n) from = prevChar(n); // щелчок за концом текста — по последнему слову
    const wchar_t c = text_[from];
    // Слово — целиком; пробелы — всей полосой; знак препинания — один
    auto same = [&](wchar_t x) { return wordChar(c) ? wordChar(x) : spaceChar(c) ? spaceChar(x) : false; };
    to = nextChar(from);
    while (from > 0 && same(text_[prevChar(from)])) from = prevChar(from);
    while (to < n && same(text_[to])) to = nextChar(to);
}

void TextEdit::moveTo(size_t pos, bool extend) {
    caret_ = std::min(pos, text_.size());
    if (!extend) anchor_ = caret_;
    lastEdit_ = EditKind::None;
}

void TextEdit::remember(EditKind kind) {
    // Набранное подряд (и подряд стёртое) отменяется целиком, как у Mac; сдвиг курсора начинает новую группу
    if ((kind == EditKind::Typing || kind == EditKind::Deleting) && kind == lastEdit_) return;
    undo_.push_back({text_, caret_, anchor_});
    if (undo_.size() > 100) undo_.erase(undo_.begin());
    redo_.clear();
    lastEdit_ = kind;
}

void TextEdit::replaceSelection(std::wstring_view with, EditKind kind) {
    remember(kind);
    const size_t a = selStart(), b = selEnd();
    text_.replace(a, b - a, with);
    caret_ = anchor_ = a + with.size();
}

void TextEdit::undo(bool redo) {
    auto& from = redo ? redo_ : undo_;
    auto& to = redo ? undo_ : redo_;
    if (from.empty()) return;
    to.push_back({text_, caret_, anchor_});
    Snapshot s = std::move(from.back());
    from.pop_back();
    text_ = std::move(s.text);
    caret_ = std::min(s.caret, text_.size());
    anchor_ = std::min(s.anchor, text_.size());
    lastEdit_ = EditKind::None;
}

bool TextEdit::copy(bool cut) {
    if (!hasSelection() || secure_) return false;
    const std::wstring part = text_.substr(selStart(), selEnd() - selStart());
    if (OpenClipboard(nullptr)) {
        EmptyClipboard();
        const size_t bytes = (part.size() + 1) * sizeof(wchar_t);
        if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
            if (void* p = GlobalLock(g)) {
                memcpy(p, part.c_str(), bytes);
                GlobalUnlock(g);
                if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
            } else {
                GlobalFree(g);
            }
        }
        CloseClipboard();
    }
    if (cut) replaceSelection(L"", EditKind::Other);
    return cut;
}

bool TextEdit::paste() {
    std::wstring add;
    if (OpenClipboard(nullptr)) {
        if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
            if (auto* s = static_cast<const wchar_t*>(GlobalLock(h))) {
                add = s;
                GlobalUnlock(h);
            }
        }
        CloseClipboard();
    }
    // Поле в одну строку: переводы строк и табуляция — пробелами (\r\n — одним), прочие управляющие — прочь
    std::wstring clean;
    clean.reserve(add.size());
    for (size_t i = 0; i < add.size(); ++i) {
        const wchar_t c = add[i];
        if (c == L'\r' && i + 1 < add.size() && add[i + 1] == L'\n') continue;
        if (c == L'\r' || c == L'\n' || c == L'\t') clean += L' ';
        else if (c >= 0x20 && c != 0x7F) clean += c;
    }
    if (clean.empty()) return false;
    replaceSelection(clean, EditKind::Other);
    return true;
}

TextEdit::Result TextEdit::keyDown(WPARAM vk, int mods) {
    const bool shift = mods < 0 ? GetKeyState(VK_SHIFT) < 0 : (mods & kShift) != 0;
    const bool ctrl = mods < 0 ? GetKeyState(VK_CONTROL) < 0 : (mods & kCtrl) != 0;
    if (mods < 0 && ctrl && GetKeyState(VK_MENU) < 0) return Result::Ignored; // AltGr — это буква, придёт в WM_CHAR
    switch (vk) {
    case VK_LEFT:
        // С выделением ← без Shift — к его началу (как у Mac), иначе на букву или слово назад
        if (hasSelection() && !shift && !ctrl) moveTo(selStart(), false);
        else moveTo(ctrl ? prevWord(caret_) : prevChar(caret_), shift);
        return Result::Moved;
    case VK_RIGHT:
        if (hasSelection() && !shift && !ctrl) moveTo(selEnd(), false);
        else moveTo(ctrl ? nextWord(caret_) : nextChar(caret_), shift);
        return Result::Moved;
    // Поле в одну строку: ↑ — в начало, ↓ — в конец, как у Mac (списки под полем владелец берёт себе раньше)
    case VK_UP:
    case VK_HOME: moveTo(0, shift); return Result::Moved;
    case VK_DOWN:
    case VK_END: moveTo(text_.size(), shift); return Result::Moved;
    case VK_DELETE:
        if (!hasSelection()) {
            if (caret_ >= text_.size()) return Result::Moved;
            anchor_ = caret_;
            caret_ = ctrl ? nextWord(caret_) : nextChar(caret_);
        }
        replaceSelection(L"", EditKind::Deleting);
        return Result::Changed;
    }
    if (!ctrl) return Result::Ignored;
    switch (vk) {
    case 'A': selectAll(); return Result::Moved;
    case 'C': copy(false); return Result::Moved;
    case 'X': return copy(true) ? Result::Changed : Result::Moved;
    case 'V': return paste() ? Result::Changed : Result::Moved;
    case 'Z': undo(shift); return Result::Changed;
    case 'Y': undo(true); return Result::Changed;
    }
    return Result::Ignored;
}

TextEdit::Result TextEdit::character(wchar_t c) {
    if (c == 8 || c == 127) { // Backspace; Ctrl+Backspace — слово
        if (!hasSelection()) {
            if (caret_ == 0) return Result::Moved;
            anchor_ = caret_;
            caret_ = c == 127 ? prevWord(caret_) : prevChar(caret_);
        }
        replaceSelection(L"", EditKind::Deleting);
        return Result::Changed;
    }
    // Enter, Esc, Tab и Ctrl+буква (их коды < 0x20) — не текст: решает владелец или keyDown
    if (c < 0x20) return Result::Ignored;
    const wchar_t one[1] = {c};
    replaceSelection(std::wstring_view(one, 1), EditKind::Typing);
    return Result::Changed;
}

TextEdit::Result TextEdit::mouseDown(float x, bool shift, int clicks) {
    if (clicks <= 0) {
        const ULONGLONG now = GetTickCount64();
        const bool again = clickRun_ > 0 && now - lastClickAt_ <= GetDoubleClickTime() &&
                           std::abs(x - lastClickX_) <= (float)GetSystemMetrics(SM_CXDOUBLECLK) / 2;
        clickRun_ = again ? clickRun_ % 3 + 1 : 1;
        lastClickAt_ = now;
        lastClickX_ = x;
        clicks = clickRun_;
    }
    const size_t p = posAt(x);
    dragWords_ = false;
    lastEdit_ = EditKind::None;
    if (clicks >= 3) {
        selectAll();
        return Result::Moved;
    }
    if (clicks == 2) {
        wordAt(p, wordFrom_, wordTo_);
        anchor_ = wordFrom_;
        caret_ = wordTo_;
        dragWords_ = true;
        return Result::Moved;
    }
    moveTo(p, shift);
    return Result::Moved;
}

TextEdit::Result TextEdit::mouseDrag(float x) {
    const size_t p = posAt(x);
    if (dragWords_) {
        // После двойного щелчка протягивание выделяет словами
        size_t f = 0, t = 0;
        wordAt(p, f, t);
        if (p < wordFrom_) {
            anchor_ = wordTo_;
            caret_ = f;
        } else {
            anchor_ = wordFrom_;
            caret_ = std::max(t, wordTo_);
        }
    } else {
        caret_ = p;
    }
    return Result::Moved;
}

std::wstring TextEdit::shown() const { return secure_ ? std::wstring(text_.size(), L'•') : text_; }

float TextEdit::xOf(size_t pos) const {
    if (!layout_ || layoutText_.empty() || pos == 0) return 0;
    FLOAT x = 0, y = 0;
    DWRITE_HIT_TEST_METRICS m{};
    const UINT32 n = (UINT32)layoutText_.size();
    if (pos >= n) layout_->HitTestTextPosition(n - 1, TRUE, &x, &y, &m);
    else layout_->HitTestTextPosition((UINT32)pos, FALSE, &x, &y, &m);
    return x;
}

size_t TextEdit::posAt(float x) const {
    if (!layout_ || layoutText_.empty()) return 0;
    BOOL trailing = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS m{};
    layout_->HitTestPoint(x - originX_, layoutH_ * 0.5f, &trailing, &inside, &m);
    size_t p = m.textPosition + (trailing ? m.length : 0);
    p = std::min(p, text_.size());
    while (p > 0 && p < text_.size() && (lowSurrogate(text_[p]) || joiner(text_[p]))) --p; // не посреди буквы
    return p;
}

void TextEdit::relayout(const Font& font, float height) {
    layoutText_ = shown();
    layoutH_ = height;
    layout_ = layoutText_.empty() ? nullptr : design().layoutRaw(font, layoutText_, 100000.0f, height);
}

void TextEdit::place(const Font& font, RectF box) {
    relayout(font, box.h);
    scroll_ = 0;
    originX_ = box.x;
}

void TextEdit::draw(ID2D1DeviceContext* d2d, ID2D1SolidColorBrush* brush, const Font& font, RectF box, const Style& s) {
    relayout(font, box.h);
    DWRITE_TEXT_METRICS tm{};
    DWRITE_LINE_METRICS lm{};
    if (layout_) {
        UINT32 lines = 0;
        layout_->GetMetrics(&tm);
        layout_->GetLineMetrics(&lm, 1, &lines);
    }
    const float textW = layout_ ? tm.widthIncludingTrailingWhitespace : 0.0f;
    const float cx = xOf(caret_);
    // Курсор всегда в поле: длинный текст уезжает влево; не в фокусе — с начала
    if (!s.focused) {
        scroll_ = 0;
    } else {
        const float room = std::max(1.0f, box.w - s.endPad);
        if (cx - scroll_ > room) scroll_ = cx - room;
        if (cx < scroll_) scroll_ = cx;
        scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, textW + s.endPad - box.w));
    }
    originX_ = box.x - scroll_;
    const float lineTop = box.y + (layout_ ? tm.top : (box.h - font.lineHeight) * 0.5f);
    const float lineH = layout_ ? lm.height : font.lineHeight;
    // Слева запас под курсор у начала текста; прокрученный текст обрезается ровно по краю поля
    const float left = scroll_ > 0.5f ? box.x : box.x - s.caretWidth - 2;
    d2d->PushAxisAlignedClip(D2D1::RectF(left, box.y, box.right() + s.caretWidth + 2, box.bottom()), D2D1_ANTIALIAS_MODE_ALIASED);
    if (s.focused && hasSelection() && layout_) {
        brush->SetColor(s.selection);
        d2d->FillRectangle(D2D1::RectF(originX_ + xOf(selStart()), lineTop, originX_ + xOf(selEnd()), lineTop + lineH), brush);
    }
    if (layout_) {
        brush->SetColor(s.text);
        d2d->DrawTextLayout(D2D1::Point2F(originX_, box.y), layout_.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_NONE);
    }
    if (s.focused && s.caretOn && !hasSelection()) {
        // Курсор — посередине границы букв: между буквами касается обеих поровну, как у Mac
        const float x = (layoutText_.empty() ? box.x + s.emptyCaretDx : originX_ + cx + s.caretDx) - s.caretWidth * 0.5f;
        const bool own = s.caretTop != s.caretBottom;
        brush->SetColor(s.caret);
        d2d->FillRectangle(D2D1::RectF(x, own ? s.caretTop : lineTop, x + s.caretWidth, own ? s.caretBottom : lineTop + lineH), brush);
    }
    d2d->PopAxisAlignedClip();
}

} // namespace tahoe
