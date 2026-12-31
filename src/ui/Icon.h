#pragma once
#include "common.h"

namespace tahoe {

// Значок строки, раздела, пункта меню: цветной сквиркл с белым символом SF (как значки «Системных настроек»), символ без
// подложки, картинка, аватар, кружок цвета. Рисует ui/AppWindow::drawIcon (общий для окон-приложений: «Системные
// настройки», Finder)
struct Icon {
    enum class Type { None, Symbol, Bluetooth, Image, Avatar, Dot, Plain } type = Type::None;
    std::string symbol;            // имя SF Symbol
    Color tint{0.56f, 0.56f, 0.58f, 1};
    Color glyph{1, 1, 1, 1};
    std::wstring image;            // png/ico/exe — картинка (значок приложения, аватар)
    std::wstring text;             // аватар без фото — инициалы (как монограмма на Mac)
    float glyphScale = 0.62f;      // кегль символа в долях стороны значка
    // Значок Apple из выгрузки с Mac — пакет «Системных настроек» («Wi-Fi.appex»…); его нет — рисуется значок выше
    std::wstring apple;

    static Icon sym(std::string s, Color tint, Color glyph = Color{1, 1, 1, 1}, float scale = 0.62f) {
        Icon i;
        i.type = Type::Symbol;
        i.symbol = std::move(s);
        i.tint = tint;
        i.glyph = glyph;
        i.glyphScale = scale;
        return i;
    }
    static Icon plain(std::string s, Color glyph) { // символ без подложки
        Icon i;
        i.type = Type::Plain;
        i.symbol = std::move(s);
        i.glyph = glyph;
        return i;
    }
    static Icon img(std::wstring path) {
        Icon i;
        i.type = Type::Image;
        i.image = std::move(path);
        return i;
    }
    static Icon dot(Color c) { // кружок цвета (меню цветов, состояние)
        Icon i;
        i.type = Type::Dot;
        i.tint = c;
        return i;
    }
    bool empty() const { return type == Type::None; }
};

} // namespace tahoe
