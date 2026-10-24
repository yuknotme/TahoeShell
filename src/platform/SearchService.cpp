#include "platform/SearchService.h"
#include "core/Lang.h"
#include "core/Log.h"

#include <shlobj.h>
#include <shobjidl.h>

namespace tahoe {

namespace {

std::wstring lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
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

// Встроенные действия и разделы настроек Windows. keywords — синонимы для поиска (рус./англ.)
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
    {SearchItem::Kind::Setting, L"Системные настройки", L"settings параметры настройки windows", L"ms-settings:", "gearshape", L"Настройки", L"app:System Settings"},
    {SearchItem::Kind::Setting, L"Wi-Fi", L"wifi сеть интернет вайфай network", L"ms-settings:network-wifi", "wifi", L"Настройки", L"Wi-Fi.appex"},
    {SearchItem::Kind::Setting, L"Bluetooth", L"блютуз bluetooth устройства", L"ms-settings:bluetooth", "dot.radiowaves.left.and.right", L"Настройки", L"Bluetooth.appex"},
    {SearchItem::Kind::Setting, L"Экран", L"дисплей монитор разрешение яркость display", L"ms-settings:display", "display", L"Настройки", L"DisplaysExt.appex"},
    {SearchItem::Kind::Setting, L"Звук", L"sound громкость аудио динамики микрофон", L"ms-settings:sound", "speaker.wave.2.fill", L"Настройки", L"Sound.appex"},
    {SearchItem::Kind::Setting, L"Обои", L"wallpaper фон рабочий стол персонализация", L"ms-settings:personalization-background", "photo", L"Настройки", L"Wallpaper.appex"},
    {SearchItem::Kind::Setting, L"Оформление", L"тема тёмная светлая цвета appearance dark", L"ms-settings:colors", "circle.lefthalf.filled", L"Настройки", L"Appearance.appex"},
    {SearchItem::Kind::Setting, L"Уведомления", L"notifications не беспокоить фокус", L"ms-settings:notifications", "bell", L"Настройки", L"NotificationsSettings.appex"},
    {SearchItem::Kind::Setting, L"Приложения", L"apps программы удалить установленные", L"ms-settings:appsfeatures", "square.grid.2x2", L"Настройки", L"type:com.apple.graphic-icon.default-apps"},
    {SearchItem::Kind::Setting, L"Обновления Windows", L"update обновление windows update", L"ms-settings:windowsupdate", "arrow.triangle.2.circlepath", L"Настройки", L"SoftwareUpdateSettingsExtension.appex"},
    {SearchItem::Kind::Setting, L"Питание и батарея", L"power battery сон питание батарея", L"ms-settings:powersleep", "battery.100", L"Настройки", L"type:com.apple.graphic-icon.battery|type:com.apple.graphic-icon.energy"},
    {SearchItem::Kind::Setting, L"Мышь", L"mouse курсор указатель тачпад", L"ms-settings:mousetouchpad", "computermouse", L"Настройки", L"MouseExtension.appex"},
    {SearchItem::Kind::Setting, L"Клавиатура", L"keyboard язык раскладка ввод", L"ms-settings:keyboard", "keyboard", L"Настройки", L"KeyboardSettings.appex"},
    {SearchItem::Kind::Setting, L"Дата и время", L"date time часы время", L"ms-settings:dateandtime", "clock", L"Настройки", L"DateAndTime Extension.appex"},
    {SearchItem::Kind::Setting, L"Принтеры и сканеры", L"printers принтер печать сканер", L"ms-settings:printers", "printer", L"Настройки", L"PrinterScannerSettings.appex"},
    {SearchItem::Kind::Setting, L"Учётная запись", L"account пользователь профиль аккаунт", L"ms-settings:yourinfo", "person.crop.circle", L"Настройки", L"type:com.apple.graphic-icon.account|UsersGroups.appex"},
    {SearchItem::Kind::Setting, L"Хранилище", L"storage диск память место", L"ms-settings:storagesense", "internaldrive", L"Настройки", L"Storage.appex"},
    {SearchItem::Kind::Action, L"Заблокировать экран", L"lock блокировка замок", L"lock", "lock", L"Действие", L"LockScreen.appex"},
    {SearchItem::Kind::Action, L"Режим сна", L"sleep сон", L"sleep", "moon", L"Действие"},
    {SearchItem::Kind::Action, L"Перезагрузить", L"restart reboot перезапуск", L"restart", "arrow.clockwise", L"Действие"},
    {SearchItem::Kind::Action, L"Выключить", L"shutdown power off выключение", L"shutdown", "power", L"Действие"},
    {SearchItem::Kind::Action, L"Завершить сеанс", L"logout sign out выйти из системы", L"logout", "rectangle.portrait.and.arrow.right", L"Действие"},
    {SearchItem::Kind::Action, L"Настройки TahoeShell", L"tahoeshell tahoe dock док строка меню", L"tahoe-settings", "gearshape", L"TahoeShell", L"app:System Settings"},
    {SearchItem::Kind::Action, L"Снимок экрана", L"screenshot скриншот снимок", L"screenshot", "camera.viewfinder", L"Действие", L"app:Screenshot"},
    {SearchItem::Kind::Folder, L"Загрузки", L"downloads", L"shell:Downloads", "arrow.down.circle", L"Папка", L"folder:downloads"},
    {SearchItem::Kind::Folder, L"Документы", L"documents", L"shell:Personal", "doc", L"Папка", L"folder:documents"},
    {SearchItem::Kind::Folder, L"Рабочий стол", L"desktop", L"shell:Desktop", "menubar.dock.rectangle", L"Папка", L"folder:desktop"},
    {SearchItem::Kind::Folder, L"Изображения", L"pictures фото картинки", L"shell:My Pictures", "photo", L"Папка"},
    {SearchItem::Kind::Folder, L"Корзина", L"trash recycle bin", L"shell:RecycleBinFolder", "trash", L"Папка", L"trash:empty"},
    {SearchItem::Kind::Folder, L"Этот компьютер", L"this pc computer диски", L"shell:MyComputerFolder", "desktopcomputer", L"Папка"},
};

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
        std::wstring s;
        while (iswdigit(*p) || *p == L'.' || *p == L',') s += *p == L',' ? L'.' : *p, ++p;
        if (s.empty()) {
            ok = false;
            return 0;
        }
        return _wtof(s.c_str());
    }
    double factor() {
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

} // namespace

