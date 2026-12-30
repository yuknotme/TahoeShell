#include "settings/PrefsBuild.h"
#include "core/Lang.h"

namespace tahoe::prefs {
using namespace b;
namespace {
void cityDialog(const Ctx& c) {
    auto name=std::make_shared<std::wstring>(c.theme().board.city);
    Sheet sheet;
    sheet.title=L"Город для прогноза";
    Row city;city.kind=Kind::Field;city.id="board.city.name";city.title=L"Город";
    city.placeholder=L"Например, Казань";
    city.text=[name]{return *name;};
    city.setText=[name](const std::wstring& v){*name=v;};
    sheet.groups.push_back(group({city},L"",L"Можно добавить страну через запятую. Пустое поле удалит город и отключит запросы."));
    sheet.buttons={{L"Отменить",{},false,true},{L"Готово",[c,name]{
        auto cityName=board::cleanCity(*name);
        if(cityName.empty() && name->find_first_not_of(L' ')!=name->npos) {
            c.alert(L"Проверьте название города",L"Введите от 2 до 80 символов. Допустимы буквы, цифры, пробел, точка, запятая, дефис и апостроф.",{{L"ОК",{},true,false}});
            return;
        }
        if(cityName.empty()) c.setUsers({{"theme.board.city",Json("")},{"theme.board.forecast",Json(false)}});
        else c.setUser("theme.board.city",Json(narrow(cityName)));
    },true,false}};
    c.sheet(std::move(sheet));
}
}
void registerDesktopBoard(Registry& registry) {
    registry.page("dock/board",[](const Ctx& c) {
        Page p;p.title=L"Стопки и виджеты";
        auto flag=[c](std::string id){return [c,key="theme.board."+id](bool b){c.setUser(key,Json(b));};};
        auto mode=[c](std::string id){return [c,key="theme.board."+id](const std::string& value){c.setUser(key,Json(value));};};
        auto& settings=c.theme().board;
        auto stack=toggle("board.stacks",L"Использовать стопки",[c]{return c.theme().board.stacks;},flag("stacks"),
            L"Стопки показывают значки с каждого экрана отдельно. Файлы остаются на месте. Выключите стопки, чтобы вернуть обычный рабочий стол Windows.");
        auto groupBy=popup("board.group",L"Группировать стопки",{opt("kind",L"По типу"),opt("date",L"По дате изменения")},
            [c]{return c.theme().board.groupDates?"date":"kind";},mode("group"));
        auto wall=popup("board.wall",L"Обои в режиме стопок",{opt("system",L"Обои Windows"),opt("sky",L"Залив · по времени суток"),
            opt("dawn",L"Залив · утро"),opt("night",L"Залив · ночь")},[c]{return c.theme().board.wall;},mode("wall"));
        groupBy.enabled=wall.enabled=settings.stacks;
        p.groups.push_back(group({stack,groupBy,wall},L"Рабочий стол",
            L"Щелчок раскрывает стопку. Двойной щелчок открывает файл. В контекстном меню можно показать файл в Проводнике или быстро посмотреть его."));
        auto widgets=toggle("board.widgets",L"Показывать виджеты",[c]{return c.theme().board.widgets;},flag("widgets"));
        auto lock=toggle("board.locked",L"Закрепить виджеты",[c]{return c.theme().board.locked;},flag("locked"));
        auto side=popup("board.anchor",L"Начинать размещение",{opt("left",L"Слева"),opt("right",L"Справа")},
            [c]{return c.theme().board.right?"right":"left";},mode("anchor"));
        auto scale=popup("board.size",L"Размер виджетов",{opt("small",L"Маленький"),opt("normal",L"Обычный"),opt("large",L"Большой")},
            [c]{auto s=c.theme().board.size;return s<1?"small":s>1?"large":"normal";},mode("size"));
        auto style=popup("board.look",L"Оформление виджетов",{opt("auto",L"Автоматически"),opt("light",L"Светлое"),
            opt("dark",L"Тёмное"),opt("color",L"Цветное")},[c]{return c.theme().board.look;},mode("look"));
        auto reset=button("board.reset",L"Расположение и ширина",L"Сбросить",[c]{c.setUser("theme.board.layout",Json::array());});
        p.groups.push_back(group({widgets,side,scale,style,lock,reset},L"Виджеты",
            L"Перетащите виджет на свободное место или на другой экран. Чтобы изменить ширину, щёлкните по нему правой кнопкой."));
        std::vector<Row> list;
        for(size_t i=0;i<board::count;++i) {
            auto key=std::string(board::ids[i]);
            list.push_back(toggle("board."+key,board::title(board::Widget(i)),[c,i]{return c.theme().board.enabled[i];},flag(key)));
        }
        p.groups.push_back(group(std::move(list),L"На рабочем столе"));
        auto weather=toggle("board.forecast",L"Получать погоду из Open-Meteo",[c]{return c.theme().board.forecast;},
            flag("forecast"),L"Для личного некоммерческого использования. Сервису отправляются введённое название города и координаты его центра. Геолокация компьютера не используется.");
        weather.enabled=!settings.city.empty() || settings.forecast;
        auto city=button("board.city",L"Город",settings.city.empty()?lang::tr(L"Выбрать…"):settings.city,[c]{cityDialog(c);});
        auto credit=button("board.attribution",L"Open-Meteo · CC BY 4.0",L"О сервисе",[c]{c.open(L"https://open-meteo.com/en/terms");});
        p.groups.push_back(group({city,weather,credit},L"Погода",
            L"Запросы выполняются только при включённом виджете погоды. Температура округляется до целых градусов, а код погоды преобразуется в описание."));
        return p;
    });
}
} // namespace tahoe::prefs
