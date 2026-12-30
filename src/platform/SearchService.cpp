#include "platform/SearchService.h"
#include "core/Config.h"
#include "core/Json.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "platform/Converter.h"
#include "platform/FileIndex.h"
#include "platform/Launcher.h"
#include "platform/SystemSearch.h"
#include "settings/PaneLinks.h"

#include <filesystem>
#include <chrono>
#include <propkey.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace tahoe {

namespace {

std::wstring lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

// Для сравнения: нижний регистр и «ё» = «е» (по-русски «е» вместо «ё» пишут почти всегда)
std::wstring fold(const std::wstring& s) {
    std::wstring t = lower(s);
    for (wchar_t& c : t)
        if (c == L'ё') c = L'е';
    return t;
}

bool letter(wchar_t c) { return iswalnum(c) != 0; }

std::vector<std::wstring> words(const std::wstring& s) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : s) {
        if (letter(c)) {
            cur += c;
        } else if (!cur.empty()) {
            out.push_back(std::move(cur));
            cur.clear();
        }
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

// Строки различаются не больше чем на одну правку: буква лишняя, пропущена, другая или две соседние переставлены
bool withinOneEdit(const std::wstring& a, const std::wstring& b) {
    if (a == b) return true;
    const size_t la = a.size(), lb = b.size();
    if (la == lb) {
        size_t first = la, diffs = 0;
        for (size_t i = 0; i < la; ++i)
            if (a[i] != b[i]) {
                if (first == la) first = i;
                ++diffs;
            }
        if (diffs == 1) return true;
        return diffs == 2 && first + 1 < la && a[first] == b[first + 1] && a[first + 1] == b[first];
    }
    if (la + 1 != lb && lb + 1 != la) return false;
    const std::wstring& lng = la > lb ? a : b;
    const std::wstring& sht = la > lb ? b : a;
    size_t i = 0;
    while (i < sht.size() && sht[i] == lng[i]) ++i;
    return sht.compare(i, std::wstring::npos, lng, i + 1, std::wstring::npos) == 0;
}

// Слово запроса — начало слова текста с одной опечаткой. Первая буква — та же (на ней почти не ошибаются); в слове
// из 4 букв — только две соседние переставлены («taks»), иначе «dock» находил бы «lock», а «стим» — «сим…»
bool nearPrefix(const std::wstring& word, const std::wstring& q) {
    if (q.size() < 4 || word.empty() || word[0] != q[0]) return false;
    if (q.size() == 4) {
        if (word.size() < 4) return false;
        const std::wstring w = word.substr(0, 4);
        for (size_t i = 0; i + 1 < 4; ++i)
            if (w[i] != q[i]) return w[i] == q[i + 1] && w[i + 1] == q[i] && w.compare(i + 2, 2, q, i + 2, 2) == 0;
        return false;
    }
    for (size_t k = q.size() - 1; k <= q.size() + 1; ++k) {
        if (k > word.size()) break;
        if (withinOneEdit(word.substr(0, k), q)) return true;
    }
    return false;
}

// Одно слово с другим окончанием. По-русски слова склоняются: общее начало от 4 букв и не короче слова без двух
// последних, длины — не дальше чем на 3; по-английски — только «s» на конце («notes» не находит «Notepad»)
bool sameStem(const std::wstring& t, const std::wstring& w) {
    if (w.size() < 4 || t.size() < 4) return false;
    const bool cyr = w[0] >= 0x0400 && w[0] <= 0x04FF;
    if (!cyr) {
        if (w.back() == L's' && t == w.substr(0, w.size() - 1)) return true;
        return t.back() == L's' && w == t.substr(0, t.size() - 1);
    }
    size_t common = 0;
    while (common < t.size() && common < w.size() && t[common] == w[common]) ++common;
    const size_t shorter = std::min(t.size(), w.size());
    const size_t diff = t.size() > w.size() ? t.size() - w.size() : w.size() - t.size();
    return common >= 4 && common + 2 >= shorter && diff <= 3;
}

std::wstring urlEncode(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : s) {
        if (iswalnum(c) || c > 127 || c == L'-' || c == L'_' || c == L'.') out += c;
        else {
            wchar_t buf[8];
            swprintf_s(buf, L"%%%02X", (unsigned)c & 0xFF);
            out += buf;
        }
    }
    return out;
}

// Встроенные действия и папки. keywords — синонимы для поиска (рус./англ.). Разделы настроек — из списка «Системных
// настроек» (prefs::paneLinks), не отсюда
struct Builtin {
    SearchItem::Kind kind;
    const wchar_t* title;
    const wchar_t* keywords;
    const wchar_t* target;
    const char* symbol;
    const wchar_t* detail;
    const wchar_t* apple = nullptr; // значок Mac: раздел «Системных настроек», программа, папка
};
const Builtin kBuiltins[] = {
    {SearchItem::Kind::App, L"Системные настройки", L"system settings settings preferences параметры настройки", L"pane:", "gearshape",
     L"Приложение", L"app:System Settings"},
    // Проводника нет в списке приложений Windows («Пуск» закрепляет его отдельно); в Dock он — Finder
    {SearchItem::Kind::App, L"Проводник", L"file explorer explorer finder файлы", L"explorer.exe", "folder", L"Приложение", L"app:Finder"},
    {SearchItem::Kind::Setting, L"Параметры Windows", L"windows settings settings параметры настройки windows", L"ms-settings:home", "gearshape",
     L"Настройки"},
    {SearchItem::Kind::Action, L"Заблокировать экран", L"lock screen блокировка замок", L"lock", "lock", L"Действие", L"LockScreen.appex"},
    {SearchItem::Kind::Action, L"Режим сна", L"sleep сон", L"sleep", "moon", L"Действие"},
    {SearchItem::Kind::Action, L"Перезагрузить", L"restart reboot перезапуск", L"restart", "arrow.clockwise", L"Действие"},
    {SearchItem::Kind::Action, L"Выключить", L"shutdown shut down power off выключение", L"shutdown", "power", L"Действие"},
    {SearchItem::Kind::Action, L"Завершить сеанс", L"log out logout sign out выйти из системы", L"logout", "rectangle.portrait.and.arrow.right",
     L"Действие"},
    {SearchItem::Kind::Action, L"Настройки TahoeShell", L"tahoeshell tahoe", L"tahoe-settings", "gearshape", L"TahoeShell", L"app:System Settings"},
    {SearchItem::Kind::Action, L"Снимок экрана", L"screenshot screen capture скриншот снимок", L"screenshot", "camera.viewfinder", L"Действие",
     L"app:Screenshot"},
    {SearchItem::Kind::Folder, L"Загрузки", L"downloads", L"shell:Downloads", "arrow.down.circle", L"Папка", L"folder:downloads"},
    {SearchItem::Kind::Folder, L"Документы", L"documents", L"shell:Personal", "doc", L"Папка", L"folder:documents"},
    {SearchItem::Kind::Folder, L"Рабочий стол", L"desktop", L"shell:Desktop", "menubar.dock.rectangle", L"Папка", L"folder:desktop"},
    {SearchItem::Kind::Folder, L"Изображения", L"pictures photos фото картинки", L"shell:My Pictures", "photo", L"Папка"},
    {SearchItem::Kind::Folder, L"Корзина", L"trash recycle bin", L"shell:RecycleBinFolder", "trash", L"Папка", L"trash:empty"},
    {SearchItem::Kind::Folder, L"Этот компьютер", L"this pc computer my computer диски", L"shell:MyComputerFolder", "desktopcomputer", L"Папка"},
};

