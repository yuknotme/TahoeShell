#pragma once
// Общие системные заголовки. C++/WinRT подключается только там, где нужен (Backdrop, Device).

#include <unknwn.h>
#include <windows.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <d2d1_3.h>
#include <dwrite_3.h>
#include <dcomp.h>
#include <wincodec.h>
#include <dwmapi.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propkey.h>
#include <propsys.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace tahoe {

constexpr double kPi = 3.14159265358979323846;

// Код выхода процесса, у которого пропало устройство D3D (сброс или обновление видеодрайвера, сбой в игре): на
// старом устройстве уже ничего не нарисовать. Оболочку по нему сразу перезапускает watchdog, «Системные настройки»
// перезапускают себя сами — на той же странице
constexpr DWORD kExitDeviceLost = 0xCFFFFFFDu;
// Код выхода по команде «Перезапустить» (трей, меню TahoeShell, «Системные настройки», Ctrl+Alt+Shift+R): рабочий
// процесс выходит штатно (панель задач возвращена), watchdog сразу запускает новый — без счёта падений
constexpr DWORD kExitRestart = 0xCFFFFFFCu;

// Собственные сообщения окна приложения
enum : UINT {
    WM_APP_TRAY = WM_APP + 1,
    WM_APP_BACKDROP,        // пришёл новый кадр захвата фона (wParam = индекс монитора)
    WM_APP_WINEVENT,        // событие окна (обработано в WindowTracker)
    WM_APP_ICON_READY,      // фоновая загрузка иконки завершена
    WM_APP_APPBAR,          // уведомления AppBar
    WM_APP_AUDIO,           // громкость изменилась (wParam = 1, если это мы сами)
    WM_APP_MEDIA,           // сменилось то, что играет (SMTC)
    WM_APP_RADIO,           // Wi-Fi / Bluetooth включили или выключили
    WM_APP_BRIGHTNESS,      // прочитана яркость монитора
    WM_APP_HOOK_MOUSE,      // событие мыши из потока хуков (platform/InputHooks.h)
    WM_APP_HOOK_KEY,        // нажатие клавиши из потока хуков
    WM_APP_SEARCH,          // готовы файлы для Spotlight (wParam = поколение запроса)
    WM_APP_DEVICES,         // готов список сетей/устройств для Пункта управления (wParam = DeviceLists::Kind)
    WM_APP_WINCAPTURE,      // пришёл кадр захвата окна (platform/WindowCapture.h)
    WM_APP_TRAYCHECK,       // Explorer показывал свою панель — проверить, что окно трея по-прежнее наше
    WM_APP_DESKTOP_RCLICK,  // правый клик по рабочему столу из потока хуков (lParam = экранная точка)
    WM_APP_DESKTOP,         // ответ потока рабочего стола (ui/DesktopMenu: wParam — что, lParam — данные)
    WM_APP_SHELLCMD,        // команда «Системных настроек» (lParam — new std::string с JSON), выполняется вне WM_COPYDATA
    WM_APP_HOT_CORNER,      // курсор упёрся в активный угол (wParam — угол 0…3, lParam — 1 вошёл, 0 ушёл)
    WM_APP_TOP_EDGE,        // курсор у верхнего края монитора (wParam — 1 упёрся, 0 ушёл; lParam — точка)
    WM_APP_DOCK_EDGE,       // курсор у края экрана в зоне Dock (wParam — номер зоны + 1, 0 — ушёл из всех; lParam — точка)
    WM_APP_TITLE_DBLCLK,    // двойное нажатие на строку заголовка чужого окна (lParam — окно)
    WM_APP_WALLPAPER_CLICK, // щелчок по обоям без перетаскивания (lParam — экранная точка)
    WM_APP_SHORTCUT,        // сочетание Mission Control (wParam — действие: 1 Mission Control, 2 окна приложения, 3 рабочий стол)
    WM_APP_TRASH,           // оболочка: файлы удалены, восстановлены, Корзину очистили (SHChangeNotifyRegister, Dock)
    WM_APP_TRASH_STATE,     // прочитано, пуста ли Корзина (wParam = 1 — в ней что-то есть)
    WM_APP_APPLEICONS,      // появились новые значки Apple (значки из App Store — platform/AppStoreIcons)
    WM_APP_CLIPBOARD,       // прочитан журнал буфера обмена (platform/ClipboardHistory, Spotlight → «Буфер обмена»)
    WM_APP_BROWSE,          // сигнал для очереди результатов, без передачи указателя
    WM_APP_DEVICELOST,      // устройство D3D потеряно (render/Device::reportLost) — перезапуститься
    WM_APP_SWITCHER,        // переключатель программ: клавиша из хука (wParam — InputHooks::SwitcherKey)
    WM_APP_MINIMIZE_SOON,   // окно, похоже, вот-вот свернут (хук: wParam 0 — нажатие, 2 — отпускание, lParam — точка; 1 — Win+↓)
    WM_APP_GENIE_READY,     // оболочка → окну «Системных настроек»: «Джинн» готов, сворачивайся (wParam 1 — картинка ждёт)
    WM_APP_GENIE_WATCHED,   // сторож сворачиваний показал картинку окна (lParam) — Dock проверит, что «Джинн» её подхватил
    WM_APP_SETUP,           // ассистент первого запуска: установка сделала шаг (setup/SetupInstall)
    WM_APP_STATS,           // новые показания «Системы» (platform/SystemStats)
    WM_APP_NATIVEMENU,      // меню значка трея (platform/NativeMenus: wParam — событие, lParam — номер ожидания)
    WM_APP_COMMIT,          // отложенный Commit общего устройства DirectComposition (render/Device::deferCommit)
    WM_APP_SPECTRUM,        // новые уровни звука для волны «Острова» (platform/AudioSpectrum)
    WM_APP_KEYBOARD,        // «Остров»: из хука клавиатуры — Caps Lock (wParam 1) или, может быть, сменилась раскладка (2)
    WM_APP_NOTIFY,          // «Остров»: пришли или ушли уведомления Windows (platform/NotificationService)
    WM_APP_DOWNLOAD,        // «Остров»: загрузка в папке «Загрузки» идёт или закончилась (platform/IslandSources)
    WM_APP_PRIVACY,         // «Остров»: микрофон или камера начали или перестали работать (platform/IslandSources)
    WM_APP_SCREENSHOT,          // сигнал для очереди результатов, без передачи указателя
    WM_APP_MEDIAKEY,        // клавиша громкости или музыки (хук; wParam — VK, lParam 1 — мелкий шаг): Windows её не получила
    WM_APP_CAPTURE_KEY,     // «Снимок экрана»: из хука — сочетание (wParam 0 панель, 1 область, 2 весь экран, 4 активное окно, 5 прошлая область) или клавиша панели (3, lParam — VK)
    WM_APP_CAPTURE,          // сигнал для очереди результатов, без передачи указателя
    WM_APP_CAPTURE_SAVED,          // сигнал для очереди результатов, без передачи указателя
    WM_APP_RECORD_DONE,      // запись дописана, результат забирает App из ScreenRecorder
    WM_APP_TEXT_FOUND,      // распознавание текста готово (wParam — номер запроса, lParam — new TextScan, platform/TextRecognizer)
    WM_APP_TRANSLATED,      // перевод готов (wParam — номер запроса, lParam — new Translation, platform/Translator)
    WM_APP_SHELF_ZIP,          // сигнал для очереди результатов, без передачи указателя
    WM_APP_MONITOR_DPI,     // у окна на дополнительном экране изменился масштаб
    WM_APP_SHELF_IMAGE,     // в очереди полки появилась готовая картинка или сообщение об ошибке
    WM_APP_QUICKLOOK,       // одно готовое превью, данные у быстрого просмотра
    WM_APP_RUNTIME,         // числовой показатель процесса в ответ на ручной запрос Настроек
    WM_APP_SHELF_NEAR,      // жест при переносе, без путей и содержимого
    WM_APP_SHELF_EXPORT,    // очередь готовых копий
    WM_APP_MENU_POINTER,    // software mouse inside a TahoeShell menu
    WM_APP_SPOT_QUERY,      // bounded local file queries, tags and workflows
    WM_APP_BOARD_CHANGED,   // invalidation from the desktop namespace
    WM_APP_BOARD_SETTINGS,  // apply preferences outside the input callback
};

// Mark only this shell's own compatibility replays. The Windows injected flag
// alone does not distinguish a remote user's click from one of our own.
inline constexpr ULONG_PTR kTahoePointerReplay=0x54485052u;

struct RectF {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    float cx() const { return x + w * 0.5f; }
    float cy() const { return y + h * 0.5f; }
    bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

struct Color {
    float r = 0, g = 0, b = 0, a = 1;
};

inline D2D1_COLOR_F toD2D(const Color& c) { return D2D1::ColorF(c.r, c.g, c.b, c.a); }
inline D2D1_RECT_F toD2D(const RectF& r) { return D2D1::RectF(r.x, r.y, r.right(), r.bottom()); }

template <class T>
T clamp01(T v) { return v < T(0) ? T(0) : (v > T(1) ? T(1) : v); }

template <class T>
T lerp(T a, T b, T t) { return a + (b - a) * t; }

std::wstring widen(std::string_view s);
std::string narrow(std::wstring_view s);
std::wstring toLower(std::wstring s);

} // namespace tahoe
