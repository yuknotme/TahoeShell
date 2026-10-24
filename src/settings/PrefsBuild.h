#pragma once
#include "settings/PrefsApp.h"
#include "core/Lang.h"
#include "platform/AppleIcons.h"

// Короткие конструкторы строк для описаний панелей (Panes*.cpp)
namespace tahoe::prefs::b {

// Цвета значков разделов (сквиркл с градиентом и белым символом). [M] s3 — цвет нижней части значка (сверху он светлее,
// theme.json → prefs.iconTopLight): синий 17/121/247, серый 131/131/135, чёрный 2/2/3, зелёный 66/192/80, красный
// «Уведомления» 249/60/62, «Звук» 251/63/75, голубой «Обои» 14/182/221; остальные — системные цвета Apple [A]
// Цвета значков разделов [M] несжатые снимки Mac (c-00.24.53): на мониторе синий 75/69/255, зелёный 0/222/91, красный
// 255/0/0, розовый 255/0/55, индиго 124/0/251, голубой 34/188/240, серый 146/145/151 — здесь те же цвета в sRGB через
// профиль монитора (окно пересчитывает их обратно, colorProfiles)
namespace tint {
constexpr Color blue{0.059f, 0.522f, 0.973f, 1}, gray{0.576f, 0.580f, 0.596f, 1}, black{0.01f, 0.01f, 0.015f, 1};
constexpr Color green{0.290f, 0.784f, 0.353f, 1}, red{0.984f, 0.267f, 0.263f, 1}, pink{0.984f, 0.282f, 0.329f, 1};
constexpr Color indigo{0.40f, 0.478f, 0.961f, 1}, cyan{0.071f, 0.769f, 0.918f, 1};
constexpr Color orange{1.0f, 0.58f, 0.0f, 1}, yellow{1.0f, 0.78f, 0.0f, 1}, purple{0.69f, 0.32f, 0.87f, 1}, teal{0.19f, 0.69f, 0.78f, 1};
constexpr Color white{0.97f, 0.97f, 0.98f, 1};
} // namespace tint

inline Icon icon(const char* symbol, Color c, float scale = 0.62f) { return Icon::sym(symbol, c, Color{1, 1, 1, 1}, scale); }
// Значок Mac из выгрузки (platform/AppleIcons.h: пакет «Системных настроек», «app:…», «type:…»); без выгрузки — свой
inline Icon apple(const char* spec, Icon own) {
    own.apple = widen(spec);
    return own;
}
// Значок программы Windows (картинка image): у программы с двойником на Mac — его значок Apple, как в Dock
inline Icon appIcon(const std::wstring& image, const std::wstring& name, const std::wstring& exe = {}, const std::wstring& aumid = {}) {
    Icon i = Icon::img(image);
    const std::wstring twin = appleicons::macTwin(name, exe, aumid);
    if (!twin.empty()) i.apple = L"app:" + twin;
    return i;
}

inline Option opt(std::string key, std::wstring title, bool separatorBefore = false) {
    Option o;
    o.key = std::move(key);
    o.title = std::move(title);
    o.separatorBefore = separatorBefore;
    return o;
}

inline Option colorOpt(std::string key, std::wstring title, Color c, bool separatorBefore = false) {
    Option o = opt(std::move(key), std::move(title), separatorBefore);
    o.color = c;
    return o;
}

inline Row header(std::wstring title, Icon ic, std::wstring desc, std::wstring link = {}, std::function<void()> linkAction = {}) {
    Row r;
    r.kind = Kind::Header;
    r.id = "header";
    r.title = std::move(title);
    r.icon = std::move(ic);
    r.desc = std::move(desc);
    r.link = std::move(link);
    r.linkAction = std::move(linkAction);
    return r;
}

// Карточка-шапка панели [M] s5, s8 («Конфиденциальность», «Универсальный доступ», Spotlight): значок 30, название,
// описание со ссылкой; без переключателя
inline Row headerCard(std::string id, std::wstring title, Icon ic, std::wstring desc, std::wstring link = {}, std::function<void()> act = {}) {
    Row r;
    r.kind = Kind::HeaderRow;
    r.id = std::move(id);
    r.title = std::move(title);
    r.icon = std::move(ic);
    r.desc = std::move(desc);
    r.link = std::move(link);
    r.linkAction = std::move(act);
    return r;
}

// Справка «?» — руководство пользователя Mac на языке интерфейса
inline std::wstring appleHelp(const wchar_t* topic) {
    return std::wstring(L"https://support.apple.com/") + (lang::en() ? L"en-us" : L"ru-ru") + L"/guide/mac-help/" + topic + L"/mac";
}

// Срок в меню: «1 минута», «2 минуты», «5 минут» — у английского Mac «For 1 minute», «For 2 minutes»
inline std::wstring forCount(long long n, const wchar_t* one, const wchar_t* few, const wchar_t* many, const wchar_t* enOne,
                             const wchar_t* enMany) {
    const std::wstring s = lang::plural(n, one, few, many, enOne, enMany);
    return lang::en() ? L"For " + s : s;
}

inline Row nav(std::string id, std::wstring title, Icon ic, std::string target, std::wstring value = {}) {
    Row r;
    r.kind = Kind::Nav;
    r.id = std::move(id);
    r.title = std::move(title);
    r.icon = std::move(ic);
    r.target = std::move(target);
    r.value = std::move(value);
    return r;
}

inline Row action(std::string id, std::wstring title, Icon ic, std::function<void()> act, std::wstring value = {}) {
    Row r = nav(std::move(id), std::move(title), std::move(ic), {}, std::move(value));
    r.action = std::move(act);
    return r;
}

inline Row toggle(std::string id, std::wstring title, std::function<bool()> get, std::function<void(bool)> set, std::wstring desc = {}) {
    Row r;
    r.kind = Kind::Switch;
    r.id = std::move(id);
    r.title = std::move(title);
    r.get = std::move(get);
    r.set = std::move(set);
    r.desc = std::move(desc);
    return r;
}

inline Row check(std::string id, std::wstring title, std::function<bool()> get, std::function<void(bool)> set, Icon ic = {}) {
    Row r;
    r.kind = Kind::Check;
    r.id = std::move(id);
    r.title = std::move(title);
    r.get = std::move(get);
    r.set = std::move(set);
    r.icon = std::move(ic);
    return r;
}

inline Row popup(std::string id, std::wstring title, std::vector<Option> opts, std::function<std::string()> get,
                 std::function<void(const std::string&)> set, std::wstring desc = {}) {
    Row r;
    r.kind = Kind::Popup;
    r.id = std::move(id);
    r.title = std::move(title);
    r.options = std::move(opts);
    r.choice = std::move(get);
    r.choose = std::move(set);
    r.desc = std::move(desc);
    return r;
}

inline Row radio(std::string id, std::wstring title, std::vector<Option> opts, std::function<std::string()> get,
                 std::function<void(const std::string&)> set) {
    Row r = popup(std::move(id), std::move(title), std::move(opts), std::move(get), std::move(set));
    r.kind = Kind::Radio;
    return r;
}

inline Row segmented(std::string id, std::wstring title, std::vector<Option> opts, std::function<std::string()> get,
                     std::function<void(const std::string&)> set, bool wide = false) {
    Row r = popup(std::move(id), std::move(title), std::move(opts), std::move(get), std::move(set));
    r.kind = Kind::Segmented;
    r.wide = wide;
    return r;
}

inline Row slider(std::string id, std::wstring title, double mn, double mx, std::function<double()> get,
                  std::function<void(double, bool)> set) {
    Row r;
    r.kind = Kind::Slider;
    r.id = std::move(id);
    r.title = std::move(title);
    r.min = mn;
    r.max = mx;
    r.number = std::move(get);
    r.setNumber = std::move(set);
    return r;
}

inline Row button(std::string id, std::wstring title, std::wstring caption, std::function<void()> act, std::wstring desc = {}) {
    Row r;
    r.kind = Kind::Button;
    r.id = std::move(id);
    r.title = std::move(title);
    r.value = std::move(caption);
    r.action = std::move(act);
    r.desc = std::move(desc);
    return r;
}

inline Row info(std::string id, std::wstring title, std::wstring value) {
    Row r;
    r.kind = Kind::Info;
    r.id = std::move(id);
    r.title = std::move(title);
    r.value = std::move(value);
    return r;
}

inline Row text(std::string id, std::wstring t, std::wstring link = {}, std::function<void()> linkAction = {}) {
    Row r;
    r.kind = Kind::Text;
    r.id = std::move(id);
    r.desc = std::move(t);
    r.link = std::move(link);
    r.linkAction = std::move(linkAction);
    return r;
}

inline Row status(std::string id, std::wstring title, Color dot, std::wstring caption = {}, std::function<void()> act = {}) {
    Row r;
    r.kind = Kind::Status;
    r.id = std::move(id);
    r.title = std::move(title);
    r.statusColor = dot;
    r.value = std::move(caption);
    r.action = std::move(act);
    return r;
}

inline Group group(std::vector<Row> rows, std::wstring title = {}, std::wstring desc = {}) {
    Group g;
    g.rows = std::move(rows);
    g.title = std::move(title);
    g.desc = std::move(desc);
    return g;
}

inline FooterButton footer(std::wstring title, std::function<void()> act) {
    FooterButton f;
    f.title = std::move(title);
    f.action = std::move(act);
    return f;
}

// Значение «по пути» в user.json как строка (для кнопок выбора) и запись обратно
inline std::string jsonKey(const Json& j) {
    if (j.type() == Json::Type::Bool) return j.boolean() ? "true" : "false";
    if (j.isNumber()) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%g", j.num());
        return buf;
    }
    return j.str("");
}

inline Json jsonValue(const std::string& v) {
    if (v == "true" || v == "false") return Json(v == "true");
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    if (!v.empty() && end && *end == 0) return Json(d);
    return Json(v);
}

} // namespace tahoe::prefs::b