// Имена приложений Microsoft из Store на обоих языках: название приходит только на одном, языке Windows (имя пакета —
// подсказка, но не то, что набирают: «ScreenSketch» — это «Ножницы»). Ключ — имя пакета без издателя, имена — через «|»
const std::pair<const wchar_t*, const wchar_t*> kStoreNames[] = {
    {L"microsoft.windowscalculator", L"Calculator|Калькулятор"},
    {L"microsoft.screensketch", L"Snipping Tool|Ножницы|Скриншот"},
    {L"microsoft.windowsnotepad", L"Notepad|Блокнот"},
    {L"microsoft.paint", L"Paint|Пейнт"},
    {L"microsoft.windowsterminal", L"Terminal|Терминал"},
    {L"microsoft.windows.photos", L"Photos|Фотографии|Фото"},
    {L"microsoft.windowscamera", L"Camera|Камера"},
    {L"microsoft.windowsalarms", L"Clock|Alarms|Часы|Будильник"},
    {L"microsoft.windowsstore", L"Microsoft Store|Store|Магазин"},
    {L"microsoft.zunemusic", L"Media Player|Music|Медиаплеер|Музыка"},
    {L"microsoft.zunevideo", L"Movies & TV|Films|Кино и ТВ"},
    {L"microsoft.microsoftstickynotes", L"Sticky Notes|Записки"},
    {L"microsoft.bingweather", L"Weather|Погода"},
    {L"microsoft.windowsmaps", L"Maps|Карты"},
    {L"microsoft.windowscommunicationsapps", L"Mail|Calendar|Почта|Календарь"},
    {L"microsoft.yourphone", L"Phone Link|Связь с телефоном"},
    {L"microsoft.gamingapp", L"Xbox"},
    {L"microsoft.xboxapp", L"Xbox"},
    {L"microsoft.todos", L"To Do|Задачи"},
    {L"microsoft.outlookforwindows", L"Outlook"},
    {L"microsoft.windowssoundrecorder", L"Sound Recorder|Voice Recorder|Звукозапись|Диктофон"},
    {L"microsoft.gethelp", L"Get Help|Техническая поддержка"},
    {L"microsoft.getstarted", L"Tips|Советы"},
    {L"microsoft.windowsfeedbackhub", L"Feedback Hub|Центр отзывов"},
    {L"microsoftcorporationii.quickassist", L"Quick Assist|Быстрая помощь"},
    {L"microsoft.powerautomatedesktop", L"Power Automate"},
    {L"microsoft.windows.devhome", L"Dev Home"},
    {L"clipchamp.clipchamp", L"Clipchamp|Video Editor|Видеоредактор"},
    {L"microsoft.bingnews", L"News|Новости"},
    {L"microsoftwindows.client.webexperience", L"Widgets|Виджеты"},
    {L"microsoft.sechealthui", L"Windows Security|Безопасность Windows|Защитник Windows|Defender|антивирус|antivirus"},
    {L"microsoft.windows.settings", L"Settings|Параметры"},
};

// Программы-«хозяева»: ярлык с параметрами запускает через них что-то своё (консоли Visual Studio — это cmd.exe с
// параметрами), и имя хозяина — не имя этой программы
bool hostExe(const std::wstring& stemLower) {
    static const wchar_t* kHosts[] = {L"cmd", L"powershell", L"pwsh", L"conhost", L"wt", L"python", L"pythonw", L"py", L"node",
                                      L"msedge", L"chrome", L"firefox", L"brave", L"opera", L"vivaldi", L"steam", L"wscript"};
    for (const wchar_t* h : kHosts)
        if (stemLower == h) return true;
    return false;
}

// Кириллица латиницей («дискорд» → «diskord» и «discord»): английские названия программ набирают и по-русски.
// Два варианта: к → k и к → c, х → kh и х → h (Discord, Chrome)
std::vector<std::wstring> transliterate(const std::wstring& q) {
    static const std::pair<wchar_t, const wchar_t*> kMap[] = {
        {L'а', L"a"},  {L'б', L"b"},  {L'в', L"v"},   {L'г', L"g"},  {L'д', L"d"},  {L'е', L"e"},   {L'ё', L"e"},  {L'ж', L"zh"},
        {L'з', L"z"},  {L'и', L"i"},  {L'й', L"y"},   {L'к', L"k"},  {L'л', L"l"},  {L'м', L"m"},   {L'н', L"n"},  {L'о', L"o"},
        {L'п', L"p"},  {L'р', L"r"},  {L'с', L"s"},   {L'т', L"t"},  {L'у', L"u"},  {L'ф', L"f"},   {L'х', L"kh"}, {L'ц', L"ts"},
        {L'ч', L"ch"}, {L'ш', L"sh"}, {L'щ', L"sch"}, {L'ъ', L""},   {L'ы', L"y"},  {L'ь', L""},    {L'э', L"e"},  {L'ю', L"yu"},
        {L'я', L"ya"},
    };
    bool cyr = false, latin = false;
    for (wchar_t c : q) {
        cyr |= c >= 0x0400 && c <= 0x04FF;
        latin |= (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
    }
    if (!cyr || latin) return {};
    const std::wstring low = fold(q);
    std::wstring a, b;
    for (wchar_t c : low) {
        const wchar_t* t = nullptr;
        for (const auto& [k, v] : kMap)
            if (k == c) t = v;
        if (!t) {
            a += c;
            b += c;
            continue;
        }
        a += t;
        b += c == L'к' ? L"c" : c == L'х' ? L"h" : t;
    }
    std::vector<std::wstring> out{a};
    if (b != a) out.push_back(b);
    return out;
}

// exe, по которым программу не ищут: заглушки запуска (Discord — Update.exe), установщики (Visual Studio Installer —
// setup.exe: «set» находил его первым), проводник, обёртки веб-приложений, безликие имена
bool genericExe(const std::wstring& stemLower) {
    static const wchar_t* kGeneric[] = {L"update", L"updater", L"launcher", L"rundll32", L"explorer", L"msedge_proxy", L"chrome_proxy",
                                        L"pwahelper", L"javaw", L"java", L"wscript", L"cscript", L"mshta", L"dllhost", L"electron",
                                        L"squirrel", L"setup", L"install", L"installer", L"uninstall", L"uninst", L"unins000", L"start",
                                        L"run", L"main", L"app", L"bootstrap", L"bootstrapper", L"helper", L"service", L"host", L"stub"};
    for (const wchar_t* g : kGeneric)
        if (stemLower == g) return true;
    return false;
}

// Строка ресурса версии без перевода (FILE_VER_GET_NEUTRAL): у системных программ — английская («Task Manager»),
// а не на языке Windows
std::wstring neutralVersionString(const std::wstring& exe, const wchar_t* field) {
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeExW(FILE_VER_GET_NEUTRAL, exe.c_str(), &handle);
    if (!size) return {};
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoExW(FILE_VER_GET_NEUTRAL, exe.c_str(), 0, size, data.data())) return {};
    struct LangCp {
        WORD lang, cp;
    }* tr = nullptr;
    UINT trLen = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", (void**)&tr, &trLen) || trLen < sizeof(LangCp)) return {};
    wchar_t key[128];
    swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\%s", tr[0].lang, tr[0].cp, field);
    wchar_t* value = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(data.data(), key, (void**)&value, &len) || !value || len <= 1) return {};
    std::wstring s(value);
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    return s;
}

