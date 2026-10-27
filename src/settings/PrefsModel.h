#pragma once
#include "common.h"

#include <limits>

namespace tahoe::prefs {

// Значок строки и раздела: цветной сквиркл с белым символом SF (как значки «Системных настроек»), картинка, аватар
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

// Вариант выбора (кнопка выбора, сегменты, радиокнопки, плитки, цвета, строки таблицы)
struct Option {
    std::string key;
    std::wstring title;
    std::wstring detail;           // вторая колонка таблицы / подпись под плиткой
    Icon icon;                     // значок пункта меню / плитки
    Color color{0, 0, 0, 0};       // цвет кружка (акцент)
    bool enabled = true;
    bool separatorBefore = false;  // в меню — линия перед пунктом
};

enum class Kind {
    Nav,        // переход: значок, подпись (подзаголовок), значение справа, «›» — на подстраницу или действие
    Switch,     // переключатель справа
    Popup,      // кнопка выбора: значение и ⌃⌄ в кружке; меню ложится на кнопку
    Slider,     // ползунок справа (или на всю ширину под подписью — wide), деления, подписи и значки у краёв
    SliderPair, // два ползунка рядом (Размер Dock и увеличение)
    Segmented,  // сегменты: на всю ширину группы (wide) или справа
    Check,      // флажок слева с подписью
    Checks,     // подпись слева, справа несколько флажков с подписями
    Radio,      // заголовок и радиокнопки в столбик
    Button,     // подпись слева, кнопка справа
    Info,       // подпись и значение серым справа (можно выделить и скопировать)
    Text,       // текст внутри группы (сноска, пояснение)
    Header,     // шапка панели: большой значок, название, описание
    HeaderRow,  // строка-шапка (Wi-Fi, Bluetooth): значок 30, название, описание, переключатель
    Swatches,   // цвета акцента
    Tiles,      // плитки-картинки с подписями (Оформление)
    List,       // таблица с выбором (разрешения, устройства звука)
    Stepper,    // число со стрелками
    Field,      // поле ввода
    Status,     // кружок состояния и текст, справа — кнопка
    Progress,   // полоса заполнения (хранилище), сегменты
    Buttons,    // кнопки в ряд справа (шапка «Обоев» [M] s4: «Заставка…»): options — подписи, choose — нажатие
    Profile,    // шапка по центру без подложки: аватар 100, имя, почта (учётная запись [M] s2) или монитор с обоями и модель
                // («Описание» [M] s3, wide); value — строка под именем
    Custom,     // своё рисование
};

struct DrawCtx; // PrefsWindow.h

struct Row {
    Kind kind = Kind::Info;
    std::string id;                // стабильный ключ: анимации, поиск, переход сюда из поиска
    std::wstring title;
    std::wstring subtitle;         // мелко под подписью (Nav: «Наклейки, Звуки»)
    std::wstring desc;             // описание серым под подписью (переносится)
    std::wstring link;             // «Подробнее…» в конце описания
    std::function<void()> linkAction;
    std::wstring value;            // значение справа (Info, Nav), подпись кнопки (Button)
    std::wstring note;             // Button: серый текст перед кнопкой («США и Русская  Изменить…» [M] s8)
    float iconSize = 0;            // сторона значка слева, pt (0 — 22, а у строки с подзаголовком — bigIconSize)
    float iconX = 0;               // центр значка от края строки, pt (0 — по виду строки)
    float textX = 0;               // начало подписи от края строки, pt (0 — по виду строки)
    Icon icon;
    bool enabled = true;
    bool bold = false;             // подпись полужирным (заголовок раздела внутри группы)
    bool wide = false;             // элемент на всю ширину (сегменты, ползунок под подписью)
    int indent = 0;                // отступ подписи (строки «когда …» под «Показывать уведомления:»)
    bool spinner = false;          // индикатор ожидания справа (вместо значения)
    bool info = false;             // кнопка «ⓘ» справа
    std::function<void()> infoAction;
    std::string infoSymbol;        // символ кнопки справа вместо «ⓘ» («ellipsis.circle» у известных сетей Wi-Fi)
    std::vector<std::string> trailing; // символы перед кнопкой/«›» серым (замок и сила сигнала у сетей Wi-Fi [M]);
                                   // «tahoe.wifi1…3» — веер Wi-Fi с заполненными дугами по силе сигнала
    std::string accessory;         // Popup: символ-кнопка справа от неё («play.circle» — прослушать), нажатие — infoAction
    std::wstring checkTitle;       // Slider: флажок под ползунком справа («Выключить звук») [M] s6
    bool checkHidden = false;      // Check: место флажка пустое (строка «Часы» в списке с флажками [M] s5); value — кнопка
                                   // справа, action — её нажатие
    std::function<bool()> checkGet;
    std::function<void(bool)> checkSet;
    Color statusColor{0, 0, 0, 0}; // Status/Nav: кружок состояния перед подзаголовком
    std::vector<std::string> keywords; // для поиска (кроме подписи)

