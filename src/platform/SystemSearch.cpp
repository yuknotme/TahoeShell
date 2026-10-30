#include "platform/SystemSearch.h"
#include "core/Lang.h"
#include "core/Log.h"

#include <shlobj.h>
#include <shobjidl.h>

#include <thread>

namespace tahoe::prefs {
std::string pageForUri(const std::wstring& uri); // settings/PrefsApp.cpp: страница «Системных настроек» для ms-settings:…
}

namespace tahoe::syssearch {

namespace {

// Панель управления: все элементы и «все задачи» (как «режим бога» Windows). Имена и состав — на языке Windows
constexpr wchar_t kItemsFolder[] = L"shell:::{21EC2020-3AEA-1069-A2DD-08002B30309D}";
constexpr wchar_t kTasksFolder[] = L"shell:::{ED7BA470-8E54-465E-825C-99712043E01C}";
constexpr wchar_t kControlPanelIcon[] = L"::{26EE0668-A00A-44D7-9371-BEB064C98683}";

struct Named {
    const wchar_t* key;   // CLSID элемента или GUID задачи (одинаковые на любом языке Windows)
    const wchar_t* names; // русские и английские имена и слова через «|»
};

// [M] Windows пользователя на английском, а набирает он и по-русски («диспетчер устройств» не находилось вовсе)
const Named kItems[] = {
    {L"{74246BFC-4C96-11D0-ABEF-0020AF6B0B7A}", L"Диспетчер устройств|Device Manager|драйверы|drivers|devmgmt"},
    {L"{7B81BE6A-CE2B-4676-A29E-EB907A5126C5}", L"Программы и компоненты|Programs and Features|удаление программ|удалить программу|uninstall|appwiz"},
    {L"{F2DDFC82-8F12-4CDD-B7DC-D4FE1425AA4D}", L"Звук|Sound|звуковые устройства|mmsys"},
    {L"{025A5937-A6BE-4686-A844-36FE4BEC8B6D}", L"Электропитание|Power Options|схема электропитания|power plan"},
    {L"{6DFD7C5C-2451-11D3-A299-00C04F8EF6AF}", L"Параметры Проводника|File Explorer Options|параметры папок|folder options|свойства папки"},
    {L"{4026492F-2F69-46B8-B9BF-5654FC07E423}", L"Брандмауэр Защитника Windows|Windows Defender Firewall|брандмауэр|firewall"},
    {L"{BB06C0E4-D293-4F75-8A90-CB05B6477EEE}", L"Система|System"},
    {L"{9FE63AFD-59CF-4419-9775-ABCC3849F861}", L"Восстановление|Recovery|восстановление системы|system restore"},
    {L"{E2E7934B-DCE5-43C4-9576-7FE4F75E7480}", L"Дата и время|Date and Time"},
    {L"{62D8ED13-C9D0-4CE8-A914-47DD628FB1B0}", L"Региональные стандарты|Region|формат даты|date format"},
    {L"{6C8EEC18-8D75-41B2-A177-8831D59D2D50}", L"Мышь|Mouse|указатель|pointer|курсор"},
    {L"{725BE8F7-668E-4C7B-8F90-46BDB0936430}", L"Клавиатура|Keyboard"},
    {L"{A8A91A66-3A7D-4424-8D24-04E180695C7A}", L"Устройства и принтеры|Devices and Printers"},
    {L"{1206F5F1-0569-412C-8FEC-3204630DFB70}", L"Диспетчер учётных данных|Credential Manager|сохранённые пароли|saved passwords"},
    {L"{17CD9488-1228-4B2F-88CE-4298E93E0966}", L"Программы по умолчанию|Default Programs"},
    {L"{60632754-C523-4B62-B45C-4172DA012619}", L"Учётные записи пользователей|User Accounts"},
    {L"{87D66A43-7B11-4A28-9811-C86EE395ACF7}", L"Параметры индексирования|Indexing Options|индекс поиска|search index"},
    {L"{8E908FC9-BECC-40F6-915B-F4CA0E70D03D}",
     L"Центр управления сетями и общим доступом|Network and Sharing Center|сетевые подключения|network connections|адаптер|adapter"},
    {L"{D20EA4E1-3957-11D2-A40B-0C5020524153}", L"Инструменты Windows|Windows Tools|Администрирование|Administrative Tools"},
    {L"{C58C4893-3BE0-4B45-ABB5-A63E4B8C8651}", L"Устранение неполадок|Troubleshooting"},
    {L"{D9EF8727-CAC2-4E60-809E-86F80A666C91}", L"Шифрование диска BitLocker|BitLocker Drive Encryption"},
    {L"{F6B6E965-E9B2-444B-9286-10C9152EDBC5}", L"История файлов|File History"},
    {L"{BB64F8A7-BEE7-4E1A-AB8D-7D8273F7FDB6}", L"Центр безопасности и обслуживания|Security and Maintenance"},
    {L"{B98A2BEA-7D42-4558-8BD1-832F41BAC6FD}", L"Архивация и восстановление|Backup and Restore"},
    {L"{9C60DE1E-E5FC-40F4-A487-460851A8D915}", L"Автозапуск|AutoPlay"},
    {L"{A3DD4F92-658A-410F-84FD-6FBBBEF2FFFE}", L"Свойства браузера|Свойства интернета|Internet Options"},
    {L"{B2C761C6-29BC-4F19-9251-E6195265BAF1}", L"Управление цветом|Color Management"},
    {L"{D555645E-D4F8-4C29-A827-D93C859C4F2A}", L"Центр специальных возможностей|Ease of Access Center"},
    {L"{0DF44EAA-FF21-4412-828E-260A8728E7F1}", L"Панель задач и навигация|Taskbar and Navigation"},
    {L"{40419485-C444-4567-851A-2DD7BFA1684D}", L"Телефон и модем|Phone and Modem"},
    {L"{9C73F5E5-7AE7-4E32-A8E8-8D23B85255BF}", L"Центр синхронизации|Sync Center"},
    {L"{F942C606-0914-47AB-BE56-1321B8035096}", L"Дисковые пространства|Storage Spaces"},
    {L"{F82DF8F7-8B9F-442E-A48C-818EA735FF9B}", L"Перо и сенсорный ввод|Pen and Touch"},
    {L"Fonts", L"Шрифты|Fonts"},
};

const Named kTasks[] = {
    {L"{C5361E07-6AA3-4453-81BC-93E8F85EABED}", L"Диспетчер устройств|Device Manager|драйверы|drivers"},
    {L"{EE423D17-7ED8-4B33-9555-C23DEEAFB4B6}",
     L"Создание и форматирование разделов жёсткого диска|Управление дисками|Disk Management|разделы диска|форматировать диск|diskmgmt"},
    {L"{040873CB-404A-49FE-A254-A9BB9CEFAEA5}", L"Удаление программы|удалить программу|удаление программ|uninstall"},
    {L"{37092408-D49C-451D-B56D-78B243DC475C}", L"Изменение переменных среды текущего пользователя|переменные среды|environment variables|path"},
    {L"{E2394C16-F45A-496F-83CC-49E163281662}", L"Изменение системных переменных среды|системные переменные|переменные среды|environment variables"},
    {L"{DD338333-7000-45CC-A84D-64680D6E683D}", L"Создание точки восстановления|точка восстановления|восстановление системы|system restore|restore point"},
    {L"{9891D47B-7E37-4265-BAD2-1FA991543B90}", L"Показ скрытых файлов и папок|скрытые файлы|hidden files"},
    {L"{4A2F952E-0618-467F-ADC5-FEBB66AEB82F}", L"Показ или скрытие расширений файлов|расширения файлов|file extensions"},
    {L"{8BB27EC5-5CB3-4781-BAEE-3439DF4806E4}", L"Выбор схемы управления питанием|схема питания|power plan"},
    {L"{0CDC534D-A9FF-450D-91D8-96C341ED44AA}", L"Изменение системных звуков|системные звуки|system sounds"},
    {L"{5D611F64-7985-459B-BDFF-AEC069CB2625}", L"Управление звуковыми устройствами|звуковые устройства|audio devices"},
    {L"{E5907A23-4A25-4D75-A16E-16822E2FA38B}", L"Настройка функций кнопок питания|кнопка питания|power button"},
    {L"{80A74F0F-B6B6-4314-93AF-98AFDF82A92E}", L"Настройка перехода в спящий режим|спящий режим|sleep"},
    {L"{7D13A5DB-6081-48BD-8EA3-A9D7FE67A335}", L"Дефрагментация и оптимизация дисков|дефрагментация|defragment|оптимизация дисков"},
    {L"{AACA901F-E74F-4894-B074-F55059532853}", L"Освобождение места на диске|очистка диска|disk cleanup|cleanmgr"},
    {L"{91BA8E01-F854-4418-A108-E63323DDAE60}", L"Включение или отключение компонентов Windows|компоненты windows|windows features"},
    {L"{B1FE5142-DEDD-409B-BCC8-547EC08DE84E}",
     L"Просмотр дополнительных параметров системы|дополнительные параметры системы|advanced system settings|быстродействие|performance"},
    {L"{6A10BC7B-2586-4B57-A5AA-C14BDE743DC4}", L"Настройка представления и производительности системы|визуальные эффекты|visual effects|быстродействие"},
    {L"{025CD993-3A34-409A-8BD0-928B06BEE68F}", L"Виртуальная память|файл подкачки|pagefile|virtual memory"},
    {L"{45FDB5DF-1457-4A41-A824-7AD9C75767BC}", L"Просмотр журналов событий|журнал событий|event viewer|event logs"},
    {L"{6775CCA4-CC42-44F7-800C-4E94FF1EA8C0}", L"Просмотр локальных служб|службы|services"},
    {L"{C16A18A2-DC4F-4B7D-92F1-14C430AD17DC}", L"Расписание выполнения задач|планировщик заданий|task scheduler"},
    {L"{9EF86966-2F35-49BE-A9F6-398E0B844411}", L"Просмотр сетевых подключений|сетевые подключения|network connections|адаптеры|ncpa"},
    {L"{9430DB91-B966-4971-A955-E3DBA1F889E7}", L"Диагностика проблем с оперативной памятью|проверка памяти|memory diagnostic"},
    {L"{638F8E21-E157-40D7-97E0-A0C8E4C4E2B5}", L"Изменение параметров контроля учётных записей|контроль учётных записей|uac"},
    {L"{1845AA13-3644-4FBC-B766-EEEF29683256}", L"Переименование этого компьютера|имя компьютера|rename pc"},
    {L"{A7160DE5-E591-4D98-9BB0-0CAC99D5F2D5}", L"Просмотр установленных обновлений|установленные обновления|installed updates"},
    {L"{C86B1923-8E1F-414B-83DB-94B09BA73E15}", L"Создание диска восстановления|диск восстановления|recovery drive"},
    {L"{90AB71CE-BAB6-4CA2-84FE-629338405756}", L"Просмотр журнала стабильности работы|монитор стабильности|reliability"},
    {L"{DF7B19EF-DEA5-47D7-BBA5-9FCBE400A59D}", L"Изменение заставки|заставка|screen saver"},
    {L"{728047C0-00D2-4FDB-A069-06338B92E93B}", L"Разрешение удалённого доступа к компьютеру|удалённый доступ|remote access"},
    {L"{ABB4509D-9043-4EF2-8796-E4646ECF951D}", L"Сопоставление типа файла с расширением|ассоциации файлов|file associations"},
    {L"{1928DA28-C5A7-4F13-AF81-8238D57A793F}", L"Разрешение взаимодействия с приложением через брандмауэр|разрешить через брандмауэр"},
    {L"{B7622F10-9A47-4BF2-B6EF-2C20B4510254}", L"Настройка прокси-сервера|прокси|proxy"},
};

// Системные программы «Пуска» и оснастки — по имени файла
const Named kTools[] = {
    {L"regedit.exe", L"Редактор реестра|Registry Editor|реестр|registry"},
    {L"services.msc", L"Службы|Services"},
    {L"eventvwr.msc", L"Просмотр событий|Event Viewer|журнал событий"},
    {L"taskschd.msc", L"Планировщик заданий|Task Scheduler"},
    {L"compmgmt.msc", L"Управление компьютером|Computer Management"},
    {L"devmgmt.msc", L"Диспетчер устройств|Device Manager"},
    {L"diskmgmt.msc", L"Управление дисками|Disk Management"},
    {L"perfmon.msc", L"Системный монитор|Performance Monitor"},
    {L"perfmon.exe", L"Системный монитор|Performance Monitor"},
    {L"resmon.exe", L"Монитор ресурсов|Resource Monitor"},
    {L"msinfo32.exe", L"Сведения о системе|System Information"},
    {L"msconfig.exe", L"Конфигурация системы|System Configuration"},
    {L"charmap.exe", L"Таблица символов|Character Map"},
    {L"mstsc.exe", L"Подключение к удалённому рабочему столу|Remote Desktop Connection|rdp"},
    {L"osk.exe", L"Экранная клавиатура|On-Screen Keyboard"},
    {L"magnify.exe", L"Экранная лупа|Magnifier"},
    {L"narrator.exe", L"Экранный диктор|Narrator"},
    {L"cleanmgr.exe", L"Очистка диска|Disk Cleanup"},
    {L"dfrgui.exe", L"Оптимизация дисков|Дефрагментация|Defragment and Optimize Drives"},
    {L"cmd.exe", L"Командная строка|Command Prompt"},
    {L"powershell.exe", L"PowerShell|Пауэршелл"},
    {L"control.exe", L"Панель управления|Control Panel"},
    {L"taskmgr.exe", L"Диспетчер задач|Task Manager"},
    {L"mdsched.exe", L"Средство проверки памяти Windows|Windows Memory Diagnostic"},
    {L"recoverydrive.exe", L"Диск восстановления|Recovery Drive"},
    {L"gpedit.msc", L"Редактор локальной групповой политики|Group Policy Editor"},
    {L"secpol.msc", L"Локальная политика безопасности|Local Security Policy"},
    {L"lusrmgr.msc", L"Локальные пользователи и группы|Local Users and Groups"},
    {L"wf.msc", L"Брандмауэр Защитника Windows в режиме повышенной безопасности|брандмауэр|firewall"},
    {L"odbcad32.exe", L"Источники данных ODBC|ODBC Data Sources"},
    {L"psr.exe", L"Средство записи действий|Steps Recorder"},
    {L"quickassist.exe", L"Быстрая помощь|Quick Assist"},
    {L"sndvol.exe", L"Микшер громкости|Volume Mixer"},
    {L"winver.exe", L"Версия Windows|winver"},
    {L"dxdiag.exe", L"Средство диагностики DirectX|DirectX Diagnostic Tool"},
    {L"comexp.msc", L"Службы компонентов|Component Services"},
    {L"printmanagement.msc", L"Управление печатью|Print Management"},
    {L"iscsicpl.exe", L"Инициатор iSCSI|iSCSI Initiator"},
    {L"fsquirt.exe", L"Передача файлов через Bluetooth|Bluetooth File Transfer"},
};

// Страницы «Параметров Windows». Те, что есть в «Системных настройках», дают своим разделам слова для поиска;
// остальные — отдельные результаты (открываются в «Параметрах»)
struct Page {
    const wchar_t* uri;
    const wchar_t* ru;
    const wchar_t* en;
    const wchar_t* words;
};
const Page kPages[] = {
    {L"ms-settings:display", L"Дисплей", L"Display", L"разрешение экрана|screen resolution|масштаб|scale|частота обновления|refresh rate|hdr|монитор|monitor"},
    {L"ms-settings:nightlight", L"Ночной свет", L"Night light", L"синий свет|blue light"},
    {L"ms-settings:display-advancedgraphics", L"Графика", L"Graphics", L"видеокарта|gpu|производительность графики"},
    {L"ms-settings:appsfeatures", L"Установленные приложения", L"Installed apps",
     L"удаление программ|удалить программу|uninstall|apps and features|программы и компоненты"},
    {L"ms-settings:defaultapps", L"Приложения по умолчанию", L"Default apps", L"браузер по умолчанию|default browser|открывать с помощью"},
    {L"ms-settings:startupapps", L"Автозагрузка", L"Startup apps", L"автозапуск|startup|при входе"},
    {L"ms-settings:windowsupdate", L"Центр обновления Windows", L"Windows Update", L"обновления|updates|обновить windows"},
    {L"ms-settings:storagesense", L"Память устройства", L"Storage", L"место на диске|disk space|очистка диска|storage sense|контроль памяти"},
    {L"ms-settings:about", L"О системе", L"About", L"имя компьютера|pc name|характеристики|specs|версия windows|ключ продукта"},
    {L"ms-settings:network-status", L"Сеть и Интернет", L"Network & internet", L"ip адрес|ip address|интернет|internet|подключение"},
    {L"ms-settings:network-proxy", L"Прокси-сервер", L"Proxy", L"прокси|proxy"},
    {L"ms-settings:sound", L"Звук", L"Sound", L"громкость|volume|динамики|speakers|микрофон|microphone"},
    {L"ms-settings:apps-volume", L"Микшер громкости", L"Volume mixer", L"микшер|mixer|громкость приложений"},
    {L"ms-settings:powersleep", L"Питание и спящий режим", L"Power & sleep", L"сон|sleep|отключение экрана|питание|power"},
    {L"ms-settings:batterysaver", L"Батарея", L"Battery", L"экономия заряда|battery saver|аккумулятор"},
    {L"ms-settings:personalization-background", L"Фон", L"Background", L"обои|wallpaper|фон рабочего стола"},
    {L"ms-settings:colors", L"Цвета", L"Colors", L"тёмная тема|dark mode|светлая тема|light mode|акцент|accent"},
    {L"ms-settings:themes", L"Темы", L"Themes", L"тема|theme"},
    {L"ms-settings:lockscreen", L"Экран блокировки", L"Lock screen", L"блокировка экрана"},
    {L"ms-settings:fonts", L"Шрифты", L"Fonts", L"шрифт|font"},
    {L"ms-settings:taskbar", L"Панель задач", L"Taskbar", L"taskbar"},
    {L"ms-settings:notifications", L"Уведомления", L"Notifications", L"оповещения"},
    {L"ms-settings:quiethours", L"Не беспокоить", L"Do not disturb", L"фокусировка|focus"},
    {L"ms-settings:multitasking", L"Многозадачность", L"Multitasking", L"прикрепление окон|snap|alt tab"},
    {L"ms-settings:clipboard", L"Буфер обмена", L"Clipboard", L"журнал буфера обмена|clipboard history"},
    {L"ms-settings:mousetouchpad", L"Мышь", L"Mouse", L"скорость указателя|pointer speed|колесо мыши|scroll"},
    {L"ms-settings:typing", L"Ввод", L"Typing", L"автозамена|autocorrect|проверка орфографии|spellcheck"},
    {L"ms-settings:keyboard", L"Клавиатура", L"Keyboard", L"раскладка|keyboard layout|язык ввода|input language"},
    {L"ms-settings:regionlanguage", L"Язык и регион", L"Language & region", L"язык|language|регион|region|язык интерфейса"},
    {L"ms-settings:dateandtime", L"Дата и время", L"Date & time", L"часовой пояс|time zone|время|time"},
    {L"ms-settings:printers", L"Принтеры и сканеры", L"Printers & scanners", L"принтер|printer|сканер|scanner"},
    {L"ms-settings:bluetooth", L"Bluetooth и устройства", L"Bluetooth & devices", L"блютуз|наушники|headphones|устройства|devices"},
    {L"ms-settings:yourinfo", L"Ваши данные", L"Your info", L"учётная запись|account|аккаунт"},
    {L"ms-settings:signinoptions", L"Варианты входа", L"Sign-in options", L"пароль|password|pin|пин-код|windows hello|отпечаток"},
    {L"ms-settings:otherusers", L"Другие пользователи", L"Other users", L"пользователи|users|семья|family"},
    {L"ms-settings:gaming-gamemode", L"Игровой режим", L"Game Mode", L"игры|games|game bar|игровая панель"},
    {L"ms-settings:easeofaccess", L"Специальные возможности", L"Accessibility", L"экранный диктор|narrator|экранная лупа|magnifier|контрастность"},
    {L"ms-settings:privacy", L"Конфиденциальность и защита", L"Privacy & security", L"разрешения|permissions|безопасность|security"},
    {L"ms-settings:privacy-webcam", L"Камера", L"Camera", L"веб-камера|webcam|доступ к камере"},
    {L"ms-settings:privacy-microphone", L"Микрофон", L"Microphone", L"доступ к микрофону"},
    {L"ms-settings:privacy-location", L"Расположение", L"Location", L"геолокация|местоположение"},
    {L"ms-settings:windowsdefender", L"Безопасность Windows", L"Windows Security", L"защитник|defender|антивирус|antivirus|брандмауэр|firewall"},
    {L"ms-settings:recovery", L"Восстановление", L"Recovery", L"сброс|reset|вернуть компьютер в исходное состояние|reset this pc|откат"},
    {L"ms-settings:backup", L"Архивация", L"Backup", L"резервная копия|onedrive"},
    {L"ms-settings:autoplay", L"Автозапуск", L"AutoPlay", L"автозапуск носителей"},
    {L"ms-settings:optionalfeatures", L"Дополнительные компоненты", L"Optional features", L"компоненты windows|windows features"},
    {L"ms-settings:remotedesktop", L"Удалённый рабочий стол", L"Remote Desktop", L"удаленный рабочий стол|rdp"},
    {L"ms-settings:activation", L"Активация", L"Activation", L"активация windows|ключ продукта|product key"},
    {L"ms-settings:troubleshoot", L"Устранение неполадок", L"Troubleshoot", L"неполадки|исправить|fix"},
    {L"ms-settings:developers", L"Для разработчиков", L"For developers", L"режим разработчика|developer mode|sudo"},
    {L"ms-settings:usb", L"USB", L"USB", L"флешка"},
    {L"ms-settings:pen", L"Перо и Windows Ink", L"Pen & Windows Ink", L"перо|стилус|stylus"},
    {L"ms-settings:speech", L"Речь", L"Speech", L"распознавание речи|голосовой ввод"},
    {L"ms-settings:videoplayback", L"Воспроизведение видео", L"Video playback", L"видео|video"},
    {L"ms-settings:mobile-devices", L"Мобильные устройства", L"Mobile devices", L"телефон|phone|связь с телефоном|phone link"},
    {L"ms-settings:cortana-windowssearch", L"Поиск в Windows", L"Searching Windows", L"индексирование|indexing|индекс поиска"},
    {L"ms-settings:deviceencryption", L"Шифрование устройства", L"Device encryption", L"bitlocker|шифрование"},
};

std::vector<std::wstring> split(const wchar_t* s) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (const wchar_t* p = s; *p; ++p) {
        if (*p == L'|') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur += *p;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::wstring upper(std::wstring s) {
    if (!s.empty()) CharUpperBuffW(s.data(), (DWORD)s.size());
    return s;
}

void addNames(SearchItem& it, const wchar_t* names) {
    for (std::wstring& n : split(names)) {
        bool dup = _wcsicmp(n.c_str(), it.title.c_str()) == 0;
        for (const std::wstring& a : it.aliases) dup |= _wcsicmp(a.c_str(), n.c_str()) == 0;
        if (!dup) it.aliases.push_back(std::move(n));
    }
}

const Named* find(const Named* table, size_t n, const std::wstring& key) {
    const std::wstring k = upper(key);
    for (size_t i = 0; i < n; ++i)
        if (upper(table[i].key) == k) return &table[i];
    return nullptr;
}

// Дети папки оболочки: {имя, разбор относительно папки, разбор от рабочего стола}
template <typename Fn>
void children(const wchar_t* folder, Fn&& fn) {
    ComPtr<IShellItem> root;
    if (FAILED(SHCreateItemFromParsingName(folder, nullptr, IID_PPV_ARGS(&root)))) return;
    ComPtr<IEnumShellItems> items;
    if (FAILED(root->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items)))) return;
    ComPtr<IShellItem> child;
    while (items->Next(1, &child, nullptr) == S_OK) {
        PWSTR name = nullptr, rel = nullptr, abs = nullptr;
        if (SUCCEEDED(child->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && SUCCEEDED(child->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &rel)) &&
            name && *name && rel) {
            child->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &abs);
            if (!fn(child.Get(), std::wstring(name), std::wstring(rel), abs ? std::wstring(abs) : std::wstring())) {
                CoTaskMemFree(name), CoTaskMemFree(rel), CoTaskMemFree(abs);
                return;
            }
        }
        CoTaskMemFree(name), CoTaskMemFree(rel), CoTaskMemFree(abs);
        child.Reset();
    }
}