// «WindowsCalculator» → «Windows Calculator»
std::wstring splitCamel(const std::wstring& s) {
    std::wstring out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (i > 0 && iswupper(s[i]) && iswlower(s[i - 1])) out += L' ';
        out += s[i];
    }
    return out;
}

// Ярлыки «Пуска»: файл ярлыка назван по-английски («Task Manager.lnk»), а на языке Windows его показывает desktop.ini.
// Имя файла — ещё одно имя программы. Ключи — «путь к exe|параметры» (у консолей Visual Studio exe один — cmd.exe,
// различают их только параметры) и AppUserModelID ярлыка, в нижнем регистре
struct StartMenuNames {
    std::unordered_map<std::wstring, std::vector<std::wstring>> byTarget, byAumid;
};

std::wstring linkKey(const std::wstring& target, const std::wstring& args) { return lower(target) + L"|" + lower(args); }

StartMenuNames startMenuNames() {
    namespace fs = std::filesystem;
    StartMenuNames out;
    for (const KNOWNFOLDERID& id : {FOLDERID_CommonPrograms, FOLDERID_Programs}) {
        PWSTR root = nullptr;
        if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &root))) continue;
        const fs::path base(root);
        CoTaskMemFree(root);
        std::error_code ec;
        int seen = 0;
        for (fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end && seen < 2000;
             it.increment(ec), ++seen) {
            if (!it->is_regular_file(ec) || lower(it->path().extension().wstring()) != L".lnk") continue;
            const std::wstring name = it->path().stem().wstring();
            ComPtr<IShellLinkW> link;
            ComPtr<IPersistFile> file;
            if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || FAILED(link.As(&file)) ||
                FAILED(file->Load(it->path().c_str(), STGM_READ)))
                continue;
            wchar_t target[MAX_PATH * 2] = {}, args[1024] = {};
            if (FAILED(link->GetArguments(args, (int)std::size(args)))) args[0] = 0;
            if (SUCCEEDED(link->GetPath(target, (int)std::size(target), nullptr, 0)) && target[0]) out.byTarget[linkKey(target, args)].push_back(name);
            ComPtr<IPropertyStore> props;
            if (SUCCEEDED(link.As(&props))) {
                PROPVARIANT pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(props->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal && *pv.pwszVal)
                    out.byAumid[lower(pv.pwszVal)].push_back(name);
                PropVariantClear(&pv);
            }
        }
    }
    return out;
}

void addAlias(SearchItem& it, std::wstring name) {
    while (!name.empty() && iswspace(name.back())) name.pop_back();
    if (name.empty() || fold(name) == fold(it.title)) return;
    for (const std::wstring& a : it.aliases)
        if (fold(a) == fold(name)) return;
    it.aliases.push_back(std::move(name));
}

// Калькулятор: + − × ÷ ^ %, скобки, запятая или точка
struct Calc {
    const wchar_t* p;
    bool ok = true;
    void ws() {
        while (*p == L' ') ++p;
    }
    double number() {
        ws();
        if (*p == L'(') {
            ++p;
            double v = expr();
            ws();
            if (*p == L')') ++p;
            else ok = false;
            return v;
        }
        if (*p == L'-' || *p == L'−') {
            ++p;
            return -factor();
        }
        // Функции и константы, как у калькулятора Spotlight: sqrt 16, √2, sin(1), ln 10, pi, e
        if (*p == L'√') {
            ++p;
            return std::sqrt(factor());
        }
        if (*p == L'π') {
            ++p;
            return 3.14159265358979323846;
        }
        if (iswalpha(*p)) {
            std::wstring id;
            while (iswalpha(*p)) id += (wchar_t)towlower(*p), ++p;
            if (id == L"pi" || id == L"пи") return 3.14159265358979323846;
            if (id == L"e") return 2.71828182845904523536;
            const double x = factor();
            if (id == L"sqrt" || id == L"корень") return std::sqrt(x);
            if (id == L"sin") return std::sin(x);
            if (id == L"cos") return std::cos(x);
            if (id == L"tan" || id == L"tg") return std::tan(x);
            if (id == L"asin" || id == L"arcsin") return std::asin(x);
            if (id == L"acos" || id == L"arccos") return std::acos(x);
            if (id == L"atan" || id == L"arctg") return std::atan(x);
            if (id == L"ln") return std::log(x);
            if (id == L"log" || id == L"lg") return std::log10(x);
            if (id == L"exp") return std::exp(x);
            if (id == L"abs") return std::fabs(x);
            ok = false;
            return 0;
        }
        // Запятая — десятичная или разряды, как у конвертера (convert::parseNumber): «1,000,000+1» — не 2
        std::wstring s;
        while (iswdigit(*p) || *p == L'.' || *p == L',') s += *p, ++p;
        double v = 0;
        if (s.empty() || !convert::parseNumber(s, v)) {
            ok = false;
            return 0;
        }
        return v;
    }
    unsigned depth=0;
    double factor() {
        if(depth>=64) {ok=false;return 0;}
        ++depth;
        struct Guard {unsigned& n;~Guard(){--n;}} guard{depth};
        double v = number();
        ws();
        if (*p == L'^') {
            ++p;
            v = std::pow(v, factor());
        }
        ws();
        if (*p == L'%') {
            ++p;
            v /= 100;
        }
        return v;
    }
    double term() {
        double v = factor();
        for (;;) {
            ws();
            if (*p == L'*' || *p == L'×' || *p == L'x') ++p, v *= factor();
            else if (*p == L'/' || *p == L'÷' || *p == L':') ++p, v /= factor();
            else return v;
        }
    }
    double expr() {
        double v = term();
        for (;;) {
            ws();
            if (*p == L'+') ++p, v += term();
            else if (*p == L'-' || *p == L'−') ++p, v -= term();
            else return v;
        }
    }
};

