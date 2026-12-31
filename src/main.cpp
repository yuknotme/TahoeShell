// TahoeShell — Dock и Menu Bar в стиле macOS Tahoe 26 для Windows 11.
//
// Процессы:
//   TahoeShell.exe                 — watchdog: запускает рабочий процесс и следит за ним.
//                                    Если тот упал — возвращает панель задач Windows и перезапускает его.
//   TahoeShell.exe --child         — рабочий процесс (Dock, Menu Bar).
//   TahoeShell.exe --restore-taskbar — аварийно вернуть панель задач.
// Общие ключи: --config <папка>, --shaders <папка>.

#include "app/App.h"
#include "core/Log.h"
#include "core/Lang.h"

#include <csignal>
#include <dbghelp.h>
#include <setupapi.h>
#include <devguid.h>

#pragma comment(lib, "setupapi.lib")
#include "core/Paths.h"
#include "finder/FinderApp.h"
#include "finder/FinderLink.h"
#include "platform/NotificationService.h"
#include "platform/SystemOverrides.h"
#include "platform/Taskbar.h"
#include "platform/WindowAnimations.h"
#include "platform/Autostart.h"
#include "platform/DesktopShell.h"
#include "platform/AppleIcons.h"
#include "platform/MacIcons.h"
#include "platform/AppStoreIcons.h"
#include "platform/Launcher.h"
#include "platform/MinimizeGate.h"
#include "platform/Monitors.h"
#include "platform/SearchService.h"
#include "platform/TextRecognizer.h"
#include "platform/Translator.h"
#include "platform/Converter.h"
#include "settings/PrefsApp.h"
#include "setup/SetupApp.h"
#include "setup/SetupInstall.h"

using namespace tahoe;

namespace tahoe {
int runSpecimen(const std::wstring& configDir, const std::wstring& jobPath);
int runVideoFrames(const std::vector<std::wstring>& args);
int runScreenGrab(const std::wstring& out);
int runTestTrayApp(const std::wstring& logPath);
int runTestToastApp(const std::wstring& logPath);
int runTestWindowApp(int x, int y, int w, int h, bool fullMax);
int runMenuCheck(const std::wstring& configDir, const std::wstring& outPath, const std::wstring& target,
                 const std::vector<std::wstring>& run);
bool writeHangReport(HANDLE process, DWORD pid, const std::wstring& textPath, const std::wstring& dumpPath);
}