bool SearchService::calculate(const std::wstring& expr, double& result) {
    bool digit = false, op = false;
    for (wchar_t c : expr) {
        digit |= iswdigit(c) != 0;
        op |= wcschr(L"+-−*×/÷^%()", c) != nullptr;
    }
    if (!digit || !op) return false;
    Calc c{expr.c_str()};
    result = c.expr();
    c.ws();
    return c.ok && *c.p == 0 && std::isfinite(result);
}

double SearchService::match(const std::wstring& textIn, const std::wstring& queryIn) {
    if (queryIn.empty()) return 0;
    const std::wstring text = lower(textIn), q = lower(queryIn);
    if (text.rfind(q, 0) == 0) return 100 - std::min<size_t>(text.size() - q.size(), 30) * 0.3; // начало названия
    // Начало слова
    for (size_t i = 1; i < text.size(); ++i)
        if (!iswalnum(text[i - 1]) && text.compare(i, q.size(), q) == 0) return 80;
    // Первые буквы слов («ts» → TahoeShell Settings)
    std::wstring initials;
    for (size_t i = 0; i < text.size(); ++i)
        if (iswalnum(text[i]) && (i == 0 || !iswalnum(text[i - 1]) || (iswupper(textIn[i]) && !iswupper(textIn[i - 1])))) initials += text[i];
    if (q.size() >= 2 && initials.rfind(q, 0) == 0) return 65;
    if (text.find(q) != std::wstring::npos) return 50;
    return 0;
}