std::wstring formatNumber(double v) {
    wchar_t buf[64];
    if (std::abs(v - std::round(v)) < 1e-9 && std::abs(v) < 1e15) swprintf_s(buf, L"%.0f", v);
    else swprintf_s(buf, L"%.10g", v);
    std::wstring s = buf;
    if (!lang::en())
        for (auto& c : s)
            if (c == L'.') c = L',';
    return s;
}

double nowSeconds() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const ULONGLONG t = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (double)(t / 10000000ULL) - 11644473600.0;
}

std::wstring usagePath() { return appDataDir() + L"\\spotlight-usage.json"; }

} // namespace

bool SearchService::calculate(const std::wstring& expr, double& result) {
    if(expr.size()>512 || expr.find(L'\0')!=expr.npos) return false;
    bool digit = false, op = false;
    for (wchar_t c : expr) {
        digit |= iswdigit(c) != 0;
        op |= wcschr(L"+-−*×/÷^%()√π", c) != nullptr;
    }
    // Функция без скобок и знаков («sqrt 16», «ln 10») — тоже выражение
    if (!op) {
        const std::wstring low = fold(expr);
        for (const wchar_t* f : {L"sqrt", L"корень", L"sin", L"cos", L"tan", L"tg", L"ln", L"log", L"lg", L"exp", L"abs"})
            op |= low.rfind(f, 0) == 0;
    }
    if (!digit || !op) return false;
    Calc c{expr.c_str()};
    result = c.expr();
    c.ws();
    return c.ok && *c.p == 0 && std::isfinite(result);
}

double SearchService::match(const std::wstring& textIn, const std::wstring& queryIn, bool typos) {
    if (queryIn.empty()) return 0;
    const std::wstring text = fold(textIn), q = fold(queryIn);
    if (q.empty() || text.empty()) return 0;
    if (text.rfind(q, 0) == 0) return 100 - std::min<size_t>(text.size() - q.size(), 30) * 0.3; // начало названия
    // Начало слова
    for (size_t i = 1; i < text.size(); ++i)
        if (!letter(text[i - 1]) && text.compare(i, q.size(), q) == 0) return 80;
    const std::vector<std::wstring> qw = words(q), tw = words(text);
    // Слова в любом порядке: каждое слово запроса — начало какого-то слова («manager task», «dock рабочий»)
    auto everyWord = [&](bool typos) {
        if (qw.empty()) return false;
        for (const std::wstring& w : qw) {
            bool found = false;
            for (const std::wstring& t : tw) found |= t.rfind(w, 0) == 0 || (typos && nearPrefix(t, w));
            if (!found) return false;
        }
        return true;
    };
    if (qw.size() >= 2 && everyWord(false)) return 72;
    // Другое окончание того же слова: «дисплей» — «Дисплеи», «принтеры» — «Принтер», «displays» — «Display»
    if (!qw.empty() && std::all_of(qw.begin(), qw.end(), [&](const std::wstring& w) {
            return std::any_of(tw.begin(), tw.end(), [&](const std::wstring& t) { return sameStem(t, w); });
        }))
        return qw.size() >= 2 ? 70 : 74;
    // Первые буквы слов («ts» → TahoeShell Settings)
    std::wstring initials;
    for (size_t i = 0; i < text.size(); ++i)
        if (letter(text[i]) && (i == 0 || !letter(text[i - 1]) || (i < textIn.size() && iswupper(textIn[i]) && !iswupper(textIn[i - 1]))))
            initials += text[i];
    if (q.size() >= 2 && q.find(L' ') == std::wstring::npos && initials.rfind(q, 0) == 0) return 65;
    if (text.find(q) != std::wstring::npos) return 50;
    // Одна опечатка: «calculater», «диспечер», «taks manager»
    if (typos && everyWord(true)) return qw.size() >= 2 ? 30 : 34;
    return 0;
}

std::wstring SearchService::otherLayout(const std::wstring& query) {
    // Одни и те же клавиши: QWERTY и ЙЦУКЕН (строчные, затем заглавные с Shift)
    static const std::wstring en = L"`qwertyuiop[]asdfghjkl;'zxcvbnm,./~QWERTYUIOP{}ASDFGHJKL:\"ZXCVBNM<>?";
    static const std::wstring ru = L"ёйцукенгшщзхъфывапролджэячсмитьбю.ЁЙЦУКЕНГШЩЗХЪФЫВАПРОЛДЖЭЯЧСМИТЬБЮ,";
    bool latin = false, cyr = false;
    for (wchar_t c : query) {
        latin |= (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
        cyr |= (c >= 0x0400 && c <= 0x04FF);
    }
    if (latin == cyr) return {}; // нет букв или буквы обеих раскладок — не путаница раскладок
    const std::wstring& from = cyr ? ru : en;
    const std::wstring& to = cyr ? en : ru;
    std::wstring out = query;
    for (wchar_t& c : out)
        if (const size_t i = from.find(c); i != std::wstring::npos) c = to[i];
    return out == query ? std::wstring() : out;
}

void SearchService::start(HWND notify) {
    notify_ = notify;
    for (auto& b : kBuiltins) {
        SearchItem it;
        it.kind = b.kind;
        it.title = b.title;
        for (const std::wstring& w : words(b.keywords)) it.aliases.push_back(w);
        it.target = b.target;
        it.symbol = b.symbol;
        it.detail = b.detail;
        if (b.apple) it.apple = b.apple;
        actions_.push_back(it);
    }
    loadUsage();
    thread_ = std::thread([this] { worker(); });
    ratesThread_ = std::thread([this] { ratesWorker(); });
}

void SearchService::stop() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
        ++fileGen_; // прервать обход папок, даже если нового запроса уже не будет
    }
    cv_.notify_all();
    // Загрузка курсов идёт — обрываем запрос (иначе выход ждал бы ответа сети)
    ratesCancel_ = true;
    convert::cancelFetch();
    if (thread_.joinable()) thread_.join();
    if (ratesThread_.joinable()) ratesThread_.join();
    saveJobs_.waitIdle(std::chrono::milliseconds(600));
    saveJobs_.close();
}

void SearchService::refreshApps() {
    {
        std::lock_guard lock(mutex_);
        if (GetTickCount64() - appsTime_ < 5 * 60 * 1000 && !apps_.empty()) return;
        wantApps_ = true;
    }
    cv_.notify_all();
}

bool SearchService::appsReady() const {
    std::lock_guard lock(mutex_);
    return !apps_.empty();
}

