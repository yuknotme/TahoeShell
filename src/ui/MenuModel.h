#pragma once
#include "common.h"

namespace tahoe {

struct MenuItem {
    std::wstring title;
    std::wstring shortcut;   // уже в виде для показа (⇧⌘N или Ctrl+Shift+N)
    std::string icon;        // значок слева — имя SF Symbol ("gearshape", "doc.on.doc")
    bool separator = false;
    // Заголовок раздела [M] rec16 («Размер» в меню модуля Пункта управления): серый, мельче, не выбирается
    bool header = false;
    bool enabled = true;
    bool checked = false;
    std::vector<MenuItem> children;
    // Подменю, которое строится при открытии (меню Win32 приложений обновляют пункты в этот момент)
    std::function<std::vector<MenuItem>()> populate;
    std::function<void()> action;

    bool hasSubmenu() const { return !children.empty() || (bool)populate; }
    bool selectable() const { return !separator && !header && enabled; }

    static MenuItem sep() {
        MenuItem m;
        m.separator = true;
        return m;
    }
    static MenuItem section(std::wstring title) {
        MenuItem m;
        m.title = std::move(title);
        m.header = true;
        m.enabled = false;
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