namespace {

struct Args {
    bool child = false;
    bool restoreTaskbar = false;
    std::wstring configDir, shaderDir;
    std::wstring snapshot;
    int snapshotDelay = 1500; // --snapshot-delay: через сколько мс снимать (фоновые подсчёты, например «Хранилище»)
    float hover = -1;
    int openMenu = -1;
    bool exitAfter = false;
    std::wstring selfTest;
    std::wstring genieLab;   // --genie-lab <папка>: как сворачивается окно, которое программа сворачивает сама (src/app/GenieLab)
    std::wstring selfTestOnly; // --only genie,spotlight: из самопроверки — только эти разделы (быстрая проверка)
    bool noUser = false;     // --no-user: без личных настроек (снимки для сравнения с Mac)
    std::wstring appearance; // --appearance light|dark: оформление поверх настроек (только в памяти — для проверок)
    std::wstring lang;       // --lang ru|en: язык интерфейса поверх настроек (снимки и проверки по умолчанию — русский)
    std::wstring accent;     // --accent purple|red|…: цвет акцента поверх настроек (только в памяти — для проверок)
    std::wstring iconStyle;  // --icon-style default|dark|clear|tinted: стиль значков Apple поверх настроек (только в памяти)
    std::wstring backdrop;   // --backdrop <png>: стекло видит эту картинку вместо рабочего стола (сравнение с кадрами Mac)
    std::wstring specimen;
    std::wstring autostart;  // --autostart on|off: включить/выключить запуск при входе (задача планировщика + Run)
    std::wstring elevatedHelper; // --elevated-helper on|off: помощник администратора (крючок сворачивания в программы администратора)
    std::vector<std::wstring> videoFrames; // --video-frames и всё после него
    std::wstring desktopProbe;             // --desktop-probe <файл>: что видно о рабочем столе (без изменений)
    std::wstring desktopMenu;              // --desktop-menu x,y[,folder|sort]: меню рабочего стола перед снимком
    std::wstring openIsland, islandArt;    // --open-island [compact|peek|expanded], --island-art картинка: «Остров» перед снимком
    std::wstring islandHover;              // --island-hover точка (play, tile0, untile0, tab1, clear…): курсор над ней на снимке
    bool islandDemo = false;               // --island-demo [вид]: пример в острове без снимка — живая проверка курсором
    int demoSeconds = 60;                  // --demo-seconds N: столько работает --island-demo
    std::wstring openCc;                   // --open-cc [wifi|sound|display|bluetooth|ethernet|stats]: Пункт управления перед снимком
    std::wstring openSwitcher;             // --open-switcher [имя,имя…]: переключатель программ перед снимком
    std::wstring grabScreen;               // --grab-screen <png>: снимок монитора через Windows.Graphics.Capture
    int screenshot = -1;                   // --screenshot [0|1|2|cancel]: работающей оболочке — снимок экрана в острове (панель, область, весь экран; отмена — 3)
    // --live-key <клавиша> [ctrl] [shift], --live-type <текст>: работающей оболочке — клавиши снимка «вживую» (живые проверки:
    // подложенные нажатия уходили бы окну впереди, а не замёрзшему экрану)
    std::wstring liveKey, liveType;
    bool liveCtrl = false, liveShift = false;
    std::wstring testTrayApp;              // --test-tray-app <журнал>: «программа» со значками трея для самопроверки
    std::wstring testToastApp;             // --test-toast-app <журнал>: «мессенджер» с полем ответа в уведомлении
    std::wstring replyCheck;               // --reply-check <файл>: ответ из острова доходит до «мессенджера» (не до чатов)
    std::vector<std::wstring> testWindow;  // --test-window <x> <y> <w> <h> [fullmax]: «программа» с окном (самопроверка window-fit)
    std::vector<std::wstring> displayPosition; // --display-position <\\.\DISPLAYn> <x> <y>: расставить мониторы (как «Дисплеи»)
    std::wstring finderPath, finderInstance;
    bool finderQuit = false, badFinderArgs = false;
    std::wstring app;                      // --app settings: приложение «Системные настройки» (src/settings); --app setup — ассистент
    bool setup = false;                    // --setup: сначала ассистент первого запуска (src/setup), как на новом ПК
    std::wstring pane, row;                // --pane <страница>, --row <строка>: что открыть в нём
    std::wstring at;                       // --at x,y: где окно «Системных настроек» (снимки для сравнения с Mac)
    float scroll = 0;                      // --scroll pt: прокрутка содержимого (снимки прокрученной страницы)
    float sideScroll = 0;                  // --side-scroll pt: прокрутка списка боковой панели (снимки)
    std::wstring hold;                     // --hold x,y: зажать кнопку мыши в точке окна настроек (снимки)
    std::wstring click;                    // --click x,y или row:<строка>: нажать и отпустить в окне настроек (листы, меню)
    bool inactive = false;                 // --inactive: снимок окна настроек не в фокусе
    std::wstring dumpPages, verifyWrites;  // --dump-pages / --verify-writes <файл>: проверки «Системных настроек»
    std::wstring clickAll;                 // --click-all <файл>: нажать все кнопки «Системных настроек» в «песочнице»
    std::wstring bench;                    // --bench <файл>: замер плавности «Системных настроек» (прокрутка, размер окна)
    float uiScale = 0;                     // --ui-scale 1.25: масштаб «Системных настроек» поверх настроек (проверка)
    std::vector<std::wstring> elevated;    // --elevated <действие…>: одно действие с правами администратора (запрос UAC)
    std::wstring macIconsScript;           // --mac-icons-script <файл>: скрипт для Mac со списком программ этого ПК
    std::wstring importMacIcons;           // --import-mac-icons <zip> [папка]: принять архив значков программ с Mac (TahoeIcons4.zip) —
    std::wstring importMacIconsTo;         //   в выгрузку значков Apple или в другую папку (проверка)
    std::wstring appStoreCheck;            // --appstore-check <папка>: поиск значков App Store на известных программах (сеть)
    std::wstring searchCheck;              // --search-check <файл> <запрос>…: выдача Spotlight на запросы (настройка поиска)
    std::wstring noticeCheck;              // --notice-check <файл>: уведомления и куда ведёт нажатие на каждое («Остров»)
    std::wstring launchCheck, launchCheckTarget; // --launch-check <журнал> <exe|lnk>: запуск как из Dock (RelaunchGuard)
    // --text-check <файл> <картинка> [--translate]: текст и QR-коды картинки (Live Text снимка) и, по желанию, перевод
    std::wstring textCheck, textCheckImage;
    bool textCheckTranslate = false;
    std::vector<std::wstring> searchQueries;
    std::vector<std::wstring> menuCheck;   // --menu-check <файл> <программа.exe|desktop> [«Меню>Пункт»…]: меню программы (app/MenuCheck)
};

Args parseArgs() {
    Args a;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        std::wstring s = argv[i];
        if (s == L"--child") a.child = true;
        else if (s == L"--restore-taskbar") a.restoreTaskbar = true;
        else if (s == L"--config" && i + 1 < argc) a.configDir = argv[++i];
        else if (s == L"--shaders" && i + 1 < argc) a.shaderDir = argv[++i];
        else if (s == L"--snapshot" && i + 1 < argc) a.snapshot = argv[++i];
        else if (s == L"--snapshot-delay" && i + 1 < argc) a.snapshotDelay = _wtoi(argv[++i]);
        else if (s == L"--hover" && i + 1 < argc) a.hover = (float)_wtof(argv[++i]);
        else if (s == L"--open-menu" && i + 1 < argc) a.openMenu = _wtoi(argv[++i]);
        else if (s == L"--exit-after") a.exitAfter = true;
        else if (s == L"--self-test" && i + 1 < argc) a.selfTest = argv[++i];
        else if (s == L"--genie-lab" && i + 1 < argc) a.genieLab = argv[++i];
        else if (s == L"--only" && i + 1 < argc) a.selfTestOnly = argv[++i];
        else if (s == L"--appearance" && i + 1 < argc) a.appearance = argv[++i];
        else if (s == L"--no-user") a.noUser = true;
        else if (s == L"--lang" && i + 1 < argc) a.lang = argv[++i];
        else if (s == L"--accent" && i + 1 < argc) a.accent = argv[++i];
        else if (s == L"--icon-style" && i + 1 < argc) a.iconStyle = argv[++i];
        else if (s == L"--backdrop" && i + 1 < argc) a.backdrop = argv[++i];
        else if (s == L"--specimen" && i + 1 < argc) a.specimen = argv[++i];
        else if (s == L"--autostart" && i + 1 < argc) a.autostart = argv[++i];
        else if (s == L"--elevated-helper" && i + 1 < argc) a.elevatedHelper = argv[++i];
        else if (s == L"--desktop-probe" && i + 1 < argc) a.desktopProbe = argv[++i];
        else if (s == L"--desktop-menu" && i + 1 < argc) a.desktopMenu = argv[++i];
        else if (s == L"--open-island") a.openIsland = (i + 1 < argc && argv[i + 1][0] != L'-') ? argv[++i] : L"compact";
        else if (s == L"--island-art" && i + 1 < argc) a.islandArt = argv[++i];
        else if (s == L"--island-hover" && i + 1 < argc) a.islandHover = argv[++i];
        else if (s == L"--island-demo") {
            a.islandDemo = true;
            a.openIsland = (i + 1 < argc && argv[i + 1][0] != L'-') ? argv[++i] : L"tabs";
        } else if (s == L"--demo-seconds" && i + 1 < argc) a.demoSeconds = _wtoi(argv[++i]);
        else if (s == L"--open-cc") a.openCc = (i + 1 < argc && argv[i + 1][0] != L'-') ? argv[++i] : L"grid";
        else if (s == L"--open-switcher") a.openSwitcher = (i + 1 < argc && argv[i + 1][0] != L'-') ? argv[++i] : L"*";
        else if (s == L"--grab-screen" && i + 1 < argc) a.grabScreen = argv[++i];
        else if (s == L"--live-key" && i + 1 < argc) {
            a.liveKey = argv[++i];
            while (i + 1 < argc && (wcscmp(argv[i + 1], L"ctrl") == 0 || wcscmp(argv[i + 1], L"shift") == 0)) {
                if (wcscmp(argv[++i], L"ctrl") == 0) a.liveCtrl = true;
                else a.liveShift = true;
            }
        }
        else if (s == L"--live-type" && i + 1 < argc) a.liveType = argv[++i];
        else if (s == L"--screenshot") {
            a.screenshot = 0;
            if (i + 1 < argc && iswdigit(argv[i + 1][0])) a.screenshot = _wtoi(argv[++i]);
            else if (i + 1 < argc && wcscmp(argv[i + 1], L"cancel") == 0) a.screenshot = 3, ++i;
        }
        else if (s == L"--test-tray-app" && i + 1 < argc) a.testTrayApp = argv[++i];
        else if (s == L"--test-toast-app" && i + 1 < argc) a.testToastApp = argv[++i];
        else if (s == L"--reply-check" && i + 1 < argc) a.replyCheck = argv[++i];
        else if (s == L"--test-window" && i + 4 < argc) {
            a.testWindow = {argv[i + 1], argv[i + 2], argv[i + 3], argv[i + 4]};
            i += 4;
            if (i + 1 < argc && std::wstring(argv[i + 1]) == L"fullmax") a.testWindow.push_back(argv[++i]);
        }
        else if (s == L"--display-position" && i + 3 < argc) a.displayPosition = {argv[i + 1], argv[i + 2], argv[i + 3]}, i += 3;
        else if (s == L"--app" && i + 1 < argc) a.app = argv[++i];
        else if (s == L"--path" && i + 1 < argc) a.finderPath = argv[++i];
        else if (s == L"--instance") {
            if (i + 1 < argc) a.finderInstance = argv[++i];
            if (!finder::validInstance(a.finderInstance)) a.badFinderArgs = true;
        }
        else if (s == L"--finder-quit") a.finderQuit = true;
        else if (s == L"--setup") a.setup = true;
        else if (s == L"--pane" && i + 1 < argc) a.pane = argv[++i];
        else if (s == L"--row" && i + 1 < argc) a.row = argv[++i];
        else if (s == L"--at" && i + 1 < argc) a.at = argv[++i];
        else if (s == L"--scroll" && i + 1 < argc) a.scroll = (float)_wtof(argv[++i]);
        else if (s == L"--side-scroll" && i + 1 < argc) a.sideScroll = (float)_wtof(argv[++i]);
        else if (s == L"--hold" && i + 1 < argc) a.hold = argv[++i];
        else if (s == L"--click" && i + 1 < argc) a.click = argv[++i];
        else if (s == L"--inactive") a.inactive = true;
        else if (s == L"--dump-pages" && i + 1 < argc) a.dumpPages = argv[++i];
        else if (s == L"--ui-scale" && i + 1 < argc) a.uiScale = (float)_wtof(argv[++i]);
        else if (s == L"--verify-writes" && i + 1 < argc) a.verifyWrites = argv[++i];
        else if (s == L"--click-all" && i + 1 < argc) a.clickAll = argv[++i];
        else if (s == L"--bench" && i + 1 < argc) a.bench = argv[++i];
        else if (s == L"--mac-icons-script" && i + 1 < argc) a.macIconsScript = argv[++i];
        else if (s == L"--import-mac-icons" && i + 1 < argc) {
            a.importMacIcons = argv[++i];
            if (i + 1 < argc && argv[i + 1][0] != L'-') a.importMacIconsTo = argv[++i];
        }
        else if (s == L"--appstore-check" && i + 1 < argc) a.appStoreCheck = argv[++i];
        else if (s == L"--notice-check" && i + 1 < argc) a.noticeCheck = argv[++i];
        else if (s == L"--launch-check" && i + 2 < argc) {
            a.launchCheck = argv[++i];
            a.launchCheckTarget = argv[++i];
        }
        else if (s == L"--text-check" && i + 2 < argc) {
            a.textCheck = argv[++i];
            a.textCheckImage = argv[++i];
        }
        else if (s == L"--translate") a.textCheckTranslate = true;
        else if (s == L"--search-check" && i + 1 < argc) {
            a.searchCheck = argv[++i];
            while (i + 1 < argc && std::wstring(argv[i + 1]).rfind(L"--", 0) != 0) a.searchQueries.push_back(argv[++i]);
        }
        else if (s == L"--menu-check") {
            while (i + 1 < argc && std::wstring(argv[i + 1]).rfind(L"--", 0) != 0) a.menuCheck.push_back(argv[++i]);
        }
        else if (s == L"--elevated") {
            for (++i; i < argc; ++i) a.elevated.push_back(argv[i]);
        }
        else if (s == L"--video-frames") {
            for (++i; i < argc; ++i) a.videoFrames.push_back(argv[i]);
        }
    }
    LocalFree(argv);
    if (a.configDir.empty()) a.configDir = exeDir() + L"\\config";
    return a;
}