std::vector<SearchItem> SearchService::quick(const std::wstring& query) const {
    std::vector<SearchItem> out;
    if(query.size()>512 || query.find(L'\0')!=query.npos) return out;
    std::wstring q = query;
    while (!q.empty() && q.back() == L' ') q.pop_back();
    while (!q.empty() && q.front() == L' ') q.erase(q.begin());
    if (q.empty()) return out;
    double v = 0;
    if (calculate(q, v)) {
        SearchItem it;
        it.kind = SearchItem::Kind::Calc;
        it.title = L"= " + formatNumber(v);
        it.subtitle = q;
        it.target = formatNumber(v);
        it.symbol = "plus.forwardslash.minus";
        it.detail = L"Калькулятор";
        it.score = 1000;
        out.push_back(it);
    }
    // Конвертер, как у Mac: «5 km in miles», «72 f», «10 usd», «100 евро в рублях»
    if (convert::Result conv; convert::run(q, conv)) {
        SearchItem it;
        it.kind = SearchItem::Kind::Calc;
        it.title = L"= " + conv.result;
        it.system = true;
        it.subtitle = conv.note.empty() ? q : q + L" · " + conv.note;
        it.target = conv.copy;
        it.symbol = conv.currency ? "dollarsign.circle" : "arrow.left.arrow.right";
        it.detail = conv.currency ? L"Валюта" : L"Конвертер";
        it.score = 1000;
        out.push_back(it);
    }
    if (convert::ratesStale()) {
        // Курсы — в потоке курсов (сеть, ratesWorker); в этот раз валюта — по старым, если они есть
        bool currencyWords = false;
        for (wchar_t c : q) currencyWords |= wcschr(L"$€£¥₽₸₴", c) != nullptr;
        const std::wstring low = fold(q);
        for (const wchar_t* w : {L"usd", L"eur", L"rub", L"доллар", L"евро", L"руб", L"юан", L"тенге", L"гривн", L"dollar", L"euro", L"yuan"})
            currencyWords |= low.find(w) != std::wstring::npos;
        if (currencyWords && GetTickCount64() - ratesAsked_ > 60000) {
            ratesAsked_ = GetTickCount64();
            {
                std::lock_guard lock(mutex_);
                wantRates_ = true;
            }
            cv_.notify_all();
        }
    }
    const Query prepared = prepare(q);
    auto score = [&](const SearchItem& a) { return relevance(a, prepared); };
    std::lock_guard lock(mutex_);
    auto take = [&](const std::vector<SearchItem>& list, double bonus) {
        for (const SearchItem& a : list) {
            const double s = score(a);
            if (s <= 0) continue;
            SearchItem it = a;
            it.aliases.clear();
            it.score = s + (a.kind == SearchItem::Kind::App ? bonus : 0) + usageBoost(a.target);
            out.push_back(std::move(it));
        }
    };
    take(apps_, 10); // документы из «Пуска» (инструкции, справка) — без прибавки программ: ниже самих программ
    take(panes_, 3);
    // Панель управления и страницы «Параметров Windows» — ниже своих разделов «Системных настроек» и программ. Задач у
    // Панели управления две сотни: на короткое «set» они забивали выдачу («Set up dialing rules», «Set up iSCSI…») —
    // не больше трёх задач и трёх элементов, а редкие задачи (без своих имён в таблице) — ниже
    {
        std::vector<SearchItem> sys;
        for (const SearchItem& a : system_) {
            const double s = score(a);
            if (s <= 0) continue;
            SearchItem it = a;
            const bool rareTask = a.target.rfind(L"cpl:task:", 0) == 0 && a.aliases.empty();
            it.aliases.clear();
            it.score = s - 2 - (rareTask ? 15 : 0) + usageBoost(a.target);
            sys.push_back(std::move(it));
        }
        std::stable_sort(sys.begin(), sys.end(), [](const SearchItem& a, const SearchItem& b) { return a.score > b.score; });
        int tasks = 0, items = 0;
        for (SearchItem& it : sys) {
            const bool task = it.target.rfind(L"cpl:task:", 0) == 0, item = it.target.rfind(L"cpl:item:", 0) == 0;
            if ((task && ++tasks > 3) || (item && ++items > 3)) continue;
            out.push_back(std::move(it));
        }
    }
    const std::wstring folded = fold(prepared.q);
    for (const SearchItem& a : actions_) {
        const double s = score(a);
        const double quick = quickBonus(a.target, folded);
        if (s <= 0 && quick <= 0) continue;
        SearchItem it = a;
        it.aliases.clear();
        it.score = std::max(0.0, s) + (a.kind == SearchItem::Kind::Setting ? 3 : a.kind == SearchItem::Kind::App ? 10 : 5) + usageBoost(a.target) + quick;
        out.push_back(std::move(it));
    }
    std::stable_sort(out.begin(), out.end(), [](const SearchItem& a, const SearchItem& b) { return a.score > b.score; });
    // Последней строкой — поиск в интернете (у Spotlight Tahoe — «Искать в интернете»)
    if (q.size() >= 2) {
        SearchItem web;
        web.kind = SearchItem::Kind::Action;
        web.title = lang::trf(L"Искать «{0}» в интернете", {q});
        web.system = true;
        web.target = L"web:" + q;
        web.symbol = "globe";
        web.detail = L"Интернет";
        web.score = 1;
        out.push_back(std::move(web));
    }
    return out;
}

SearchService::Query SearchService::prepare(const std::wstring& query) {
    Query r;
    r.q = query;
    while (!r.q.empty() && r.q.back() == L' ') r.q.pop_back();
    while (!r.q.empty() && r.q.front() == L' ') r.q.erase(r.q.begin());
    // Набрано не в той раскладке — ищем и так: чуть ниже, чтобы набранное как есть было выше. Английское название
    // русскими буквами («дискорд», «телеграм») — латиницей, ещё ниже
    r.alt = otherLayout(r.q);
    r.latin = transliterate(r.q);
    // Набранное без слова «настройки» (для разделов настроек), если кроме него что-то есть
    const std::vector<std::wstring> ws = words(fold(r.q));
    if (ws.size() >= 2) {
        std::wstring rest;
        bool dropped = false;
        for (const std::wstring& w : ws) {
            if (w == L"settings" || w == L"setting" || w == L"preferences" || w == L"настройки" || w == L"настройка" || w == L"параметры") {
                dropped = true;
                continue;
            }
            rest += (rest.empty() ? L"" : L" ") + w;
        }
        if (dropped && !rest.empty()) r.bare = rest;
    }
    return r;
}

double SearchService::relevance(const SearchItem& a, const Query& q) {
    auto best = [&](const std::wstring& query, bool typos) {
        // По названию, по названию на языке интерфейса (у разделов и действий «System Settings» находится и
        // по-английски) и по другим именам — немного ниже
        // Название программы Windows не переводится — переводить только свои строки
        double s = match(a.title, query, typos);
        if (!a.system) s = std::max(s, match(lang::tr(a.title), query, typos));
        for (const std::wstring& name : a.aliases) s = std::max(s, match(name, query, typos) * 0.9);
        return s;
    };
    // Опечатки — только в набранном как есть: в другой раскладке и в транслитерации их допуск находил бы случайное
    double s = best(q.q, true);
    if (!q.alt.empty()) s = std::max(s, best(q.alt, false) * 0.95);
    for (const std::wstring& l : q.latin) s = std::max(s, best(l, false) * 0.85);
    // «sound settings», «настройки звука» — раздел настроек находится и со словом «настройки»: без него, чуть ниже
    if (a.kind == SearchItem::Kind::Setting && !q.bare.empty()) s = std::max(s, best(q.bare, false) * 0.95);
    return s;
}

