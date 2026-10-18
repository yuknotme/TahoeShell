#pragma once
#include "common.h"

namespace tahoe {

struct TrayIcon {
    HWND hwnd = nullptr;       // окно приложения-владельца
    UINT id = 0;
    GUID guid{};
    bool hasGuid = false;
    UINT callback = 0;         // сообщение, которым сообщаем приложению о кликах
    UINT version = 0;          // NOTIFYICON_VERSION_4 меняет формат сообщений
    HICON icon = nullptr;      // наша копия (CopyIcon) — владелец может уничтожить свою
    std::wstring tip;
    bool hidden = false;
    DWORD pid = 0;
    uint64_t serial = 0;       // меняется при каждом изменении иконки
    // Постоянный ключ значка между запусками: «путь к exe|guid» или «путь к exe|#uID».
    // По нему запоминается, закреплён ли значок в строке меню (hwnd и serial меняются каждый запуск).
    std::wstring key;
    std::wstring exePath;      // нижний регистр
    std::wstring appName;      // описание файла или имя exe — подпись в окне трея
};

// Значки области уведомлений других приложений.
// Как это устроено: Shell_NotifyIcon ищет окно класса Shell_TrayWnd (FindWindow) и шлёт ему WM_COPYDATA.
// Мы создаём своё скрытое окно этого класса поверх окна Explorer — значки приходят к нам, а каждое
// сообщение мы пересылаем Explorer'у, чтобы его состояние оставалось целым. Так делают известные
// замены панели задач (Cairo / RetroBar). После выхода приложения продолжают работать с Explorer как обычно.
class TrayHost {
public:
    bool start(const RECT& fakeTaskbarRect);
    void stop();
    void setTaskbarRect(const RECT& rc);
    const std::vector<TrayIcon>& icons() const { return icons_; }
    std::function<void()> onChanged;

    // Клик по значку: anchor — точка под значком (экранные координаты)
    void click(const TrayIcon& icon, bool right, POINT anchor);

    static HWND explorerTray(); // настоящее окно Explorer (не наше)

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT onCopyData(HWND from, COPYDATASTRUCT* cds);
    bool handleNotify(DWORD message, const void* nid, size_t size);
    void ensureTopmost();
    static void identify(TrayIcon& i);

    HWND hwnd_ = nullptr;
    std::vector<TrayIcon> icons_;
    uint64_t serial_ = 1;
    UINT taskbarCreated_ = 0;
};

} // namespace tahoe