std::wstring clsidOf(const std::wstring& rel) {
    // «::{74246BFC-…}» → «{74246BFC-…}»; «Fonts» — как есть
    return rel.rfind(L"::", 0) == 0 ? rel.substr(2) : rel;
}

} // namespace

std::vector<SearchItem> enumerate() {
    std::vector<SearchItem> out;
    children(kItemsFolder, [&](IShellItem*, const std::wstring& name, const std::wstring& rel, const std::wstring& abs) {
        SearchItem it;
        it.kind = SearchItem::Kind::Setting;
        it.title = name;
        it.system = true; // название — из Windows, как есть
        it.detail = L"Панель управления";
        it.target = L"cpl:item:" + rel;
        it.icon = abs.empty() ? std::wstring(kControlPanelIcon) : abs;
        it.symbol = "gearshape";
        if (const Named* n = find(kItems, std::size(kItems), clsidOf(rel))) addNames(it, n->names);
        out.push_back(std::move(it));
        return true;
    });
    const size_t items = out.size();
    children(kTasksFolder, [&](IShellItem*, const std::wstring& name, const std::wstring& rel, const std::wstring&) {
        // Задача с тем же названием, что элемент («Device Manager» есть и там, и там) — один результат
        for (size_t k = 0; k < items; ++k)
            if (!_wcsicmp(out[k].title.c_str(), name.c_str())) return true;
        SearchItem it;
        it.kind = SearchItem::Kind::Setting;
        it.title = name;
        it.system = true;
        it.detail = L"Панель управления";
        it.target = L"cpl:task:" + rel;
        it.icon = kControlPanelIcon; // у задач своего значка нет — значок Панели управления
        it.symbol = "gearshape";
        if (const Named* n = find(kTasks, std::size(kTasks), rel)) addNames(it, n->names);
        out.push_back(std::move(it));
        return true;
    });
    const size_t tasks = out.size() - items;
    // Страницы «Параметров Windows», которых нет в «Системных настройках»
    for (const Page& p : kPages) {
        if (!prefs::pageForUri(p.uri).empty()) continue; // свой раздел есть — ему слова (paneKeywords)
        SearchItem it;
        it.kind = SearchItem::Kind::Setting;
        it.title = lang::en() ? p.en : p.ru;
        it.system = true;
        it.detail = L"Параметры Windows";
        it.target = p.uri;
        it.symbol = "gearshape";
        it.apple = L"app:System Settings"; // окна «Параметров» в Dock — «Системные настройки»
        addNames(it, lang::en() ? p.ru : p.en);
        addNames(it, p.words);
        out.push_back(std::move(it));
    }
    TLOG("search: %zu control panel items, %zu tasks, %zu Windows settings pages", items, tasks, out.size() - items - tasks);
    return out;
}