std::vector<SearchItem> SearchService::browseApps(const std::wstring& filter) const { return browse(filter, true); }
std::vector<SearchItem> SearchService::browseActions(const std::wstring& filter) const { return browse(filter, false); }

std::vector<SearchItem> SearchService::browse(const std::wstring& filter, bool apps) const {
    const Query q = prepare(filter);
    std::vector<SearchItem> out;
    {
        std::lock_guard lock(mutex_);
        const std::wstring folded = fold(q.q);
        auto add = [&](const SearchItem& a) {
            if (apps ? a.kind != SearchItem::Kind::App : a.kind != SearchItem::Kind::Action) return;
            SearchItem it = a;
            it.score = q.q.empty() ? 0 : relevance(a, q) + quickBonus(a.target, folded);
            if (!q.q.empty() && it.score <= 0) return;
            it.score += usageBoost(a.target) * 0.01; // равные по совпадению — чаще открываемое выше
            out.push_back(std::move(it)); // другие имена остаются: по ним «Программы» узнают недавние программы журнала
        };
        if (apps)
            for (const SearchItem& a : apps_) add(a);
        for (const SearchItem& a : actions_) add(a); // свои программы (Системные настройки, Проводник) и действия
    }
    // Без набранного программы — по алфавиту, как у Mac, а действия — в своём порядке (разделами: система, элементы
    // Пункта управления по каталогу); с набранным — по релевантности
    if (q.q.empty() && !apps) return out;
    if (q.q.empty())
        std::stable_sort(out.begin(), out.end(), [](const SearchItem& a, const SearchItem& b) {
            const std::wstring x = a.system ? a.title : lang::tr(a.title), y = b.system ? b.title : lang::tr(b.title);
            // [M] Порядок — по языку интерфейса: у русского Mac сначала русские названия, потом латинские
            return CompareStringEx(lang::localeName(), LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, x.c_str(), (int)x.size(), y.c_str(),
                                   (int)y.size(), nullptr, nullptr, 0) == CSTR_LESS_THAN;
        });
    else
        std::stable_sort(out.begin(), out.end(), [](const SearchItem& a, const SearchItem& b) { return a.score > b.score; });
    return out;
}

double SearchService::usageBoost(const std::wstring& target) const {
    auto it = usage_.find(target);
    if (it == usage_.end() || it->second.count <= 0) return 0;
    // Чем чаще открывали — тем выше (до 12), открывали на этой неделе — ещё до 3. Слабое совпадение сильное не обгонит
    double b = std::min(12.0, 4.0 * std::log2(1.0 + it->second.count));
    const double age = nowSeconds() - it->second.last;
    if (age >= 0 && age < 7 * 86400.0) b += 3.0 * (1.0 - age / (7 * 86400.0));
    return b;
}

std::wstring SearchService::normalizeQuickKeys(const std::wstring& keys) {
    std::wstring k = keys;
    while (!k.empty() && iswspace(k.back())) k.pop_back();
    while (!k.empty() && iswspace(k.front())) k.erase(k.begin());
    return fold(k);
}

void SearchService::setQuickKeys(const std::vector<std::pair<std::wstring, std::wstring>>& keys) {
    std::lock_guard lock(mutex_);
    quickKeys_.clear();
    for (const auto& [target, k] : keys)
        if (const std::wstring n = normalizeQuickKeys(k); !n.empty()) quickKeys_[target] = n;
}

double SearchService::quickBonus(const std::wstring& target, const std::wstring& folded) const {
    if (folded.empty()) return 0;
    auto it = quickKeys_.find(target);
    if (it == quickKeys_.end()) return 0;
    if (it->second == folded) return 2000;             // набраны ровно быстрые клавиши — первым, выше калькулятора
    if (it->second.rfind(folded, 0) == 0) return 40;   // начало быстрых клавиш — заметно выше
    return 0;
}

double SearchService::usage(const std::wstring& target) const {
    std::lock_guard lock(mutex_);
    return usageBoost(target);
}

void SearchService::addActions(std::vector<SearchItem> items) {
    std::lock_guard lock(mutex_);
    for (SearchItem& it : items) actions_.push_back(std::move(it));
}

void SearchService::noteLaunch(const SearchItem& item) {
    if (item.target.empty() || item.kind == SearchItem::Kind::Calc || item.target.starts_with(L"web:") ||
        item.target.starts_with(L"spot:") || item.target.size()>2048) return;
    std::lock_guard lock(mutex_);
    Usage& u = usage_[item.target];
    if(u.count<1000000) ++u.count;
    u.last = nowSeconds();
    u.order=++usageOrder_;
    saveUsage();
}

void SearchService::loadUsage() {
    bool ok = false;
    auto file=usagePath();
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if(!GetFileAttributesExW(file.c_str(),GetFileExInfoStandard,&info) || info.nFileSizeHigh ||
       info.nFileSizeLow>4u<<20 || (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))) return;
    const Json j = Json::parse(readFileUtf8(file, &ok));
    if (!ok || !j.isObject()) return;
    std::lock_guard lock(mutex_);
    for (const auto& [k, v] : j["items"].fields()) {
        Usage u;
        if(k.size()>8192 || k.starts_with("web:") || k.starts_with("spot:") || usage_.size()>=300) continue;
        u.count = int(std::clamp(v["n"].num(0),0.,1000000.));
        u.last = std::clamp(v["t"].num(0),0.,nowSeconds());
        u.order=uint64_t(std::clamp(v["order"].num(),0.,300.));
        usageOrder_=std::max(usageOrder_,u.order);
        if (u.count > 0) usage_[widen(k)] = u;
    }
}

void SearchService::saveUsage() {
    // Самые нужные: не больше 300 записей, давно забытые — первыми за борт
    std::vector<std::pair<std::wstring, Usage>> list(usage_.begin(), usage_.end());
    std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) {
        if(a.second.last!=b.second.last) return a.second.last>b.second.last;
        if(a.second.order!=b.second.order) return a.second.order>b.second.order;
        return a.first<b.first;
    });
    if(list.size()>300) {
        for(size_t i=300;i<list.size();++i) usage_.erase(list[i].first);
        list.resize(300);
    }
    saveJobs_.submit([list=std::move(list),path=usagePath()] {
        Json items=Json::object();
        int order=int(list.size());
        for(const auto& [key,u]:list) {
            Json entry=Json::object();
            entry.set("n",Json(u.count));
            entry.set("t",Json(std::round(u.last)));
            entry.set("order",Json(order--));
            items.set(narrow(key),std::move(entry));
        }
        Json root=Json::object();
        root.set("items",std::move(items));
        writeFileUtf8(path,root.dump(1));
    });
}

