// Клавиатура, Мышь, Трекпад, Автозапуск (вместо «CD и DVD»), Принтеры и сканеры, Игровые контроллеры, Игры
// (вместо Game Center). На записях Mac этих панелей нет — строки по macOS Tahoe [≈], содержимое — настройки Windows
#include "core/Log.h"
#include "settings/AudioEndpoints.h"
#include "settings/PrefsBuild.h"
#include "core/Lang.h"
#include "settings/WinSettings.h"

#include <winspool.h>
#include <xinput.h>
#include <joystickapi.h>

namespace tahoe::prefs {

using namespace b;

namespace {

std::wstring layoutName(HKL hkl) {
    const LANGID lang = LOWORD((UINT_PTR)hkl);
    // [M] s8: названия раскладок — как у Mac на русском («США и Русская»), а не языком Windows («English and Russian»)
    static const std::pair<LANGID, const wchar_t*> kMac[] = {
        {LANGID(0x0409), L"США"}, {LANGID(0x0809), L"Британская"}, {LANGID(0x0419), L"Русская"}, {LANGID(0x0422), L"Украинская"}, {LANGID(0x0423), L"Белорусская"},
        {LANGID(0x043F), L"Казахская"}, {LANGID(0x0407), L"Немецкая"}, {LANGID(0x040C), L"Французская"}, {LANGID(0x0410), L"Итальянская"}, {LANGID(0x0C0A), L"Испанская"},
        {LANGID(0x040A), L"Испанская"}, {LANGID(0x0415), L"Польская"}, {LANGID(0x0405), L"Чешская"}, {LANGID(0x041F), L"Турецкая"}, {LANGID(0x0411), L"Японская"},
        {LANGID(0x0412), L"Корейская"}, {LANGID(0x0804), L"Китайская (упрощённая)"}, {LANGID(0x0404), L"Китайская (традиционная)"}, {LANGID(0x0437), L"Грузинская"},
        {LANGID(0x042B), L"Армянская"}, {LANGID(0x042C), L"Азербайджанская"}, {LANGID(0x0443), L"Узбекская"}};
    for (const auto& [id, mac] : kMac)
        if (id == lang) return mac;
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
    // ───────────── Клавиатура [M] s8 ─────────────
    r.page("keyboard", [](const Ctx& c) {
        Page p;
        p.title = L"Клавиатура";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:keyboard";
        // [M] s8: «Частота автоповтора клавиши» и «Задержка до начала автоповтора» — два ползунка рядом
        Row rep;
        rep.kind = Kind::SliderPair;
        rep.id = "kb.repeat";
        rep.title = L"Частота автоповтора клавиши";
        rep.minLabel = L"Выкл.  Медленно";
        rep.maxLabel = L"Быстро";
        rep.min = 0;
        rep.max = 31;
        rep.number = [] { return (double)win::spiUint(SPI_GETKEYBOARDSPEED); };
        rep.setNumber = [](double v, bool final) {
            if (final) win::setSpi(SPI_SETKEYBOARDSPEED, (UINT)std::lround(v));
        };
        rep.title2 = L"Задержка до начала автоповтора";
        rep.minLabel2 = L"Длинная";
        rep.maxLabel2 = L"Короткая";
        rep.min2 = 0;
        rep.max2 = 3;
        rep.number2 = [] { return 3.0 - win::spiUint(SPI_GETKEYBOARDDELAY); };
        rep.setNumber2 = [](double v, bool final) {
            if (final) win::setSpi(SPI_SETKEYBOARDDELAY, (UINT)(3 - std::lround(v)));
        };
        rep.keywords = {"повтор", "задержка", "автоповтор"};
        p.groups.push_back(group({rep}));
        // [M] s8: «Клавиатурная навигация» (Windows: подчёркивание клавиш доступа, Tab между элементами) и «Сочетания клавиш…»
        Row nav = toggle("kb.cues", L"Клавиатурная навигация", [] { return win::spiBool(SPI_GETKEYBOARDCUES); },
                         [](bool on) { win::setSpi(SPI_SETKEYBOARDCUES, 0, (void*)(uintptr_t)(on ? 1 : 0)); },
                         L"Клавиатурная навигация для перемещения между элементами: буквы для быстрого доступа в меню и кнопках Windows "
                         L"подчёркнуты всегда. Клавиша Tab перемещает фокус вперёд, сочетание Shift-Tab — назад.");
        Row keys = button("kb.shortcuts", L"", L"Сочетания клавиш…", [c] {
            Sheet s;
            s.title = L"Сочетания клавиш";
            const Theme& th = c.theme();
            s.groups.push_back(group({info("sc.spotlight", L"Spotlight", th.spotlightHotkey), info("sc.cc", L"Пункт управления", L"Win + A"),
                                      info("sc.notif", L"Центр уведомлений", L"Win + N"), info("sc.lang", L"Сменить раскладку", L"Win + Пробел"),
                                      info("sc.shot", L"Снимок экрана", L"Win + Shift + S"), info("sc.lock", L"Заблокировать экран", L"Win + L"),
                                      info("sc.restart", L"Перезапустить TahoeShell", L"Ctrl + Alt + Shift + R"),
                                      info("sc.quit", L"Выйти из TahoeShell", L"Ctrl + Alt + Shift + Q")}));
            s.groups.push_back(group({button("sc.spotlight.set", L"Сочетание Spotlight", L"Изменить…", [c] {
                c.win->closeSheet();
                c.navigate("spotlight");
            })}));
            s.buttons.push_back({L"Готово", {}, true, true});
            c.sheet(std::move(s));
        });
        p.groups.push_back(group({nav, keys}));
        // [M] s8 «Ввод текста»: «Источники ввода — США и Русская  Изменить…», «Замены текста…»
        {
            std::wstring names;
            HKL list[32];
            const int n = GetKeyboardLayoutList(32, list);
            std::vector<std::wstring> seen;
            for (int i = 0; i < n; ++i) {
                const std::wstring nm = layoutName(list[i]);
                if (std::find(seen.begin(), seen.end(), nm) != seen.end()) continue;
                seen.push_back(nm);
            }
            for (size_t i = 0; i < seen.size(); ++i) names += (i == 0 ? std::wstring() : i + 1 == seen.size() ? L" " + lang::tr(L"и") + L" " : std::wstring(L", ")) + lang::tr(seen[i]);
            const wchar_t* toggleKey = L"Keyboard Layout\\Toggle";
            Row sw = popup("kb.switch", L"Переключать раскладку",
                           {opt("1", L"Alt + Shift"), opt("2", L"Ctrl + Shift"), opt("4", L"Ё (`)"), opt("3", L"Не назначено")},
                           [toggleKey] {
                               std::wstring v = win::regString(HKEY_CURRENT_USER, toggleKey, L"Hotkey", L"1");
                               return narrow(v.empty() ? L"1" : v);
                           },
                           [toggleKey](const std::string& v) {
                               win::setRegString(HKEY_CURRENT_USER, toggleKey, L"Hotkey", widen(v));
                               win::setRegString(HKEY_CURRENT_USER, toggleKey, L"Language Hotkey", widen(v));
                               win::setSpi(SPI_SETLANGTOGGLE, 0);
                           });
            // Строка как у Mac: подпись слева, раскладки серым и кнопка «Изменить…» справа
            Row sources = button("kb.layouts.edit", L"Источники ввода", L"Изменить…", [c] { c.openWindows(L"ms-settings:keyboard"); });
            sources.note = names;
            sources.keywords = {"раскладка", "язык ввода", narrow(names)};
            Row repl = button("kb.replace", L"", L"Замены текста…", [c] { c.openWindows(L"ms-settings:typing"); });
            p.groups.push_back(group({sources, sw, repl}, L"Ввод текста"));
        }
        // [M] s8 «Диктовка» — голосовой ввод Windows (Win + H)
        {
            Row dict = text("kb.dictation", L"Используйте голосовой ввод, когда хотите набрать текст. Чтобы начать диктовать, нажмите Win + H "
                                            L"в любом поле ввода.");
            dict.icon = Icon::plain("mic.fill", Color{0.56f, 0.56f, 0.58f, 1});
            Row langs = button("kb.dict.lang", L"Языки", L"Изменить…", [c] { c.openWindows(L"ms-settings:speech"); });
            // [M] s8 (кадр 29250): «Микрофон — Автоматически (Микрофон) ⌃⌄» — у Windows: устройство ввода по умолчанию
            std::vector<Option> mics;
            std::string curMic;
            for (const AudioEndpoint& e : audioEndpoints(true)) {
                mics.push_back(opt(narrow(e.id), e.name));
                if (e.isDefault) curMic = narrow(e.id);
            }
            Row mic = mics.empty() ? info("kb.dict.mic", L"Микрофон", L"Нет")
                                   : popup("kb.dict.mic", L"Микрофон", mics, [curMic] { return curMic; }, [c](const std::string& id) {
                                         setDefaultAudioEndpoint(widen(id));
                                         c.refresh();
                                     });
            mic.keywords = {"микрофон", "вход", "запись"};
            p.groups.push_back(group({dict, langs, mic}, L"Диктовка"));
        }
        p.buttons.push_back(footer(L"Настроить клавиатуру…", [c] { c.openWindows(L"ms-settings:bluetooth"); }));
        return p;
    });

    // ───────────── Мышь [M] s8 ─────────────
    r.page("mouse", [](const Ctx& c) {
        // Естественная прокрутка включена, если у какой-нибудь мыши колесо развёрнуто (FlipFlopWheel = 1)
        auto naturalScrollOn = [] {
            bool on = false;
            HKEY hid = nullptr;
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum\\HID", 0, KEY_READ, &hid) != ERROR_SUCCESS) return false;
            wchar_t dev[256], inst[256];
            for (DWORD i = 0; !on; ++i) {
                DWORD n = (DWORD)std::size(dev);
                if (RegEnumKeyExW(hid, i, dev, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                HKEY dk = nullptr;
                if (RegOpenKeyExW(hid, dev, 0, KEY_READ, &dk) != ERROR_SUCCESS) continue;
                for (DWORD j = 0; !on; ++j) {
                    DWORD m = (DWORD)std::size(inst);
                    if (RegEnumKeyExW(dk, j, inst, &m, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                    const std::wstring params = std::wstring(L"SYSTEM\\CurrentControlSet\\Enum\\HID\\") + dev + L"\\" + inst + L"\\Device Parameters";
                    on = win::regDword(HKEY_LOCAL_MACHINE, params.c_str(), L"FlipFlopWheel", 0) == 1;
                }
                RegCloseKey(dk);
            }
            RegCloseKey(hid);
            return on;
        };
        Page p;
        p.title = L"Мышь";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:mousetouchpad";
        // [M] s8: ползунки справа с подписями «Медленно … Быстро» под дорожкой и делениями
        auto labeled = [](Row r, int ticks) {
            r.minLabel = L"Медленно";
            r.maxLabel = L"Быстро";
            r.ticks = ticks;
            return r;
        };
        Row speed = labeled(slider("mouse.speed", L"Скорость перемещения", 1, 20, [] { return (double)win::spiUint(SPI_GETMOUSESPEED, 10); },
                                   [](double v, bool) { win::setSpi(SPI_SETMOUSESPEED, 0, (void*)(uintptr_t)std::lround(v)); }),
                            10);
        speed.step = 1;
        // «Вспомогательное нажатие» Mac — то же, что основная кнопка мыши Windows
        Row secondary = popup("mouse.primary", L"Вспомогательное нажатие", {opt("left", L"Нажатие справа"), opt("right", L"Нажатие слева")},
                              [] { return std::string(GetSystemMetrics(SM_SWAPBUTTON) ? "right" : "left"); },
                              [](const std::string& v) {
                                  SwapMouseButton(v == "right");
                                  win::setRegString(HKEY_CURRENT_USER, L"Control Panel\\Mouse", L"SwapMouseButtons", v == "right" ? L"1" : L"0");
                              });
        secondary.keywords = {"основная кнопка", "правая кнопка", "левша"};
        Row dbl = labeled(slider("mouse.double", L"Скорость двойного нажатия", 0, 1,
                                 [] { return 1.0 - std::clamp((GetDoubleClickTime() - 200.0) / 700.0, 0.0, 1.0); },
                                 [](double v, bool final) {
                                     if (!final) return;
                                     const UINT ms = (UINT)std::lround(200 + (1.0 - v) * 700);
                                     SetDoubleClickTime(ms);
                                     win::setRegString(HKEY_CURRENT_USER, L"Control Panel\\Mouse", L"DoubleClickSpeed", std::to_wstring(ms));
                                 }),
                          11);
        Row wheel = labeled(slider("mouse.wheel", L"Скорость прокрутки", 1, 20, [] { return (double)win::spiUint(SPI_GETWHEELSCROLLLINES, 3); },
                                   [](double v, bool final) {
                                       if (final) win::setSpi(SPI_SETWHEELSCROLLLINES, (UINT)std::lround(v));
                                   }),
                            8);
        wheel.step = 1;
        // [M] s8 (кадр 31800): «Естественная прокрутка — Контент следует за пальцем» — у Windows направление колеса мыши
        // (FlipFlopWheel драйвера каждой мыши); меняется с правами администратора (запрос UAC), мыши перезапускаются
        Row natural = toggle("mouse.natural", L"Естественная прокрутка", [naturalScrollOn] { return naturalScrollOn(); }, [c](bool on) {
            if (!win::runElevated(on ? L"naturalscroll on" : L"naturalscroll off"))
                c.alert(L"Настройка не изменена", L"Для этого нужны права администратора.", {{L"OK", {}, true, true}});
            c.refresh();
        }, L"Контент следует за пальцем");
        natural.keywords = {"направление прокрутки", "колесо", "инвертировать"};
        p.groups.push_back(group({speed, natural, secondary, dbl, wheel}));
        p.groups.push_back(group({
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
        p.buttons.push_back(footer(L"Дополнительно…", [c] { c.open(L"control.exe", L"main.cpl"); }));
        p.buttons.push_back(footer(L"Настроить мышь Bluetooth…", [c] { c.navigate("bluetooth"); }));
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
        removable.icon = apple("type:com.apple.graphic-icon.external-drive", icon("externaldrive.fill", tint::gray, 0.6f));
        Row card = popup("ap.card", L"При вставке карты памяти", actions, handler(L"CameraAlternate\\ShowPicturesOnArrival"),
                         setHandler(L"CameraAlternate\\ShowPicturesOnArrival"));
        card.icon = apple("type:com.apple.graphic-icon.sd-card", icon("sdcard.fill", tint::gray, 0.6f));
        Row disc = popup("ap.disc", L"При вставке DVD с видео", actions, handler(L"PlayDVDMovieOnArrival"), setHandler(L"PlayDVDMovieOnArrival"));
        disc.icon = apple("CDs & DVDs Settings Extension.appex", icon("opticaldisc.fill", tint::gray, 0.6f));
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
            Row row = nav("printer." + narrow(pr.name), pr.name, apple("PrinterScannerSettings.appex", icon("printer.fill", tint::gray, 0.58f)), {});
            row.subtitle = pr.isDefault ? lang::tr(L"По умолчанию") : (pr.jobs ? lang::trf(L"{0} в очереди", {std::to_wstring(pr.jobs)}) : lang::tr(L"Готов"));
            row.chevron = false;
            row.value = pr.isDefault ? L"" : L"";
            row.action = [c, name = pr.name] {
                c.alert(lang::trf(L"Принтер {0}", {lang::quoted(name)}), L"",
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
            Row row = info("ctrl.x" + std::to_string(i), lang::trf(L"Геймпад Xbox {0}", {std::to_wstring(i + 1)}), b.empty() ? L"Подключен" : b);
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
        mode.icon = apple("GameCenterMacOSSettingsExtension.appex", icon("gamecontroller.fill", tint::green, 0.56f));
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
