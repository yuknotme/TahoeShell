#pragma once
#include "common.h"

namespace tahoe {

// Куда меню встаёт от точки привязки: под ней (левым верхним углом — строка меню, контекстные меню), над ней (по
// центру — иконка Dock внизу), справа или слева от неё (по центру по высоте — иконка Dock слева или справа)
enum class MenuPlace { Below, Above, Right, Left };

// Картинка-значок пункта (значок программы или файла — «Недавние объекты»): BGRA, премультиплицированная альфа
struct MenuImage {
    int width = 0, height = 0;
    std::vector<uint8_t> bgra;
};

struct MenuItem {
    std::wstring title;
    std::wstring shortcut;   // уже в виде для показа (⇧⌘N или Ctrl+Shift+N)
    std::string icon;        // значок слева — имя SF Symbol ("gearshape", "doc.on.doc")
    Color dotColor{0, 0, 0, 0}; // вместо значка — кружок цвета [M] «Цвет выделенного текста» в «Оформлении» Tahoe
    std::shared_ptr<const MenuImage> image; // вместо символа — картинка (значок программы, документа)
    bool separator = false;
    // Название — имя файла, программы, устройства или уже собранная строка с таким именем: рисуется как есть, без
    // перевода (core/Lang.h) — иначе файл «Документы» в английском интерфейсе стал бы «Documents»
    bool raw = false;
    // Заголовок раздела [M] rec16 («Размер» в меню модуля Пункта управления): серый, мельче, не выбирается
    bool header = false;
    // Поле поиска вверху меню [M] «Справка» у Mac: пока меню открыто, набор букв идёт в поле (title — набранное),
    // под полем — пункты всех меню строки, в названии которых есть набранное (MenuController::updateSearch)
    bool search = false;
    bool enabled = true;
    bool checked = false;
    bool diamond = false; // ◇ в колонке галочки — свёрнутое окно [M] A4, A9 (у активного — галочка)
    std::string titleIcon; // символ SF в самой строке перед названием (значок окна в списке окон), остальные строки не сдвигает
    std::vector<MenuItem> children;
    // Подменю, которое строится при открытии (меню Win32 приложений обновляют пункты в этот момент)
    std::function<std::vector<MenuItem>()> populate;
    // Подменю, чьи пункты собираются в другом потоке (меню Windows): deliver — позже, в потоке интерфейса. Пока ждём —
    // ничего, дольше motion.menu.asyncWait — «Загрузка…», потом пункты на её месте
    std::function<void(std::function<void(std::vector<MenuItem>)> deliver)> populateAsync;
    std::function<void()> action;

    bool hasSubmenu() const { return !children.empty() || (bool)populate || (bool)populateAsync; }
    bool selectable() const { return !separator && !header && !search && enabled; }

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

// Заголовок в строке меню: логотип, имя приложения (жирным), «Файл», «Правка»… Уже на языке интерфейса (или самой
// программы) — строка меню рисует его как есть
struct MenuTitle {
    std::wstring title;
    bool bold = false;
    bool logo = false;
    std::function<std::vector<MenuItem>()> build; // пункты строятся при открытии — всегда свежие
    // Пункты, которые собираются в другом потоке (меню через UI Automation, состояние окна Проводника): меню открывается
    // сразу с тем, что дал build (прошлые пункты или «Загрузка…»), deliver — настоящие, позже, в потоке интерфейса
    std::function<void(std::function<void(std::vector<MenuItem>)> deliver)> buildAsync;
};

} // namespace tahoe
