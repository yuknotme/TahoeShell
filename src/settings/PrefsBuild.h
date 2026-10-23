#pragma once
#include "settings/PrefsApp.h"

// Короткие конструкторы строк для описаний панелей (Panes*.cpp)
namespace tahoe::prefs::b {

// Цвета значков разделов (сквиркл с градиентом и белым символом). [M] s3 — цвет нижней части значка (сверху он светлее,
// theme.json → prefs.iconTopLight): синий 17/121/247, серый 131/131/135, чёрный 2/2/3, зелёный 66/192/80, красный
// «Уведомления» 249/60/62, «Звук» 251/63/75, голубой «Обои» 14/182/221; остальные — системные цвета Apple [A]
namespace tint {
constexpr Color blue{0.067f, 0.475f, 0.969f, 1}, gray{0.514f, 0.514f, 0.529f, 1}, black{0.01f, 0.01f, 0.015f, 1};
constexpr Color green{0.259f, 0.753f, 0.314f, 1}, red{0.976f, 0.235f, 0.243f, 1}, pink{0.984f, 0.247f, 0.294f, 1};
constexpr Color indigo{0.37f, 0.36f, 0.9f, 1}, cyan{0.055f, 0.714f, 0.867f, 1};
constexpr Color orange{1.0f, 0.58f, 0.0f, 1}, yellow{1.0f, 0.78f, 0.0f, 1}, purple{0.69f, 0.32f, 0.87f, 1}, teal{0.19f, 0.69f, 0.78f, 1};
constexpr Color white{0.97f, 0.97f, 0.98f, 1};
} // namespace tint

inline Icon icon(const char* symbol, Color c, float scale = 0.62f) { return Icon::sym(symbol, c, Color{1, 1, 1, 1}, scale); }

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

// Число и слово в нужной форме: 1 минута, 2 минуты, 5 минут
inline std::wstring ruCount(long long n, const wchar_t* one, const wchar_t* few, const wchar_t* many) {
    const long long m10 = n % 10, m100 = n % 100;
    const wchar_t* w = (m10 == 1 && m100 != 11) ? one : (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) ? few : many;
    return std::to_wstring(n) + L" " + w;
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
