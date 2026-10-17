#pragma once
#include "common.h"

namespace tahoe {

struct MenuItem {
    std::wstring title;
    std::wstring shortcut;   // уже в виде для показа (⇧⌘N или Ctrl+Shift+N)
    std::wstring icon;       // значок слева (символ шрифта Segoe Fluent Icons — аналог SF Symbols)
    bool separator = false;
    bool enabled = true;
    bool checked = false;
    std::vector<MenuItem> children;
    // Подменю, которое строится при открытии (меню Win32 приложений обновляют пункты в этот момент)
    std::function<std::vector<MenuItem>()> populate;
    std::function<void()> action;

    bool hasSubmenu() const { return !children.empty() || (bool)populate; }
    bool selectable() const { return !separator && enabled; }

    static MenuItem sep() {
        MenuItem m;
        m.separator = true;
        return m;
    }
};

// Заголовок в строке меню: логотип, имя приложения (жирным), «Файл», «Правка»…
struct MenuTitle {
    std::wstring title;
    bool bold = false;
    bool logo = false;
    std::function<std::vector<MenuItem>()> build; // пункты строятся при открытии — всегда свежие
};

} // namespace tahoe
