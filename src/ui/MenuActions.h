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

// Напечатать текст в активном окне (SendInput, символы Юникода); перевод строки — Enter
void sendText(const std::wstring& text);

// Встроенные действия, которые можно указать в профилях меню ("action": "...").
// fg — окно, для которого строилось меню; tracker — чтобы найти все окна приложения.
// Call only after explicit confirmation. Does not force applications to quit.
bool requestPowerOff(bool reboot=false);
bool runBuiltinAction(const std::string& name, HWND fg, WindowTracker* tracker);
// Доступно ли действие сейчас (недоступное — серым, как у Mac): нет окна, окно нельзя развернуть, нечего вернуть…
bool builtinActionAvailable(const std::string& name, HWND fg, WindowTracker* tracker);
// «Об этом компьютере» (меню-логотип, действие "about-computer") — окно оболочки; без него — страница Windows
void setAboutComputerHook(std::function<void()> hook);

} // namespace tahoe
