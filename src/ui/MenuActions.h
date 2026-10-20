#pragma once
#include "common.h"

namespace tahoe {

class WindowTracker;

// Сочетание клавиш из строки «Ctrl+Shift+N».
struct KeyCombo {
    bool ctrl = false, shift = false, alt = false, win = false;
    WORD vk = 0;
    std::wstring keyName;    // как показывать саму клавишу (знак Mac: ⎋ ↩ ⇥ …)
    std::wstring keyNameWin; // как показывать в стиле Windows (Esc, Enter, Tab…); пусто — как keyName
    bool valid() const { return vk != 0; }
};

KeyCombo parseKeys(const std::wstring& text);
// Mac-стиль: ⌃⌥⇧⌘N (Ctrl показывается как ⌘ — на Windows он играет роль Command). Иначе — Ctrl+Shift+N.
std::wstring formatShortcut(const KeyCombo& k, bool macStyle);
// Нажать сочетание в активном окне (SendInput). Сначала отпускаем модификаторы, зажатые пользователем.
void sendKeys(const KeyCombo& k);

// Встроенные действия, которые можно указать в профилях меню ("action": "...").
// fg — окно, для которого строилось меню; tracker — чтобы найти все окна приложения.
bool runBuiltinAction(const std::string& name, HWND fg, WindowTracker* tracker);

} // namespace tahoe