void SearchService::start(HWND notify) {
    notify_ = notify;
    for (auto& b : kBuiltins) {
        SearchItem it;
        it.kind = b.kind;
        it.title = b.title;
        it.subtitle = b.keywords; // ищем и по синонимам; в интерфейсе подпись не показывается
        it.target = b.target;
        it.symbol = b.symbol;
        it.detail = b.detail;
        if (b.apple) it.apple = b.apple;
        actions_.push_back(it);
    }
    thread_ = std::thread([this] { worker(); });
}

void SearchService::stop() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void SearchService::refreshApps() {
    {
        std::lock_guard lock(mutex_);
        if (GetTickCount64() - appsTime_ < 5 * 60 * 1000 && !apps_.empty()) return;
        wantApps_ = true;
    }
    cv_.notify_all();
}

std::vector<SearchItem> SearchService::quick(const std::wstring& query) const {
    std::vector<SearchItem> out;
    std::wstring q = query;
    while (!q.empty() && q.back() == L' ') q.pop_back();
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
    std::lock_guard lock(mutex_);
    for (auto& a : apps_) {
        double s = match(a.title, q);
        if (s > 0) {
            SearchItem it = a;
            it.score = s + 10;
            out.push_back(it);
        }
    }
    for (auto& a : actions_) {
        // По названию на языке интерфейса тоже: «System Settings» находится и по-английски
        double s = std::max({match(a.title, q), match(lang::tr(a.title), q), match(a.subtitle, q) * 0.8});
        if (s > 0) {
            SearchItem it = a;
            it.subtitle.clear();
            it.score = s + (a.kind == SearchItem::Kind::Setting ? 3 : 5);
            out.push_back(it);
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const SearchItem& a, const SearchItem& b) { return a.score > b.score; });
    return out;
}

uint64_t SearchService::requestFiles(const std::wstring& query) {
    uint64_t gen;
    {
        std::lock_guard lock(mutex_);
        fileQuery_ = query;
        gen = ++fileGen_;
    }
    cv_.notify_all();
    return gen;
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
            cv_.wait(lock, [&] { return quit_ || wantApps_ || fileGen_ != handled; });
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
            std::lock_guard lock(mutex_);
            apps_ = std::move(list);
            appsTime_ = GetTickCount64();
            TLOG("search: %zu apps", apps_.size());
        }
        if (gen) {
            handled = gen;
            // Небольшая пауза: пока пользователь печатает, старые запросы не запускаем
            Sleep(90);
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
    CoUninitialize();
}

std::vector<SearchItem> SearchService::enumerateApps() {
    // Все приложения «Пуска» — и обычные, и из Store: виртуальная папка shell:AppsFolder
    std::vector<SearchItem> out;
    ComPtr<IShellItem> folder;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder)))) return out;
    ComPtr<IEnumShellItems> items;
    if (FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items)))) return out;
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
            if (!junk && !n.empty()) {
                SearchItem it;
                it.kind = SearchItem::Kind::App;
                it.title = n;
                it.target = L"aumid:" + pn;
                it.icon = it.target;
                it.detail = L"Приложение";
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
    while (n < 40 && items->Next(1, &child, nullptr) == S_OK) {
        if (fileGen_ != generation) break; // пользователь уже набрал другое
        PWSTR name = nullptr, path = nullptr;
        SFGAOF attrs = 0;
        child->GetAttributes(SFGAO_FOLDER, &attrs);
        if (SUCCEEDED(child->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && SUCCEEDED(child->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            SearchItem it;
            it.kind = (attrs & SFGAO_FOLDER) ? SearchItem::Kind::Folder : SearchItem::Kind::File;
            it.title = name;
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