std::vector<std::pair<std::string, std::wstring>> paneKeywords() {
    std::vector<std::pair<std::string, std::wstring>> out;
    for (const Page& p : kPages) {
        const std::string pane = prefs::pageForUri(p.uri);
        if (pane.empty()) continue;
        out.push_back({pane, p.ru});
        out.push_back({pane, p.en});
        for (std::wstring& w : split(p.words)) out.push_back({pane, std::move(w)});
    }
    return out;
}

void addToolNames(SearchItem& app, const std::wstring& fileNameLower, void (*add)(SearchItem&, std::wstring)) {
    if (const Named* n = find(kTools, std::size(kTools), fileNameLower))
        for (std::wstring& name : split(n->names)) add(app, std::move(name));
}

bool open(const std::wstring& target) {
    const bool item = target.rfind(L"cpl:item:", 0) == 0, task = target.rfind(L"cpl:task:", 0) == 0;
    if (!item && !task) return false;
    const std::wstring rel = target.substr(9);
    // Право выйти вперёд — сейчас, пока оно наше (щелчок получили мы), запуск — в своём потоке (как Launcher)
    AllowSetForegroundWindow(ASFW_ANY);
    std::thread([rel, item] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        bool done = false;
        // Элемент находится заново среди детей своей папки, и запускается его действие по умолчанию — как двойной щелчок
        // в Панели управления (по строке разбора задачи Windows их не открывает: SHParseDisplayName — E_INVALIDARG)
        children(item ? kItemsFolder : kTasksFolder, [&](IShellItem* child, const std::wstring&, const std::wstring& r, const std::wstring&) {
            if (_wcsicmp(r.c_str(), rel.c_str()) != 0) return true;
            PIDLIST_ABSOLUTE pidl = nullptr;
            if (SUCCEEDED(SHGetIDListFromObject(child, &pidl))) {
                SHELLEXECUTEINFOW sei{sizeof(sei)};
                sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
                sei.lpIDList = pidl;
                sei.nShow = SW_SHOWNORMAL;
                done = ShellExecuteExW(&sei) != FALSE;
                CoTaskMemFree(pidl);
            }
            return false;
        });
        if (!done) TLOG("search: control panel %s not opened: %s", item ? "item" : "task", narrow(rel).c_str());
        CoUninitialize();
    }).detach();
    return true;
}

} // namespace tahoe::syssearch
