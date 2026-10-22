// Клавиатура, Мышь, Трекпад, Автозапуск (вместо «CD и DVD»), Принтеры и сканеры, Игровые контроллеры, Игры
// (вместо Game Center). На записях Mac этих панелей нет — строки по macOS Tahoe [≈], содержимое — настройки Windows
#include "core/Log.h"
#include "settings/PrefsBuild.h"
#include "settings/WinSettings.h"

#include <winspool.h>
#include <xinput.h>
#include <joystickapi.h>

namespace tahoe::prefs {

using namespace b;

namespace {

std::wstring layoutName(HKL hkl) {
    const LANGID lang = LOWORD((UINT_PTR)hkl);
    wchar_t name[128] = {};
    wchar_t locale[LOCALE_NAME_MAX_LENGTH] = {};
    LCIDToLocaleName(MAKELCID(lang, SORT_DEFAULT), locale, LOCALE_NAME_MAX_LENGTH, 0);
    GetLocaleInfoEx(locale, LOCALE_SLOCALIZEDLANGUAGENAME, name, 128);
    return name[0] ? name : locale;
}

struct Printer {
    std::wstring name;
    bool isDefault = false;
    DWORD status = 0;
    DWORD jobs = 0;
};

std::vector<Printer> printers() {
    std::vector<Printer> out;
    DWORD need = 0, count = 0;
    EnumPrintersW(PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS, nullptr, 2, nullptr, 0, &need, &count);
    if (!need) return out;
    std::vector<uint8_t> buf(need);
    if (!EnumPrintersW(PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS, nullptr, 2, buf.data(), need, &need, &count)) return out;
    wchar_t def[512] = {};
    DWORD dl = 512;
    GetDefaultPrinterW(def, &dl);
    auto* p = reinterpret_cast<PRINTER_INFO_2W*>(buf.data());
    for (DWORD i = 0; i < count; ++i) {
        Printer x;
        x.name = p[i].pPrinterName;
        x.isDefault = x.name == def;
        x.status = p[i].Status;
        x.jobs = p[i].cJobs;
        out.push_back(x);
    }
    return out;
}

} // namespace

void registerDevicePanes(Registry& r) {
    // ───────────── Клавиатура ─────────────
    r.page("keyboard", [](const Ctx& c) {
        Page p;
        p.title = L"Клавиатура";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:keyboard";
        // [≈] macOS: «Частота повтора» и «Задержка до повтора» — ползунки с подписями у краёв
        Row speed = slider("kb.repeat", L"Частота повтора клавиш", 0, 31, [] { return (double)win::spiUint(SPI_GETKEYBOARDSPEED); },
                           [](double v, bool final) {
                               if (final) win::setSpi(SPI_SETKEYBOARDSPEED, (UINT)std::lround(v));
                           });
        speed.step = 1;
        speed.minLabel = L"Выкл. медленно";
        speed.maxLabel = L"быстро";
        speed.wide = true;
        speed.ticks = 8;
        Row delay = slider("kb.delay", L"Задержка до начала повтора", 0, 3, [] { return 3.0 - win::spiUint(SPI_GETKEYBOARDDELAY); },
                           [](double v, bool final) {
                               if (final) win::setSpi(SPI_SETKEYBOARDDELAY, (UINT)(3 - std::lround(v)));
                           });
        delay.step = 1;
        delay.minLabel = L"долго";
        delay.maxLabel = L"коротко";
        delay.wide = true;
        delay.ticks = 4;
        p.groups.push_back(group({speed, delay}));
        // Источники ввода: раскладки Windows
        std::vector<Row> langs;
        HKL list[32];
        const int n = GetKeyboardLayoutList(32, list);
        for (int i = 0; i < n; ++i) {
            Row row = info("kb.layout." + std::to_string(i), layoutName(list[i]), L"");
            row.icon = icon("keyboard.fill", tint::gray, 0.58f);
            langs.push_back(row);
        }
        langs.push_back(button("kb.layouts.edit", L"", L"Изменить…", [c] { c.openWindows(L"ms-settings:keyboard"); }));
        p.groups.push_back(group(langs, L"Источники ввода"));
        const wchar_t* toggleKey = L"Keyboard Layout\\Toggle";
        p.groups.push_back(group({popup("kb.switch", L"Переключать раскладку",
                                        {opt("1", L"Alt + Shift"), opt("2", L"Ctrl + Shift"), opt("4", L"Ё (`)"), opt("3", L"Не назначено")},
                                        [toggleKey] {
                                            std::wstring v = win::regString(HKEY_CURRENT_USER, toggleKey, L"Hotkey", L"1");
                                            return narrow(v.empty() ? L"1" : v);
                                        },
                                        [toggleKey](const std::string& v) {
                                            win::setRegString(HKEY_CURRENT_USER, toggleKey, L"Hotkey", widen(v));
                                            win::setRegString(HKEY_CURRENT_USER, toggleKey, L"Language Hotkey", widen(v));
                                            win::setSpi(SPI_SETLANGTOGGLE, 0);
                                        })}));
        p.buttons.push_back(footer(L"Сочетания клавиш…", [c] { c.navigate("spotlight"); }));
        return p;
    });

    // ───────────── Мышь ─────────────
    r.page("mouse", [](const Ctx& c) {
        Page p;
        p.title = L"Мышь";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:mousetouchpad";
        Row speed = slider("mouse.speed", L"Скорость перемещения", 1, 20, [] { return (double)win::spiUint(SPI_GETMOUSESPEED, 10); },
                           [](double v, bool) { win::setSpi(SPI_SETMOUSESPEED, 0, (void*)(uintptr_t)std::lround(v)); });
        speed.step = 1;
        speed.minLabel = L"медленно";
        speed.maxLabel = L"быстро";
        speed.wide = true;
        speed.ticks = 10;
        Row dbl = slider("mouse.double", L"Скорость двойного нажатия", 0, 1,
                         [] { return 1.0 - std::clamp((GetDoubleClickTime() - 200.0) / 700.0, 0.0, 1.0); },
                         [](double v, bool final) {
                             if (!final) return;
                             const UINT ms = (UINT)std::lround(200 + (1.0 - v) * 700);
                             SetDoubleClickTime(ms);
                             win::setRegString(HKEY_CURRENT_USER, L"Control Panel\\Mouse", L"DoubleClickSpeed", std::to_wstring(ms));
                         });
        dbl.minLabel = L"медленно";
        dbl.maxLabel = L"быстро";
        dbl.wide = true;
        dbl.ticks = 8;
        Row wheel = slider("mouse.wheel", L"Скорость прокрутки", 1, 20, [] { return (double)win::spiUint(SPI_GETWHEELSCROLLLINES, 3); },
                           [](double v, bool final) {
                               if (final) win::setSpi(SPI_SETWHEELSCROLLLINES, (UINT)std::lround(v));
                           });
        wheel.step = 1;
        wheel.minLabel = L"медленно";
        wheel.maxLabel = L"быстро";
        wheel.wide = true;
        wheel.ticks = 8;
        p.groups.push_back(group({speed, dbl, wheel}));
        p.groups.push_back(group({
            popup("mouse.primary", L"Основная кнопка мыши", {opt("left", L"Левая"), opt("right", L"Правая")},
                  [] { return std::string(GetSystemMetrics(SM_SWAPBUTTON) ? "right" : "left"); },
                  [](const std::string& v) {
                      SwapMouseButton(v == "right");
                      win::setRegString(HKEY_CURRENT_USER, L"Control Panel\\Mouse", L"SwapMouseButtons", v == "right" ? L"1" : L"0");
                  }),
            toggle("mouse.precision", L"Повышенная точность указателя",
                   [] {
                       int acc[3] = {};
                       SystemParametersInfoW(SPI_GETMOUSE, 0, acc, 0);
                       return acc[2] != 0;
                   },
                   [](bool on) {
                       int acc[3] = {on ? 6 : 0, on ? 10 : 0, on ? 1 : 0};
                       win::setSpi(SPI_SETMOUSE, 0, acc);
                   },
                   L"Указатель ускоряется вместе с движением мыши."),
            toggle("mouse.inactive", L"Прокручивать неактивные окна при наведении",
                   [] { return win::regDword(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"MouseWheelRouting", 2) == 2; },
                   [](bool on) { win::setRegDword(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"MouseWheelRouting", on ? 2 : 0); }),
        }));
        p.buttons.push_back(footer(L"Указатели…", [c] { c.open(L"control.exe", L"main.cpl,,1"); }));
        return p;
    });

    // ───────────── Трекпад (только с сенсорной панелью) ─────────────
    r.page("trackpad", [](const Ctx& c) {
        Page p;
        p.title = L"Трекпад";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:devices-touchpad";
        const wchar_t* tp = L"Software\\Microsoft\\Windows\\CurrentVersion\\PrecisionTouchPad";
        p.groups.push_back(group({
            toggle("tp.tap", L"Касание для нажатия", [tp] { return win::regDword(HKEY_CURRENT_USER, tp, L"TapsEnabled", 1) != 0; },
                   [tp](bool on) { win::setRegDword(HKEY_CURRENT_USER, tp, L"TapsEnabled", on ? 1 : 0); }),
            toggle("tp.natural", L"Естественная прокрутка", [tp] { return win::regDword(HKEY_CURRENT_USER, tp, L"ScrollDirection", 0) != 0; },
                   [tp](bool on) { win::setRegDword(HKEY_CURRENT_USER, tp, L"ScrollDirection", on ? 1 : 0); },
                   L"Содержимое следует за движением пальцев."),
            toggle("tp.twoFinger", L"Правый клик двумя пальцами", [tp] { return win::regDword(HKEY_CURRENT_USER, tp, L"TwoFingerTapEnabled", 1) != 0; },
                   [tp](bool on) { win::setRegDword(HKEY_CURRENT_USER, tp, L"TwoFingerTapEnabled", on ? 1 : 0); }),
        }));
        p.buttons.push_back(footer(L"Жесты…", [c] { c.openWindows(L"ms-settings:devices-touchpad"); }));
        return p;
    });

    // ───────────── Автозапуск (вместо «CD и DVD») ─────────────
    r.page("autoplay", [](const Ctx& c) {
        Page p;
        p.title = L"Автозапуск";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:autoplay";
        const wchar_t* ap = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\AutoplayHandlers";
        const std::wstring chosen = std::wstring(ap) + L"\\UserChosenExecuteHandlers";
        std::vector<Option> actions{opt("MSTakeNoAction", L"Не выполнять никаких действий"), opt("MSOpenFolder", L"Открыть папку"),
                                   opt("MSPromptEachTime", L"Спрашивать каждый раз")};
        auto handler = [chosen](const wchar_t* event) {
            return [chosen, event] {
                const std::wstring v = win::regString(HKEY_CURRENT_USER, chosen.c_str(), event, L"MSPromptEachTime");
                return narrow(v);
            };
        };
        auto setHandler = [chosen](const wchar_t* event) {
            return [chosen, event](const std::string& v) { win::setRegString(HKEY_CURRENT_USER, chosen.c_str(), event, widen(v)); };
        };
        p.groups.push_back(group({toggle("ap.all", L"Автозапуск для всех носителей и устройств",
                                         [ap] { return win::regDword(HKEY_CURRENT_USER, ap, L"DisableAutoplay", 0) == 0; },
                                         [ap](bool on) { win::setRegDword(HKEY_CURRENT_USER, ap, L"DisableAutoplay", on ? 0 : 1); },
                                         L"Что делать, когда вставляют диск, флешку или карту памяти.")}));
        Row removable = popup("ap.removable", L"При вставке съёмного носителя", actions, handler(L"StorageOnArrival"), setHandler(L"StorageOnArrival"));
        removable.icon = icon("externaldrive.fill", tint::gray, 0.6f);
        Row card = popup("ap.card", L"При вставке карты памяти", actions, handler(L"CameraAlternate\\ShowPicturesOnArrival"),
                         setHandler(L"CameraAlternate\\ShowPicturesOnArrival"));
        card.icon = icon("sdcard.fill", tint::gray, 0.6f);
        Row disc = popup("ap.disc", L"При вставке DVD с видео", actions, handler(L"PlayDVDMovieOnArrival"), setHandler(L"PlayDVDMovieOnArrival"));
        disc.icon = icon("opticaldisc.fill", tint::gray, 0.6f);
        p.groups.push_back(group({removable, card, disc}));
        return p;
    });

    // ───────────── Принтеры и сканеры ─────────────
    r.page("printers", [](const Ctx& c) {
        Page p;
        p.title = L"Принтеры и сканеры";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:printers";
        std::vector<Row> rows;
        for (const Printer& pr : printers()) {
            Row row = nav("printer." + narrow(pr.name), pr.name, icon("printer.fill", tint::gray, 0.58f), {});
            row.subtitle = pr.isDefault ? L"По умолчанию" : (pr.jobs ? std::to_wstring(pr.jobs) + L" в очереди" : L"Готов");
            row.chevron = false;
            row.value = pr.isDefault ? L"" : L"";
            row.action = [c, name = pr.name] {
                c.alert(L"Принтер «" + name + L"»", L"",
                        {{L"Очередь печати…", [c, name] { c.open(L"rundll32.exe", L"printui.dll,PrintUIEntry /o /n \"" + name + L"\""); }},
                         {L"Сделать принтером по умолчанию", [c, name] {
                              SetDefaultPrinterW(name.c_str());
                              c.refresh();
                          }},
                         {L"Свойства…", [c, name] { c.open(L"rundll32.exe", L"printui.dll,PrintUIEntry /p /n \"" + name + L"\""); }},
                         {L"Готово", {}, true, true}});
            };
            rows.push_back(row);
        }
        if (rows.empty()) rows.push_back(text("printers.none", L"Нет принтеров."));
        p.groups.push_back(group(rows));
        p.groups.push_back(group({toggle("printers.auto", L"Принтер по умолчанию — последний использованный",
                                         [] {
                                             return win::regDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Windows",
                                                                  L"LegacyDefaultPrinterMode", 0) == 0;
                                         },
                                         [](bool on) {
                                             win::setRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Windows",
                                                              L"LegacyDefaultPrinterMode", on ? 0 : 1);
                                         })}));
        p.buttons.push_back(footer(L"Добавить принтер…", [c] { c.open(L"rundll32.exe", L"printui.dll,PrintUIEntry /il"); }));
        return p;
    });

    // ───────────── Игровые контроллеры ─────────────
    r.page("controllers", [](const Ctx& c) {
        Page p;
        p.title = L"Игровые контроллеры";
        p.toolbarTitleAlways = true;
        p.helpUri = L"https://support.microsoft.com/windows/game-controllers";
        std::vector<Row> rows;
        for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i) {
            XINPUT_STATE st{};
            if (XInputGetState(i, &st) != ERROR_SUCCESS) continue;
            XINPUT_BATTERY_INFORMATION bat{};
            std::wstring b = L"";
            if (XInputGetBatteryInformation(i, BATTERY_DEVTYPE_GAMEPAD, &bat) == ERROR_SUCCESS && bat.BatteryType != BATTERY_TYPE_WIRED &&
                bat.BatteryType != BATTERY_TYPE_DISCONNECTED)
                b = bat.BatteryLevel == BATTERY_LEVEL_FULL ? L"Заряд: полный" : bat.BatteryLevel == BATTERY_LEVEL_MEDIUM ? L"Заряд: средний" : L"Заряд: низкий";
            Row row = info("ctrl.x" + std::to_string(i), L"Геймпад Xbox " + std::to_wstring(i + 1), b.empty() ? L"Подключен" : b);
            row.icon = icon("gamecontroller.fill", tint::gray, 0.56f);
            rows.push_back(row);
        }
        const UINT joys = joyGetNumDevs();
        for (UINT i = 0; i < joys && i < 16; ++i) {
            JOYINFO ji{};
            if (joyGetPos(i, &ji) != JOYERR_NOERROR) continue;
            JOYCAPSW caps{};
            if (joyGetDevCapsW(i, &caps, sizeof(caps)) != JOYERR_NOERROR) continue;
            Row row = info("ctrl.j" + std::to_string(i), caps.szPname, L"Подключен");
            row.icon = icon("gamecontroller.fill", tint::gray, 0.56f);
            rows.push_back(row);
        }
        if (rows.empty()) rows.push_back(text("ctrl.none", L"Игровые контроллеры не подключены."));
        p.groups.push_back(group(rows));
        p.buttons.push_back(footer(L"Игровые устройства…", [c] { c.open(L"joy.cpl"); }));
        return p;
    });

    // ───────────── Игры (вместо Game Center) ─────────────
    r.page("games", [](const Ctx& c) {
        Page p;
        p.title = L"Игры";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:gaming-gamebar";
        const wchar_t* gb = L"Software\\Microsoft\\GameBar";
        const wchar_t* dvr = L"Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR";
        Row mode = toggle("games.mode", L"Игровой режим", [gb] { return win::regDword(HKEY_CURRENT_USER, gb, L"AutoGameModeEnabled", 1) != 0; },
                          [gb](bool on) { win::setRegDword(HKEY_CURRENT_USER, gb, L"AutoGameModeEnabled", on ? 1 : 0); },
                          L"Windows отдаёт игре больше ресурсов и откладывает обновления, пока вы играете.");
        mode.icon = icon("gamecontroller.fill", tint::green, 0.56f);
        p.groups.push_back(group({mode}));
        p.groups.push_back(group({
            toggle("games.bar", L"Открывать Game Bar кнопкой на геймпаде", [gb] { return win::regDword(HKEY_CURRENT_USER, gb, L"UseNexusForGameBarEnabled", 1) != 0; },
                   [gb](bool on) { win::setRegDword(HKEY_CURRENT_USER, gb, L"UseNexusForGameBarEnabled", on ? 1 : 0); }),
            toggle("games.capture", L"Снимки и запись игр", [dvr] { return win::regDword(HKEY_CURRENT_USER, dvr, L"AppCaptureEnabled", 1) != 0; },
                   [dvr](bool on) {
                       win::setRegDword(HKEY_CURRENT_USER, dvr, L"AppCaptureEnabled", on ? 1 : 0);
                       win::setRegDword(HKEY_CURRENT_USER, L"System\\GameConfigStore", L"GameDVR_Enabled", on ? 1 : 0);
                   }),
            toggle("games.background", L"Записывать то, что было", [dvr] { return win::regDword(HKEY_CURRENT_USER, dvr, L"HistoricalCaptureEnabled", 0) != 0; },
                   [dvr](bool on) { win::setRegDword(HKEY_CURRENT_USER, dvr, L"HistoricalCaptureEnabled", on ? 1 : 0); },
                   L"Последние минуты игры записываются в фоне — их можно сохранить сочетанием Win+Alt+G."),
        }, L"Xbox Game Bar"));
        p.buttons.push_back(footer(L"Папка снимков…", [c] { c.open(L"shell:My Video"); }));
        return p;
    });
}

} // namespace tahoe::prefs