    // Переключатель, флажок
    std::function<bool()> get;
    std::function<void(bool)> set;
    // Выбор
    std::vector<Option> options;
    std::function<std::string()> choice;
    std::function<void(const std::string&)> choose;
    std::vector<std::function<bool()>> checksGet;          // Checks: состояние каждого флажка (options — подписи)
    std::vector<std::function<void(bool)>> checksSet;
    // Ползунок, степпер
    std::function<double()> number;
    std::function<void(double value, bool final)> setNumber;
    double min = 0, max = 1, step = 0;
    int ticks = 0;
    bool fill = true;              // Slider: синяя заливка до ручки (у «Баланса» [M] s6 её нет — дорожка серая)
    // Slider: значение-«фиксатор» — ручка, подтянутая к нему ближе theme.slider.detent pt, встаёт ровно на него (середина
    // «Баланса»: иначе в ноль не попасть); NaN — нет
    double detent = std::numeric_limits<double>::quiet_NaN();
    std::wstring minLabel, maxLabel;
    std::string minIcon, maxIcon;
    std::function<std::wstring(double)> format;            // Stepper/Slider: текст значения
    // Второй ползунок (SliderPair): подпись, значение, края
    std::wstring title2, minLabel2, maxLabel2;
    std::function<double()> number2;
    std::function<void(double value, bool final)> setNumber2;
    double min2 = 0, max2 = 1;
    int ticks2 = 0;
    // Кнопка, переход
    std::function<void()> action;
    std::string target;            // Nav: id подстраницы
    bool chevron = true;           // Nav: «›» справа
    // Progress: доли сегментов и их цвета, подпись внутри
    std::vector<std::pair<double, Color>> segments;
    // Поле ввода
    std::function<std::wstring()> text;
    std::function<void(const std::wstring&)> setText;
    std::wstring placeholder;
    bool secure = false;           // пароль: точки вместо букв, без копирования
    std::function<bool()> reveal;  // у пароля стоит «Показать пароль» — буквами
    // Своё рисование: высота по ширине, рисование, мышь (true — обработано)
    std::function<float(float width)> height;
    std::function<void(DrawCtx&)> draw;
    std::function<bool(UINT msg, float x, float y)> mouse;
    // List с шапкой — таблица с кнопками «+ −» внизу [M] s8 «Объекты входа»: add — «+», remove — «−» (по выбранной строке,
    // choice); split — где второй столбец (доля ширины; 0 — 0.64, как у «Имя | Тип» в «Звуке»)
    std::function<void()> add;
    std::function<void()> remove;
    // List: меню строки по правому щелчку (key — строка): пункты (key пункта — команда) и что делать с выбранным
    std::function<std::vector<Option>(const std::string& key)> optionMenu;
    std::function<void(const std::string& key, const std::string& cmd)> optionMenuChoose;
    float split = 0;
    bool inlineOptions = false;    // Radio: варианты в строку справа, подпись слева [M] s8 «Язык и регион»
};

struct Group {
    std::wstring title;            // заголовок раздела над группой
    std::wstring desc;             // описание под заголовком раздела
    std::vector<Row> rows;
    bool plain = false;            // без подложки (кнопки, картинка)
    std::string id;
    std::wstring titleLink;        // серая ссылка справа в строке заголовка («Показать все (34)» [M] s4/s7)
    std::function<void()> titleLinkAction;
    std::string titleSymbol;       // символ перед заголовком (папка в «Обоях» [M] s4)
    bool flush = false;            // заголовок вровень с содержимым, без отступа строки (галерея «Обоев» [M] s4)
    float rowHeight = 0;           // высота строк со значком, pt (0 — обычная; учётная запись [M] s2 — 42)
    bool bleed = false;            // во всю ширину колонки — от боковой панели до края окна (полоса «Дисплеев» [M] s4)
    // Слева от группы — своя картинка (превью обоев в шапке [M] s4): размер в pt, группа сдвигается вправо
    float leadingWidth = 0, leadingHeight = 0;
    std::function<void(DrawCtx&)> leadingDraw;
};

// Кнопки внизу панели («Дополнительно…», «?»)
struct FooterButton {
    std::wstring title;
    std::function<void()> action;
    std::vector<Option> menu;      // «··· ⌄» — меню вместо действия
    std::function<void(const std::string&)> choose;
};

struct Page {
    std::string id;
    std::wstring title, subtitle;  // заголовок панели инструментов (и подзаголовок с символом, как у «Аккумулятора»)
    std::string subtitleIcon;
    std::vector<Group> groups;
    std::vector<FooterButton> buttons;
    bool help = true;
    std::wstring helpUri;          // «?» — справка Windows по теме (ms-settings / support.microsoft.com)
    bool toolbarTitleAlways = false; // заголовок виден и без прокрутки (у панелей без шапки)
    int pinned = 0;                // первые группы — неподвижная шапка («Обои» [M] s4): под ней линия, остальное
                                   // прокручивается под линией
};

// Лист (sheet) и предупреждение
struct Sheet {
    std::wstring title;            // крупный заголовок (лист) / жирный заголовок (предупреждение)
    std::wstring message;
    Icon icon;
    std::vector<Group> groups;     // содержимое листа — те же группы строк
    struct Button {
        std::wstring title;
        std::function<void()> action;
        bool primary = false;      // синяя кнопка (Enter)
        bool cancel = false;       // Esc
        bool destructive = false;
    };
    std::vector<Button> buttons;
    bool alert = false;            // предупреждение (узкое, значок сверху, кнопки во всю ширину)
    // [M] s8 «Сочетания клавиш…»: заголовок 13 pt и описание 11 pt по тексту строк (а не крупный заголовок листа)
    bool smallHeader = false;
    float width = 0;               // pt; 0 — по умолчанию
    std::function<bool(double dt)> tick; // обратный отсчёт и т.п.: true — перерисовать
};

} // namespace tahoe::prefs
