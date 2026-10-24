#pragma once
#include <cstdint>
#include <initializer_list>
#include <set>
#include <string>
#include <string_view>

// Язык интерфейса TahoeShell — русский или английский (docs/architecture.md → «Язык интерфейса»).
// Исходные строки в коде и меню — русские; английские берутся из таблицы config/lang/en.json (русская строка → английская,
// как в macOS). Перевод делает сам рисунок текста (Design::layout): любая строка, которая есть в таблице, выходит
// по-английски, поэтому названия и подписи переводить в коде не нужно. Составные строки (числа, имена, «%») собираются
// через trf/plural/number — их шаблоны тоже в таблице.
namespace tahoe::lang {

enum class Lang { Ru, En };

// Настройка из theme.language: "auto" — как язык интерфейса Windows (русский — русский, любой другой — английский),
// "ru", "en". Таблица — <configDir>\lang\en.json; при каждом вызове (перечитывание конфига) — заново, если файл менялся
void configure(const std::wstring& configDir, const std::string& setting);
void force(const std::string& lang); // --lang ru|en: поверх настроек (снимки, самопроверка); "" — снять
Lang current();
inline bool en() { return current() == Lang::En; }
Lang system();                       // язык интерфейса Windows
uint64_t generation();               // меняется при смене языка или таблицы — кэши строк перестраиваются

// Перевод строки интерфейса (нет в таблице или язык русский — сама строка)
std::wstring tr(std::wstring_view ru);
// Английская строка из таблицы при любом языке интерфейса (поиск находит и по-английски); нет в таблице — пусто
std::wstring english(std::wstring_view ru);
// Перевод в особом месте, где одна русская строка по-английски другая: сначала ключ «context|ru», потом просто ru.
// «меню|Отменить» — Undo (пункт меню), просто «Отменить» — Cancel (кнопка); «имя|Новая папка» — «untitled folder»
std::wstring trc(std::wstring_view context, std::wstring_view ru);
// Шаблон с подстановками {0}, {1}…: сначала перевод шаблона, потом подстановка
std::wstring trf(std::wstring_view ru, std::initializer_list<std::wstring_view> args);
// Число и слово в нужной форме: русские «объект / объекта / объектов», английские «item / items»
std::wstring plural(long long n, std::wstring_view ru1, std::wstring_view ru2, std::wstring_view ru5, std::wstring_view en1,
                    std::wstring_view enMany);
// Число с разделителем языка («1,5» / «1.5»); decimals < 0 — лишние нули справа убираются
std::wstring number(double v, int decimals);
std::wstring percent(double v);      // «75 %» / «75%» (по правилам языка)
std::wstring quoted(std::wstring_view s); // «имя» / “name”
const wchar_t* localeName();         // «ru-RU» / «en-US»: DirectWrite, даты, сравнение строк, названия языков

// Строки с кириллицей, которых не нашлось в таблице, пока язык английский (самопроверка пишет их в файл)
std::set<std::wstring> missing();
void clearMissing();

} // namespace tahoe::lang