std::wstring quote(const std::wstring& s) { return L"\"" + s + L"\""; }

// Чьё падение пишем: оболочка (crash-log.txt, возвращает панель задач) или «Системные настройки» (settings-crash-log.txt)
const wchar_t* g_crashPrefix = L"";

LONG WINAPI crashFilter(EXCEPTION_POINTERS* ep) {
    // Последний шанс вернуть панель задач; watchdog сделает то же самое ещё раз. Настройки панель задач не трогают
    if (!*g_crashPrefix) {
        Taskbar::restoreFromDisk();
        winanim::restoreFromDisk(); // анимация сворачивания, выключенная для окна администратора
    }
    // Что случилось — в отдельный файл (log.txt перезапишет перезапущенный экземпляр) и дамп для отладчика
    if (ep && ep->ExceptionRecord) {
        const auto* r = ep->ExceptionRecord;
        HMODULE mod = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)r->ExceptionAddress, &mod);
        wchar_t modName[MAX_PATH] = {};
        if (mod) GetModuleFileNameW(mod, modName, MAX_PATH);
        const uintptr_t rva = mod ? (uintptr_t)r->ExceptionAddress - (uintptr_t)mod : (uintptr_t)r->ExceptionAddress;
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t line[1024];
        const wchar_t* base = mod ? wcsrchr(modName, L'\\') : nullptr;
        swprintf_s(line, L"[%04u-%02u-%02u %02u:%02u:%02u] exception 0x%08lx at %ls+0x%llx (thread %lu)\r\n", st.wYear, st.wMonth,
                   st.wDay, st.wHour, st.wMinute, st.wSecond, r->ExceptionCode, base ? base + 1 : L"?", (unsigned long long)rva,
                   GetCurrentThreadId());
        if (HANDLE f = CreateFileW((appDataDir() + L"\\" + g_crashPrefix + L"crash-log.txt").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                   OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            f != INVALID_HANDLE_VALUE) {
            std::string u8 = narrow(line);
            DWORD written = 0;
            WriteFile(f, u8.data(), (DWORD)u8.size(), &written, nullptr);
            CloseHandle(f);
        }
        if (HANDLE d = CreateFileW((appDataDir() + L"\\" + g_crashPrefix + L"crash.dmp").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            d != INVALID_HANDLE_VALUE) {
            MINIDUMP_EXCEPTION_INFORMATION mei{GetCurrentThreadId(), ep, FALSE};
            MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), d, MiniDumpWithIndirectlyReferencedMemory, &mei, nullptr, nullptr);
            CloseHandle(d);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// [M] std::terminate (исключение из noexcept, поток без join) и abort() завершают процесс «быстрым отказом»
// (0xC0000409) мимо фильтра падений — ни дампа, ни строки в crash-log.txt, ни возврата панели задач (лаборатория «Джинна»,
// 24.10.2026). abort() сначала поднимает SIGABRT — превращаем его в обычное исключение: фильтр запишет, где это было
constexpr DWORD kAbortException = 0xE0000AB0;
void onAbortSignal(int) { RaiseException(kAbortException, EXCEPTION_NONCONTINUABLE, 0, nullptr); }

void installCrashHandlers() {
    SetUnhandledExceptionFilter(crashFilter);
    signal(SIGABRT, onAbortSignal);
    // CRT у нас своя (статическая), а системные библиотеки (WinRT, захват окон) — с общей ucrtbase.dll: её abort() —
    // тоже к нам
    if (HMODULE ucrt = LoadLibraryExW(L"ucrtbase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        using SignalFn = _crt_signal_t(__cdecl*)(int, _crt_signal_t);
        if (auto shared = reinterpret_cast<SignalFn>(GetProcAddress(ucrt, "signal"))) shared(SIGABRT, onAbortSignal);
    }
}

// Код выхода рабочего процесса, который watchdog завершил из-за зависания
constexpr DWORD kExitHung = 0xCFFFFFFEu;

// Окно рабочего процесса (TahoeShell.App) — по нему проверяем, отвечает ли он
HWND findChildWindow(DWORD pid) {
    HWND w = nullptr;
    while ((w = FindWindowExW(nullptr, w, L"TahoeShell.App", nullptr)) != nullptr) {
        DWORD owner = 0;
        GetWindowThreadProcessId(w, &owner);
        if (owner == pid) return w;
    }
    return nullptr;
}

// Ждём выхода рабочего процесса. Если он перестал отвечать (поток окон не берёт сообщения) дольше
// kHangMs — пишем отчёт (стеки потоков, дамп) и завершаем его: watchdog перезапустит, а панели не
// останутся замёрзшими. quitHung — завис, уже начав выход по просьбе пользователя (отметка quitMarkName из
// App::shutdown): такой не перезапускать
DWORD waitChild(const PROCESS_INFORMATION& pi, bool& quitHung) {
    quitHung = false;
    constexpr ULONGLONG kHangMs = 8000;
    bool responded = false; // пока процесс запускается, окна ещё нет — это не зависание
    ULONGLONG hungSince = 0;
    int misses = 0;
    for (;;) {
        if (WaitForSingleObject(pi.hProcess, 1000) == WAIT_OBJECT_0) break;
        HWND w = findChildWindow(pi.dwProcessId);
        if (!w) continue;
        DWORD_PTR res = 0;
        if (SendMessageTimeoutW(w, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 2500, &res)) {
            responded = true;
            misses = 0;
            continue;
        }
        if (!responded) continue;
        const ULONGLONG now = GetTickCount64();
        if (misses++ == 0) hungSince = now;
        // Несколько промахов подряд и время: сон компьютера между проверками зависанием не считается
        if (misses >= 3 && now - hungSince >= kHangMs) {
            // Отметку смотрим, пока процесс жив: с его завершением событие исчезает
            if (HANDLE mark = OpenEventW(SYNCHRONIZE, FALSE, quitMarkName(pi.dwProcessId).c_str())) {
                quitHung = true;
                CloseHandle(mark);
            }
            TLOG("watchdog: child not responding for %llu ms%s - writing hang report and %s", now - hungSince,
                 quitHung ? " while quitting" : "", quitHung ? "ending it (no restart)" : "restarting");
            writeHangReport(pi.hProcess, pi.dwProcessId, appDataDir() + L"\\hang-log.txt", appDataDir() + L"\\hang.dmp");
            TerminateProcess(pi.hProcess, kExitHung);
            WaitForSingleObject(pi.hProcess, 5000);
            break;
        }
    }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    return code;
}

int runWatchdog(const Args& args) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\TahoeShell.Watchdog");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0; // уже запущен
    }
    logInit(appDataDir() + L"\\watchdog-log.txt");
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
    std::wstring cmd = quote(exe) + L" --child --config " + quote(args.configDir);
    if (!args.shaderDir.empty()) cmd += L" --shaders " + quote(args.shaderDir);
    if (!args.snapshot.empty()) cmd += L" --snapshot " + quote(args.snapshot);
    if (args.hover >= 0) cmd += L" --hover " + std::to_wstring(args.hover);
    if (args.openMenu >= 0) cmd += L" --open-menu " + std::to_wstring(args.openMenu);
    if (args.exitAfter) cmd += L" --exit-after";

    std::vector<ULONGLONG> crashes;
    for (;;) {
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        std::wstring line = cmd;
        if (!CreateProcessW(exe, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            TLOG("watchdog: cannot start child (%lu)", GetLastError());
            break;
        }
        CloseHandle(pi.hThread);
        bool quitHung = false;
        const DWORD code = waitChild(pi, quitHung);
        CloseHandle(pi.hProcess);
        if (code == 0) break; // обычный выход
        if (code == kExitRestart) {
            // «Перезапустить»: панель задач рабочий процесс вернул сам, это не падение
            TLOG("watchdog: restart requested");
            continue;
        }
        TLOG("watchdog: child exited with 0x%08lx%s", code,
             code == kExitHung ? " (hung, see hang-log.txt)" : code == kExitDeviceLost ? " (GPU device lost, restarting)" : "");
        // Только если рабочий процесс не вернул панель сам (упал, завершён, завис). Вернул — состояния на диске уже нет,
        // и повторный возврат «по умолчанию» выключал пользователю автоскрытие панели задач (выход после потери устройства)
        if (Taskbar::needsRestore()) Taskbar::restoreFromDisk();
        winanim::restoreFromDisk(); // анимация сворачивания Windows, если рабочий процесс выключил её и не вернул
        sysover::restoreAll();      // баннеры уведомлений Windows (перезапущенный экземпляр выключит их снова)
        // Журнал упавшего экземпляра — рядом: перезапущенный начнёт log.txt заново
        CopyFileW((appDataDir() + L"\\log.txt").c_str(), (appDataDir() + L"\\log-crash.txt").c_str(), FALSE);
        // Перезапускаем только после настоящего падения (код исключения), не после «Снять задачу». И не после зависания при
        // выходе, который просил пользователь («Выйти»): панель задач и остальное выше уже возвращены — оболочку закрывали
        if (code < 0xC0000000u) break;
        if (quitHung) {
            TLOG("watchdog: child hung while quitting - not restarting");
            break;
        }
        ULONGLONG now = GetTickCount64();
        crashes.push_back(now);
        crashes.erase(std::remove_if(crashes.begin(), crashes.end(), [&](ULONGLONG t) { return now - t > 60000; }), crashes.end());
        if (crashes.size() >= 3) {
            // Язык сообщения — из настроек TahoeShell (сторож их иначе не читает)
            Config langCfg;
            langCfg.load(args.configDir);
            MessageBoxW(nullptr,
                        lang::tr(L"TahoeShell несколько раз завершился с ошибкой и остановлен.\n"
                                 L"Панель задач Windows возвращена. Подробности — в %LOCALAPPDATA%\\TahoeShell\\log-crash.txt")
                            .c_str(),
                        L"TahoeShell", MB_ICONWARNING);
            break;
        }
    }
    CloseHandle(mutex);
    return 0;
}

// [M] Второй ПК пользователя: при программе во весь экран Dock «работает в 30 кадров, дёргано, пока на него не нажмёшь».
// Оболочка там — фоновая программа: Windows 11 урезает фоновым процессам скорость (EcoQoS — «эффективность»: медленные
// ядра, пониженная частота, редкие таймеры), а потоки программы на переднем плане получают больше процессорного времени.
// Щелчок по Dock делал оболочку активной — и всё снова шло плавно. Оболочка видна всегда, как панель задач Windows: от
// урезания отказываемся явно, поток интерфейса (рисует Dock и строку меню) — выше обычных потоков программ. В простое
// он спит (MsgWait), так что чужим программам это ничего не стоит
void keepResponsive() {
    PROCESS_POWER_THROTTLING_STATE pt{};
    pt.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    pt.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    pt.StateMask = 0; // не урезать
    const BOOL process = SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pt, sizeof(pt));
    THREAD_POWER_THROTTLING_STATE tt{};
    tt.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    tt.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    tt.StateMask = 0;
    SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &tt, sizeof(tt));
    const BOOL priority = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    TLOG("app: power throttling off %d, UI thread priority highest %d", process ? 1 : 0, priority ? 1 : 0);
}

} // namespace