uint64_t SearchService::requestFiles(const std::wstring& query) {
    uint64_t gen;
    {
        std::lock_guard lock(mutex_);
        fileQuery_ = query.size()<=512 && query.find(L'\0')==query.npos ? query : L"";
        gen = ++fileGen_;
    }
    cv_.notify_all();
    return gen;
}

bool SearchService::filesDone(uint64_t generation) const {
    std::lock_guard lock(mutex_);
    return doneGen_ == generation;
}

std::vector<SearchItem> SearchService::takeFiles(uint64_t generation) {
    std::lock_guard lock(mutex_);
    if (generation != doneGen_) return {};
    return files_;
}

void SearchService::worker() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    uint64_t handled = 0;
    for (;;) {
        bool apps = false;
        std::wstring q;
        uint64_t gen = 0;
        {
            std::unique_lock lock(mutex_);
            const auto ready = [&] { return quit_ || wantApps_ || fileGen_ != handled; };
            const DWORD idle = fileindex::idleWaitMs();
            if (idle == INFINITE) cv_.wait(lock, ready);
            else if (!cv_.wait_for(lock, std::chrono::milliseconds(idle), ready)) {
                lock.unlock(); // уничтожение кэша не должно задерживать ввод в Spotlight
                fileindex::discardCrawl();
                continue;
            }
            if (quit_) break;
            apps = wantApps_;
            wantApps_ = false;
            if (fileGen_ != handled) {
                q = fileQuery_;
                gen = fileGen_;
            }
        }
        if (apps) {
            auto list = enumerateApps();
            // Разделы «Системных настроек» — тем же списком, что в боковой панели приложения
            std::vector<SearchItem> panes;
            for (const prefs::PaneLink& p : prefs::paneLinks()) {
                SearchItem it;
                it.kind = SearchItem::Kind::Setting;
                it.title = p.title;
                it.target = L"pane:" + widen(p.id);
                it.apple = p.apple;
                it.symbol = p.symbol.empty() ? "gearshape" : p.symbol;
                it.detail = L"Системные настройки";
                addAlias(it, lang::english(p.title));
                for (const std::wstring& k : p.keywords) addAlias(it, k);
                panes.push_back(std::move(it));
            }
            // Слова страниц «Параметров Windows» — их разделам («разрешение экрана» → «Дисплеи», «автозагрузка» →
            // «Объекты входа»): Windows-названия находят свой раздел
            for (const auto& [pane, word] : syssearch::paneKeywords())
                for (SearchItem& it : panes)
                    if (it.target == L"pane:" + widen(pane)) addAlias(it, word);
            auto system = syssearch::enumerate();
            std::lock_guard lock(mutex_);
            apps_ = std::move(list);
            panes_ = std::move(panes);
            system_ = std::move(system);
            appsTime_ = GetTickCount64();
            TLOG("search: %zu apps, %zu settings panes, %zu system items", apps_.size(), panes_.size(), system_.size());
        }
        if (gen) {
            handled = gen;
            // Небольшая пауза: пока пользователь печатает, старые запросы не запускаем
            if(!q.empty()) {
                std::unique_lock lock(mutex_);
                if(cv_.wait_for(lock,std::chrono::milliseconds(90),[&]{return quit_ || fileGen_!=gen;})) continue;
            }
            if (fileGen_ != gen) continue;
            auto list = searchFiles(q, gen);
            if (fileGen_ != gen) continue;
            {
                std::lock_guard lock(mutex_);
                files_ = std::move(list);
                doneGen_ = gen;
            }
            if (notify_) PostMessageW(notify_, WM_APP_SEARCH, (WPARAM)gen, 0);
        }
    }
    fileindex::discardCrawl();
    CoUninitialize();
}

void SearchService::ratesWorker() {
    // Курсы валют для конвертера: из файла — сразу, устарели — загрузить. Один поток — одна загрузка за раз; пока
    // курсов нет, конвертер валют просто молчит, следующий запрос — уже с ними
    convert::loadCachedRates();
    const bool stale = convert::ratesStale();
    {
        std::lock_guard lock(mutex_);
        if (stale) wantRates_ = true;
    }
    for (;;) {
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return quit_ || wantRates_; });
            if (quit_) break;
            wantRates_ = false;
        }
        // Пока шла прошлая загрузка, могли спросить ещё раз — уже свежие курсы второй раз не грузим
        if (convert::ratesStale()) convert::fetchRates(ratesCancel_);
    }
}

// Ярлык «Пуска» ведёт на документ, а не на программу: инструкция PDF, справка .chm, «Прочти меня», ссылка на сайт
static bool documentTarget(const std::wstring& ext) {
    static const wchar_t* kDocs[] = {L".pdf", L".chm", L".hlp", L".txt", L".rtf", L".htm", L".html", L".mht", L".mhtml", L".url", L".doc",
                                     L".docx", L".odt", L".xps", L".oxps", L".md", L".log", L".ini", L".xml", L".epub"};
    for (const wchar_t* d : kDocs)
        if (ext == d) return true;
    return false;
}

std::vector<SearchItem> SearchService::enumerateApps() {
    // Все приложения «Пуска» — и обычные, и из Store: виртуальная папка shell:AppsFolder
    std::vector<SearchItem> out;
    ComPtr<IShellItem> folder;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder)))) return out;
    ComPtr<IEnumShellItems> items;
    if (FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items)))) return out;
    const StartMenuNames links = startMenuNames();
    ComPtr<IShellItem> child;
    while (items->Next(1, &child, nullptr) == S_OK) {
        PWSTR name = nullptr, parse = nullptr;
        if (SUCCEEDED(child->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && SUCCEEDED(child->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &parse))) {
            std::wstring n = name, pn = parse;
            std::wstring ln = lower(n);
            // Служебные ярлыки «Пуска» не показываем
            static const wchar_t* junkWords[] = {L"uninstall", L"удален", L"readme", L"reset ", L"reset", L"сброс",
                                                 L"license", L"лицензи", L"documentation", L"release notes", L"website"};
            bool junk = pn.rfind(L"http", 0) == 0;
            for (auto* w : junkWords) junk |= ln.find(w) != std::wstring::npos;
            // «Параметры» Windows — окна «Системных настроек» (как в Dock): отдельным приложением не показываем, их открывает
            // результат «Параметры Windows»
            junk |= !settingsAppExe().empty() && lower(pn).rfind(L"windows.immersivecontrolpanel_", 0) == 0;
            if (!junk && !n.empty()) {
                SearchItem it;
                it.kind = SearchItem::Kind::App;
                it.title = n;
                it.system = true;
                it.target = L"aumid:" + pn;
                it.icon = it.target;
                it.detail = L"Приложение";
                // Другие имена: английское имя ярлыка, имя exe и его описание без перевода; у приложений Store — имя пакета
                const std::wstring aumidLower = lower(pn);
                if (auto l = links.byAumid.find(aumidLower); l != links.byAumid.end())
                    for (const std::wstring& a : l->second) addAlias(it, a);
                ComPtr<IShellItem2> item2;
                PWSTR target = nullptr, linkArgs = nullptr;
                if (SUCCEEDED(child.As(&item2)) && SUCCEEDED(item2->GetString(PKEY_Link_TargetParsingPath, &target)) && target && *target) {
                    const std::wstring path = target;
                    std::wstring args;
                    if (SUCCEEDED(item2->GetString(PKEY_Link_Arguments, &linkArgs)) && linkArgs) args = linkArgs;
                    if (auto l = links.byTarget.find(linkKey(path, args)); l != links.byTarget.end())
                        for (const std::wstring& a : l->second) addAlias(it, a);
                    const std::filesystem::path p(path);
                    syssearch::addToolNames(it, lower(p.filename().wstring()), addAlias);
                    if (documentTarget(lower(p.extension().wstring()))) {
                        // Не программа: в «Программах» её нет (у Mac там только приложения), поиском находится как
                        // документ и открывается сам файл
                        it.kind = SearchItem::Kind::File;
                        it.target = path;
                        it.icon = path;
                        it.detail = L"Документ";
                    } else if (lower(p.extension().wstring()) == L".exe") {
                        const std::wstring stem = lower(p.stem().wstring());
                        // Имя и описание exe — только если это сама программа, а не её «хозяин» с параметрами
                        if (!genericExe(stem) && !(hostExe(stem) && !args.empty())) {
                            it.exe = path;
                            addAlias(it, p.stem().wstring());
                            addAlias(it, neutralVersionString(path, L"FileDescription"));
                            addAlias(it, neutralVersionString(path, L"ProductName"));
                        }
                    }
                }
                if (target) CoTaskMemFree(target);
                if (linkArgs) CoTaskMemFree(linkArgs);
                // Системные программы «Пуска» без ярлыка: «{папка}\regedit.exe», «{папка}\services.msc»
                if (const size_t slash = aumidLower.find_last_of(L'\\'); slash != std::wstring::npos)
                    syssearch::addToolNames(it, aumidLower.substr(slash + 1), addAlias);
                if (const size_t bang = aumidLower.find(L'!'); bang != std::wstring::npos) {
                    // Приложение Store: «Microsoft.WindowsCalculator_8wekyb3d8bbwe!App»
                    const std::wstring family = aumidLower.substr(0, aumidLower.find(L'_'));
                    bool known = false;
                    for (const auto& [pkg, names] : kStoreNames)
                        if (family == pkg) {
                            known = true;
                            const std::wstring s = names; // имена через «|»
                            for (size_t start = 0; start <= s.size();) {
                                const size_t bar = s.find(L'|', start);
                                addAlias(it, s.substr(start, bar == std::wstring::npos ? std::wstring::npos : bar - start));
                                if (bar == std::wstring::npos) break;
                                start = bar + 1;
                            }
                        }
                    if (!known) {
                        const std::wstring original = pn.substr(0, pn.find(L'_'));
                        const size_t dot = original.find_last_of(L'.');
                        addAlias(it, splitCamel(dot == std::wstring::npos ? original : original.substr(dot + 1)));
                    }
                }
                out.push_back(it);
            }
        }
        if (name) CoTaskMemFree(name);
        if (parse) CoTaskMemFree(parse);
        child.Reset();
    }
    std::sort(out.begin(), out.end(), [](const SearchItem& a, const SearchItem& b) { return a.title < b.title; });
    out.erase(std::unique(out.begin(), out.end(), [](const SearchItem& a, const SearchItem& b) { return a.title == b.title; }), out.end());
    return out;
}

std::vector<SearchItem> SearchService::searchFiles(const std::wstring& query, uint64_t generation) {
    std::vector<SearchItem> out;
    std::wstring q = query;
    while (!q.empty() && q.back() == L' ') q.pop_back();
    if (q.size() < 2) return out;
    // Индекс поиска Windows напрямую (все проиндексированные места, по имени, потом по содержимому); его нет — как раньше,
    // выдача поиска Проводника по папке пользователя
    if (fileindex::search(q, out, [&] { return fileGen_ != generation; }) || fileGen_ != generation) return out;
    // Индекса нет: найденное своим обходом папок (fileindex) остаётся, поиск Проводника — к нему, без повторов
    const size_t crawled = out.size();
    wchar_t profile[MAX_PATH] = {};
    GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
    // Индекс поиска Windows через шелл: та же выдача, что у поиска Проводника, только по папке пользователя
    std::wstring url = L"search-ms:query=" + urlEncode(q) + L"&crumb=location:" + urlEncode(profile);
    ComPtr<IShellItem> search;
    if (FAILED(SHCreateItemFromParsingName(url.c_str(), nullptr, IID_PPV_ARGS(&search)))) return out;
    ComPtr<IEnumShellItems> items;
    if (FAILED(search->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items)))) return out;
    ComPtr<IShellItem> child;
    int n = 0;
    while (n < 40 && fileGen_ == generation && items->Next(1, &child, nullptr) == S_OK) {
        if (fileGen_ != generation) break; // пользователь уже набрал другое
        PWSTR name = nullptr, path = nullptr;
        SFGAOF attrs = 0;
        child->GetAttributes(SFGAO_FOLDER, &attrs);
        if (SUCCEEDED(child->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && SUCCEEDED(child->GetDisplayName(SIGDN_FILESYSPATH, &path)) &&
            std::none_of(out.begin(), out.begin() + (ptrdiff_t)crawled, [&](const SearchItem& o) { return !_wcsicmp(o.target.c_str(), path); })) {
            SearchItem it;
            it.kind = (attrs & SFGAO_FOLDER) ? SearchItem::Kind::Folder : SearchItem::Kind::File;
            it.title = name;
            it.system = true;
            std::wstring p = path;
            it.target = p;
            it.icon = p;
            size_t slash = p.find_last_of(L'\\');
            std::wstring dir = slash == std::wstring::npos ? L"" : p.substr(0, slash);
            if (dir.rfind(profile, 0) == 0) dir = L"~" + dir.substr(wcslen(profile));
            it.subtitle = dir;
            it.detail = it.kind == SearchItem::Kind::Folder ? L"Папка" : L"Документ";
            it.score = match(it.title, q);
            if (it.score <= 0) it.score = 20; // нашлось по содержимому
            out.push_back(it);
            ++n;
        }
        if (name) CoTaskMemFree(name);
        if (path) CoTaskMemFree(path);
        child.Reset();
    }
    std::stable_sort(out.begin(), out.end(), [](const SearchItem& a, const SearchItem& b) { return a.score > b.score; });
    return out;
}

} // namespace tahoe