// Действие «Системных настроек», которому нужны права администратора: процесс запущен через «runas» (UAC) только
// ради него — как замок на панели Mac. Код выхода 0 — сделано
int runElevatedAction(const std::vector<std::wstring>& a) {
    auto setDword = [](HKEY root, const wchar_t* path, const wchar_t* name, DWORD v) {
        HKEY k = nullptr;
        if (RegCreateKeyExW(root, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
        const bool ok = RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&v, sizeof(v)) == ERROR_SUCCESS;
        RegCloseKey(k);
        return ok;
    };
    auto run = [](std::wstring cmd) {
        STARTUPINFOW si{sizeof(si)};
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
        WaitForSingleObject(pi.hProcess, 20000);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return code == 0;
    };
    if (a.empty()) return 2;
    const std::wstring& what = a[0];
    const bool on = a.size() > 1 && a.back() == L"on";
    if (what == L"timesync") return run(L"w32tm.exe /resync /force") ? 0 : 1;
    // «Устанавливать дату и время автоматически» (как «Параметры» Windows: тип синхронизации службы времени)
    if (what == L"autotime") {
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\W32Time\\Parameters", 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return 1;
        const wchar_t* type = on ? L"NTP" : L"NoSync";
        const bool ok = RegSetValueExW(k, L"Type", 0, REG_SZ, (const BYTE*)type, (DWORD)((wcslen(type) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        RegCloseKey(k);
        run(L"w32tm.exe /config /update");
        if (on) run(L"w32tm.exe /resync /nowait");
        return ok ? 0 : 1;
    }
    // «Автоматически устанавливать часовой пояс» — служба tzautoupdate: 3 — вручную (работает), 4 — отключена
    if (what == L"autotz") return setDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\tzautoupdate", L"Start", on ? 3 : 4) ? 0 : 1;
    if (what == L"rdp")
        return setDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server", L"fDenyTSConnections", on ? 0 : 1) ? 0 : 1;
    // Проводной адаптер (Пункт управления → Ethernet): имя подключения — шестнадцатеричной строкой UTF-16
    if (what == L"ethernet" && a.size() >= 3) {
        std::wstring alias;
        for (size_t i = 0; i + 4 <= a[1].size(); i += 4) alias.push_back((wchar_t)std::wcstoul(a[1].substr(i, 4).c_str(), nullptr, 16));
        // Имя адаптера уходит в командную строку netsh в кавычках: кавычка или перевод строки в нём добавили бы свои аргументы
        if (alias.empty() || alias.find_first_of(L"\"\r\n") != std::wstring::npos) return 2;
        return run(L"netsh.exe interface set interface name=\"" + alias + L"\" admin=" + (on ? L"enabled" : L"disabled")) ? 0 : 1;
    }
    if (what == L"startupsound")
        return setDword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Authentication\\LogonUI\\BootAnimation",
                        L"DisableStartupSound", on ? 0 : 1)
                   ? 0
                   : 1;
    // «Объекты входа»: включить/выключить общую (для всех пользователей) программу автозагрузки — как «Диспетчер задач»:
    // 02 — включено, 03 + время — выключено. Имя — шестнадцатеричной строкой (UTF-16)
    if (what == L"loginapprove" && a.size() >= 4) {
        std::wstring name;
        for (size_t i = 0; i + 4 <= a[2].size(); i += 4) name.push_back((wchar_t)std::wcstoul(a[2].substr(i, 4).c_str(), nullptr, 16));
        const std::wstring key = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\") +
                                 (a[1] == L"run32" ? L"Run32" : L"Run");
        uint8_t v[12] = {};
        v[0] = on ? 2 : 3;
        if (!on) {
            FILETIME ft;
            GetSystemTimeAsFileTime(&ft);
            memcpy(v + 4, &ft, 8);
        }
        HKEY k = nullptr;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return 1;
        const bool ok = RegSetValueExW(k, name.c_str(), 0, REG_BINARY, v, sizeof(v)) == ERROR_SUCCESS;
        RegCloseKey(k);
        return ok ? 0 : 1;
    }
    // «Экран блокировки»: политики входа Windows (HKLM …\Policies\System) — список пользователей или поля имени и пароля,
    // кнопки выключения на экране входа, сообщение перед входом (заголовок и текст — шестнадцатеричной строкой UTF-16)
    if (what == L"loginpolicy" && a.size() >= 3) {
        const wchar_t* key = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System";
        if (a[1] == L"namefields") return setDword(HKEY_LOCAL_MACHINE, key, L"dontdisplaylastusername", on ? 1 : 0) ? 0 : 1;
        if (a[1] == L"shutdown") return setDword(HKEY_LOCAL_MACHINE, key, L"shutdownwithoutlogon", on ? 1 : 0) ? 0 : 1;
        // «Показывать сведения о пользователе, если сеанс заблокирован»: 3 — не показывать; включение — как по умолчанию
        // у Windows (значения нет)
        if (a[1] == L"lockeduser") {
            if (!on) return setDword(HKEY_LOCAL_MACHINE, key, L"DontDisplayLockedUserId", 3) ? 0 : 1;
            const LSTATUS s = RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, key, L"DontDisplayLockedUserId");
            return s == ERROR_SUCCESS || s == ERROR_FILE_NOT_FOUND ? 0 : 1;
        }
        return 2;
    }
    if (what == L"legalnotice" && a.size() >= 2) {
        auto unhex = [](const std::wstring& h) {
            std::wstring s;
            for (size_t i = 0; i + 4 <= h.size(); i += 4) s.push_back((wchar_t)std::wcstoul(h.substr(i, 4).c_str(), nullptr, 16));
            return s;
        };
        const std::wstring caption = a[1] == L"off" ? L"" : unhex(a[1]), text = a[1] == L"off" || a.size() < 3 ? L"" : unhex(a[2]);
        HKEY k = nullptr;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", 0, nullptr, 0,
                            KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS)
            return 1;
        bool ok = RegSetValueExW(k, L"legalnoticecaption", 0, REG_SZ, (const BYTE*)caption.c_str(), (DWORD)((caption.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        ok &= RegSetValueExW(k, L"legalnoticetext", 0, REG_SZ, (const BYTE*)text.c_str(), (DWORD)((text.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        RegCloseKey(k);
        return ok ? 0 : 1;
    }
    // «Мышь → Естественная прокрутка»: направление колеса у всех мышей (FlipFlopWheel и FlipFlopHScroll в параметрах
    // каждого HID-устройства — их читает драйвер мыши при запуске), затем мыши перезапускаются, чтобы не переподключать
    if (what == L"naturalscroll") {
        bool ok = false;
        HKEY hid = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum\\HID", 0, KEY_READ, &hid) == ERROR_SUCCESS) {
            wchar_t dev[256], inst[256];
            for (DWORD i = 0;; ++i) {
                DWORD n = (DWORD)std::size(dev);
                if (RegEnumKeyExW(hid, i, dev, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                HKEY dk = nullptr;
                if (RegOpenKeyExW(hid, dev, 0, KEY_READ, &dk) != ERROR_SUCCESS) continue;
                for (DWORD j = 0;; ++j) {
                    DWORD m = (DWORD)std::size(inst);
                    if (RegEnumKeyExW(dk, j, inst, &m, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                    const std::wstring params = std::wstring(L"SYSTEM\\CurrentControlSet\\Enum\\HID\\") + dev + L"\\" + inst + L"\\Device Parameters";
                    HKEY pk = nullptr;
                    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, params.c_str(), 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &pk) != ERROR_SUCCESS) continue;
                    if (RegQueryValueExW(pk, L"FlipFlopWheel", nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) { // только мыши с колесом
                        const DWORD v = on ? 1 : 0;
                        ok |= RegSetValueExW(pk, L"FlipFlopWheel", 0, REG_DWORD, (const BYTE*)&v, sizeof(v)) == ERROR_SUCCESS;
                        RegSetValueExW(pk, L"FlipFlopHScroll", 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
                    }
                    RegCloseKey(pk);
                }
                RegCloseKey(dk);
            }
            RegCloseKey(hid);
        }
        // Перезапуск подключённых мышей (как «Отключить/Включить» в Диспетчере устройств, но одним «изменением свойств»)
        HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_MOUSE, nullptr, nullptr, DIGCF_PRESENT);
        if (set != INVALID_HANDLE_VALUE) {
            SP_DEVINFO_DATA d{sizeof(d)};
            for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &d); ++i) {
                SP_PROPCHANGE_PARAMS pc{};
                pc.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
                pc.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
                pc.StateChange = DICS_PROPCHANGE;
                pc.Scope = DICS_FLAG_GLOBAL;
                if (SetupDiSetClassInstallParamsW(set, &d, &pc.ClassInstallHeader, sizeof(pc))) SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, &d);
            }
            SetupDiDestroyDeviceInfoList(set);
        }
        return ok ? 0 : 1;
    }
    if (what == L"firewall" && a.size() >= 3) {
        const std::wstring profile = a[1] == L"domain" ? L"domainprofile" : a[1] == L"private" ? L"privateprofile" : L"publicprofile";
        return run(L"netsh.exe advfirewall set " + profile + L" state " + (on ? L"on" : L"off")) ? 0 : 1;
    }
    return 2;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    Args args = parseArgs();
    if (!args.elevated.empty()) return runElevatedAction(args.elevated);
    if (args.restoreTaskbar) {
        Taskbar::restoreFromDisk();
        winanim::restoreFromDisk();
        sysover::restoreAll(); // и всё, что «Остров» менял в Windows
        return 0;
    }
    if (!args.videoFrames.empty()) {
        // Кадры видео для покадрового разбора анимаций (src/app/VideoFrames.cpp)
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        int code = runVideoFrames(args.videoFrames);
        CoUninitialize();
        return code;
    }
    if (!args.desktopProbe.empty()) return desk::runProbe(args.desktopProbe);
    if (args.badFinderArgs) return 2;
    if (args.finderQuit) return finder::quitFinder(args.finderInstance, 10000);
    if (args.app == L"finder") {
        g_crashPrefix = L"finder-";
        installCrashHandlers();
        finder::Options o;
        o.configDir = args.configDir;
        o.shaderDir = args.shaderDir;
        o.path = args.finderPath;
        o.instance = args.finderInstance;
        o.appearance=args.appearance;
        o.lang=args.lang;
        o.uiScale=args.uiScale;
        if (!args.selfTest.empty() || !args.snapshot.empty() || !args.bench.empty()) return 2;
        return finder::run(o);
    }
    if (args.app == L"settings") {
        // «Системные настройки» — свой процесс того же exe: своё окно и значок в Dock, падение не роняет оболочку
        g_crashPrefix = L"settings-";
        installCrashHandlers();
        prefs::LaunchOptions o;
        o.configDir = args.configDir;
        o.shaderDir = args.shaderDir;
        o.pane = args.pane;
        o.row = args.row;
        o.snapshot = args.snapshot;
        o.snapshotDelay = args.snapshotDelay;
        o.backdrop = args.backdrop;
        o.appearance = args.appearance;
        o.lang = args.lang;
        o.accent = args.accent;
        o.iconStyle = args.iconStyle;
        o.selfTest = args.selfTest;
        o.exitAfter = args.exitAfter;
        o.at = args.at;
        o.scroll = args.scroll;
        o.sideScroll = args.sideScroll;
        o.hold = args.hold;
        o.click = args.click;
        o.inactive = args.inactive;
        o.dumpPages = args.dumpPages;
        o.uiScale = args.uiScale;
        o.verifyWrites = args.verifyWrites;
        o.clickAll = args.clickAll;
        o.bench = args.bench;
        return prefs::runSettingsApp(o);
    }
    if (args.app == L"setup") {
        // Ассистент первого запуска — свой процесс: сторож ждёт его и только потом запускает оболочку
        g_crashPrefix = L"setup-";
        installCrashHandlers();
        setup::Options o;
        o.configDir = args.configDir;
        o.shaderDir = args.shaderDir;
        o.snapshot = args.snapshot;
        o.page = args.pane;
        o.selfTest = args.selfTest;
        o.appearance = args.appearance;
        o.lang = args.lang;
        o.accent = args.accent;
        o.backdrop = args.backdrop;
        o.exitAfter = args.exitAfter;
        return setup::run(o);
    }
    // Снимок монитора как у «Ножниц» — с окнами DirectComposition (src/app/ScreenGrab.cpp)
    if (!args.grabScreen.empty()) return runScreenGrab(args.grabScreen);
    if (!args.liveKey.empty() || !args.liveType.empty()) {
        HWND h = FindWindowW(L"TahoeShell.App", nullptr);
        if (!h) return 1;
        // Клавиша: буква или цифра — она сама; esc, enter, delete, left, right, up, down — по имени
        UINT vk = 0;
        const std::wstring& k = args.liveKey;
        if (k == L"esc") vk = VK_ESCAPE;
        else if (k == L"enter") vk = VK_RETURN;
        else if (k == L"delete") vk = VK_DELETE;
        else if (k == L"backspace") vk = VK_BACK;
        else if (k == L"left") vk = VK_LEFT;
        else if (k == L"right") vk = VK_RIGHT;
        else if (k == L"up") vk = VK_UP;
        else if (k == L"down") vk = VK_DOWN;
        else if (k.size() == 1) vk = (UINT)towupper(k[0]);
        std::string json = "{\"cmd\":\"liveKey\",\"vk\":" + std::to_string(vk) + ",\"ctrl\":" + (args.liveCtrl ? "true" : "false") +
                           ",\"shift\":" + (args.liveShift ? "true" : "false") + ",\"text\":\"";
        for (wchar_t c : args.liveType) json += c < 128 && c != L'"' && c != L'\\' ? (char)c : '?';
        json += "\"}";
        COPYDATASTRUCT cd{0x54534853, (DWORD)json.size(), (PVOID)json.data()};
        DWORD_PTR res = 0;
        return SendMessageTimeoutW(h, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG, 3000, &res) && res ? 0 : 2;
    }
    if (args.screenshot >= 0) {
        // Снимок экрана в острове — как Win+Shift+S (0), Win+Shift+4 (1), Win+Shift+3 (2): проверка без клавиатуры
        // (подложенные нажатия хук оболочки не берёт)
        HWND h = FindWindowW(L"TahoeShell.App", nullptr);
        if (!h) return 1;
        const std::string json = "{\"cmd\":\"screenshot\",\"how\":" + std::to_string(std::clamp(args.screenshot, 0, 3)) + "}";
        COPYDATASTRUCT cd{0x54534853, (DWORD)json.size(), (PVOID)json.data()};
        DWORD_PTR res = 0;
        return SendMessageTimeoutW(h, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG, 3000, &res) && res ? 0 : 2;
    }
    if (!args.testTrayApp.empty()) return runTestTrayApp(args.testTrayApp);
    if (!args.testToastApp.empty()) return runTestToastApp(args.testToastApp);
    if (args.testWindow.size() >= 4)
        return runTestWindowApp(_wtoi(args.testWindow[0].c_str()), _wtoi(args.testWindow[1].c_str()), _wtoi(args.testWindow[2].c_str()),
                                _wtoi(args.testWindow[3].c_str()), args.testWindow.size() > 4);
    if (args.displayPosition.size() == 3) {
        logInit(appDataDir() + L"\\display-log.txt");
        return setDisplayPositions({{args.displayPosition[0], POINT{_wtoi(args.displayPosition[1].c_str()), _wtoi(args.displayPosition[2].c_str())}}}) ? 0 : 1;
    }
    if (!args.autostart.empty()) {
        // Включить/выключить запуск при входе той же командой, что и настройки
        wchar_t exe[MAX_PATH * 2];
        GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
        std::wstring cmd = quote(exe) + L" --config " + quote(args.configDir);
        if (!args.shaderDir.empty()) cmd += L" --shaders " + quote(args.shaderDir);
        logInit(appDataDir() + L"\\autostart-log.txt");
        return setAutostart(args.autostart == L"on", cmd) ? 0 : 1;
    }
    if (!args.elevatedHelper.empty()) {
        // Задание с наивысшими правами для помощника крючка (platform/MinimizeGate) — Windows спросит права администратора
        logInit(appDataDir() + L"\\autostart-log.txt");
        return MinimizeGate::installElevated(args.elevatedHelper == L"on") ? 0 : 1;
    }
    if (args.menuCheck.size() >= 2) {
        if (!args.lang.empty()) lang::force(narrow(args.lang));
        return runMenuCheck(args.configDir, args.menuCheck[0], args.menuCheck[1],
                            std::vector<std::wstring>(args.menuCheck.begin() + 2, args.menuCheck.end()));
    }
    if (!args.searchCheck.empty()) {
        // Выдача Spotlight на запросы — в файл: приложения, разделы настроек, действия, конвертер и файлы, с баллами
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        logInit(appDataDir() + L"\\search-check-log.txt");
        lang::configure(args.configDir, "ru");
        wchar_t exe[MAX_PATH * 2];
        GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
        setSettingsApp(exe, L"--app settings"); // как у оболочки: «Системные настройки» есть (ничего не запускается)
        SearchService search;
        search.start(nullptr);
        for (int i = 0; i < 400 && !search.appsReady(); ++i) Sleep(50);
        for (int i = 0; i < 100 && convert::ratesStale(); ++i) Sleep(50); // курсы валют, если их надо загрузить
        std::string out;
        for (const std::wstring& q : args.searchQueries) {
            const std::wstring alt = SearchService::otherLayout(q);
            out += "== " + narrow(q) + (alt.empty() ? "" : " (другая раскладка: " + narrow(alt) + ")") + "\n";
            auto results = search.quick(q);
            // Файлы — как в Spotlight: с поправкой вниз, вместе с остальным по баллам
            const uint64_t gen = search.requestFiles(q);
            for (int i = 0; i < 100 && !search.filesDone(gen); ++i) Sleep(20);
            for (SearchItem f : search.takeFiles(gen)) {
                f.score -= 8;
                results.push_back(std::move(f));
            }
            std::stable_sort(results.begin(), results.end(), [](const SearchItem& a, const SearchItem& b) { return a.score > b.score; });
            for (size_t k = 0; k < results.size() && k < 8; ++k) {
                char line[64];
                snprintf(line, sizeof(line), "  %6.1f  ", results[k].score);
                out += line + narrow(results[k].title) + "  [" + narrow(results[k].detail) + "]  " + narrow(results[k].target) +
                       (results[k].subtitle.empty() ? "" : "  · " + narrow(results[k].subtitle)) + "\n";
            }
            if (results.empty()) out += "  (ничего)\n";
        }
        search.stop();
        writeFileUtf8(args.searchCheck, out);
        CoUninitialize();
        return 0;
    }
    if (!args.textCheck.empty()) {
        // Текст и QR-коды картинки — как «Скопировать текст» снимка (Windows OCR), и перевод (сеть) — в файл
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        logInit(appDataDir() + L"\\text-check-log.txt");
        lang::configure(args.configDir, "ru");
        if (!args.lang.empty()) lang::force(narrow(args.lang));
        std::string out;
        ComPtr<IWICImagingFactory> wic;
        ComPtr<IWICBitmapDecoder> dec;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> conv;
        UINT w = 0, h = 0;
        std::vector<uint8_t> px;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
            SUCCEEDED(wic->CreateDecoderFromFilename(args.textCheckImage.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) &&
            SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
            SUCCEEDED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
            SUCCEEDED(conv->GetSize(&w, &h)) && w && h) {
            px.resize((size_t)w * h * 4);
            conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data());
        }
        if (px.empty()) {
            out = "картинка не прочитана\n";
        } else {
            const ULONGLONG t0 = GetTickCount64();
            const TextScan scan = recognizeTextNow(px.data(), w, h, 2.0f);
            out += "== текст (" + narrow(scan.language) + ", " + std::to_string(GetTickCount64() - t0) + " мс)\n";
            std::vector<std::wstring> lines;
            for (const TextLine& l : scan.lines) {
                out += "  " + narrow(l.text) + "\n";
                lines.push_back(l.text);
            }
            out += "== QR-коды\n";
            for (const QrCode& c : scan.codes) out += "  " + narrow(c.text) + "\n";
            if (args.textCheckTranslate) {
                const Translation t = translateLinesNow(lines);
                out += "== перевод " + narrow(t.from) + " -> " + narrow(t.to) + (t.ok ? "" : " — " + narrow(t.error)) + "\n";
                for (const std::wstring& l : t.lines) out += "  " + narrow(l) + "\n";
            }
        }
        writeFileUtf8(args.textCheck, out);
        CoUninitialize();
        return 0;
    }
    if (!args.replyCheck.empty()) {
        // Ответ из острова (NotificationService::replyNow) — своей программе-«мессенджеру» (--test-toast-app), не чатам:
        // её уведомление видно в списке, поле ответа найдено, активатор получил аргументы кнопки и текст
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        logInit(appDataDir() + L"\\reply-check-log.txt");
        std::string out;
        const std::wstring log = args.replyCheck + L".app.txt";
        DeleteFileW(log.c_str());
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --test-toast-app \"" + log + L"\"";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) out += "FAIL  the test app did not start\n";
        NotificationService notices;
        notices.start(nullptr, 0.5);
        Notice found, hero;
        for (int i = 0; i < 160 && !(found.id && hero.id); ++i) {
            Sleep(50);
            for (const Notice& n : notices.current())
                if (n.aumid == L"TahoeShell.ReplyTest") (n.title == L"Hero chat" ? hero : found) = n;
        }
        notices.stop();
        out += std::string(found.id ? "PASS" : "FAIL") + "  the test app's notification is in the list\n";
        // Картинки тоста: аватар (appLogoOverride) — фото отправителя, картинка в тексте и сверху (hero) — картинка сообщения
        out += std::string(found.photoSide && found.photoRound ? "PASS" : "FAIL") + "  the avatar (appLogoOverride) is the sender photo\n";
        out += std::string(found.pictureW == 320 && found.pictureH == 200 ? "PASS" : "FAIL") + "  the inline picture is read (" +
               std::to_string(found.pictureW) + "x" + std::to_string(found.pictureH) + ")\n";
        out += std::string(hero.pictureW == 360 && hero.pictureH == 180 && !hero.photoSide ? "PASS" : "FAIL") + "  the hero picture is read, not as a photo (" +
               std::to_string(hero.pictureW) + "x" + std::to_string(hero.pictureH) + ")\n";
        if (found.id) {
            out += std::string(found.title == L"Test chat" && found.body == L"Tester: Reply to me" ? "PASS" : "FAIL") +
                   "  title and \"Sender: text\" (" + narrow(found.title) + " / " + narrow(found.body) + ")\n";
            out += std::string(found.canReply && found.replyHint == L"Reply" ? "PASS" : "FAIL") + "  a reply field is found (hint \"" +
                   narrow(found.replyHint) + "\")\n";
            std::string why;
            const bool sent = NotificationService::replyNow(found.aumid, found.id, L"reply from the island", &why);
            out += std::string(sent ? "PASS" : "FAIL") + "  the reply is handed to the app's activator " + why + "\n";
            std::string got;
            for (int i = 0; i < 60 && got.find("input fastReply=") == std::string::npos; ++i) {
                Sleep(50);
                got = readFileUtf8(log);
            }
            out += std::string(got.find("args=action=reply&chat=42 input fastReply=reply from the island") != std::string::npos ? "PASS" : "FAIL") +
                   "  the app got the Send button's arguments and the text\n";
        }
        if (HWND w = FindWindowExW(HWND_MESSAGE, nullptr, L"TahoeShell.TestToastApp", nullptr)) PostMessageW(w, WM_CLOSE, 0, 0);
        if (pi.hProcess) {
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        }
        out += "app log:\n" + readFileUtf8(log);
        writeFileUtf8(args.replyCheck, out);
        CoUninitialize();
        return out.find("FAIL") == std::string::npos ? 0 : 1;
    }
    if (!args.launchCheck.empty()) {
        // Запуск программы, как щелчком по значку в Dock, со страховкой от сломанной фоновой копии — в журнал, что решено
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        logInit(args.launchCheck);
        TLOG("launch-check: %s", narrow(args.launchCheckTarget).c_str());
        const bool ok = launchAppNow(args.launchCheckTarget, {});
        TLOG("launch-check: done, %s", ok ? "launched" : "failed");
        CoUninitialize();
        return ok ? 0 : 1;
    }
    if (!args.noticeCheck.empty()) {
        // Уведомления Центра уведомлений и куда повело бы нажатие на каждое (без нажатия) — «Остров», docs/architecture.md
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        logInit(appDataDir() + L"\\notice-check-log.txt");
        NotificationService notices;
        notices.start(nullptr, 60);
        std::vector<Notice> list;
        for (int i = 0; i < 100 && list.empty(); ++i) {
            Sleep(50);
            list = notices.current();
        }
        notices.stop();
        std::string out = "уведомлений: " + std::to_string(list.size()) + "\n";
        for (const Notice& n : list) out += NotificationService::describe(n.id, n.aumid) + "\n";
        writeFileUtf8(args.noticeCheck, out);
        CoUninitialize();
        return 0;
    }
    if (!args.appStoreCheck.empty()) {
        // Поиск App Store на известных программах (не на списке этого ПК): верные находятся, чужие одноимённые — нет
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        logInit(args.appStoreCheck + L"\\appstore-check.txt");
        struct Case {
            macicons::WantedApp app;
            bool expect;
        };
        const Case cases[] = {{{L"Logic Pro", L"", L"", true}, true},                    // переименованная в Dock (FL Studio)
                              {{L"DaVinci Resolve", L"Resolve.exe", L"Blackmagic Design Pty. Ltd."}, true},
                              {{L"Copilot", L"", L"Microsoft"}, true},                    // Microsoft Copilot, не Copilot Money
                              {{L"Element", L"Element.exe", L"Waves Audio Ltd."}, false}, // синтезатор Waves, не мессенджер
                              {{L"WinRAR", L"WinRAR.exe", L"Alexander Roshal"}, false}};  // одноимённые архиваторы — чужие
        int bad = 0;
        for (const Case& t : cases) {
            std::wstring why;
            const std::wstring dir = appstore::fetch(t.app, args.appStoreCheck, &why);
            const bool ok = !dir.empty() == t.expect;
            bad += ok ? 0 : 1;
            TLOG("%s %s -> %s", ok ? "PASS" : "FAIL", narrow(t.app.name).c_str(), dir.empty() ? narrow(why).c_str() : narrow(dir).c_str());
        }
        CoUninitialize();
        return bad ? 1 : 0;
    }
    if (!args.macIconsScript.empty() || !args.importMacIcons.empty()) {
        // Значки программ этого ПК с их Mac-версий (platform/MacIcons): скрипт для Mac или приём архива с Mac
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        logInit(appDataDir() + L"\\macicons-log.txt");
        appleicons::load(args.configDir);
        int code = 0;
        if (!args.macIconsScript.empty()) {
            const auto apps = macicons::wantedApps(true);
            code = macicons::writeMacScript(args.configDir, apps, args.macIconsScript).empty() ? 1 : 0;
            TLOG("macicons: script with %zu apps -> %s", apps.size(), code ? "failed" : narrow(args.macIconsScript).c_str());
        } else {
            std::wstring error;
            const int n = macicons::importArchive(args.importMacIcons, &error, args.importMacIconsTo);
            if (n < 0) TLOG("macicons: import failed: %s", narrow(error).c_str());
            code = n < 0 ? 1 : 0;
            // Работающая оболочка перечитывает значки (как после кнопки в Настройках)
            if (HWND h = FindWindowW(L"TahoeShell.App", nullptr)) {
                const std::string json = "{\"cmd\":\"reload\"}";
                COPYDATASTRUCT cd{0x54534853, (DWORD)json.size(), (PVOID)json.data()};
                DWORD_PTR res = 0;
                SendMessageTimeoutW(h, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG, 3000, &res);
            }
        }
        CoUninitialize();
        return code;
    }
    if (!args.specimen.empty()) {
        // Образец дизайн-системы для сравнения с эталоном (src/app/Specimen.cpp)
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        int code = runSpecimen(args.configDir, args.specimen);
        CoUninitialize();
        return code;
    }
    if (!args.child) {
        // Первый запуск (ни личных настроек, ни отметки о пройденном ассистенте) или --setup: сначала ассистент. Закрыли его,
        // не дойдя до конца, — оболочка не запускается (на экране остаётся всё как было)
        const bool tool = !args.snapshot.empty() || !args.selfTest.empty();
        if (!tool && (args.setup || setup::needed()) && !setup::runAndWait(args.configDir, args.shaderDir)) return 0;
        return runWatchdog(args);
    }

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\TahoeShell.Child");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // Второй TahoeShell не запускается. Самопроверке, снимку, лаборатории — внятно, а не молча с кодом 0 и без журнала
        // (параллельные сессии Claude проверяют по очереди — tools/test-slot.ps1)
        const bool tool = !args.selfTest.empty() || !args.snapshot.empty() || !args.genieLab.empty();
        if (!args.selfTest.empty())
            writeFileUtf8(args.selfTest + L"\\selftest.log",
                          "TahoeShell уже запущен (оболочка пользователя или другая проверка) — самопроверка не начиналась. Очередь — "
                          "tools\\test-slot.ps1\n");
        return tool ? 5 : 0;
    }
    installCrashHandlers();
    logInit(appDataDir() + L"\\log.txt");
    keepResponsive();
    // OLE (а не только COM) — для перетаскивания файлов из Проводника на Dock
    if (FAILED(OleInitialize(nullptr))) return 3;
    AppOptions opts{args.configDir, args.shaderDir, args.snapshot, args.hover, args.openMenu, args.exitAfter, args.selfTest, args.appearance,
                    args.backdrop, args.desktopMenu, args.openCc, args.lang, args.accent, args.iconStyle, args.openSwitcher, args.genieLab,
                    args.selfTestOnly};
    opts.noUser = args.noUser;
    opts.openIsland = args.openIsland;
    opts.islandArt = args.islandArt;
    opts.islandHover = args.islandHover;
    opts.islandDemo = args.islandDemo;
    opts.demoSeconds = std::max(5, args.demoSeconds);
    int code = 0;
    {
        App app;
        code = app.run(opts);
    }
    OleUninitialize();
    CloseHandle(mutex);
    // «Перезапустить» без watchdog (рабочий процесс запущен напрямую): запускаем обычным способом — через watchdog
    if ((DWORD)code == kExitRestart) {
        if (HANDLE w = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\TahoeShell.Watchdog")) {
            CloseHandle(w);
        } else {
            wchar_t exe[MAX_PATH * 2];
            GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
            std::wstring line = quote(exe) + L" --config " + quote(args.configDir);
            if (!args.shaderDir.empty()) line += L" --shaders " + quote(args.shaderDir);
            STARTUPINFOW si{sizeof(si)};
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(exe, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
            return 0;
        }
    }
    return code;
}
