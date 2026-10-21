#pragma once
#include "common.h"

namespace tahoe {

struct TrayIcon {
    uint64_t uid = 0;          // номер значка, пока он жив (клики и поиск); между запусками — key
    HWND hwnd = nullptr;       // окно приложения-владельца
    UINT id = 0;
    GUID guid{};
    bool hasGuid = false;
    UINT callback = 0;         // сообщение, которым сообщаем приложению о кликах
    UINT version = 0;          // NOTIFYICON_VERSION_4 меняет формат сообщений
    HICON icon = nullptr;      // наша копия (CopyIcon) — владелец может уничтожить свою
    bool standIn = false;      // картинка не от программы: снимок, который помнит Windows, или значок exe
    std::wstring tip;
    bool hidden = false;
    DWORD pid = 0;
    uint64_t serial = 0;       // меняется при каждом изменении иконки
    // Постоянный ключ значка между запусками: «путь к exe|guid» или «путь к exe|#uID».
    // По нему запоминается, закреплён ли значок в строке меню (hwnd и serial меняются каждый запуск).
    std::wstring key;
    std::wstring exePath;      // нижний регистр
    std::wstring appName;      // описание файла или имя exe — подпись значка
};

// Значки области уведомлений других приложений.
// Как это устроено: Shell_NotifyIcon ищет окно класса Shell_TrayWnd (FindWindow) и шлёт ему WM_COPYDATA.
// Мы создаём своё скрытое окно этого класса поверх окна Explorer — значки приходят к нам, а каждое
// сообщение мы пересылаем Explorer'у, чтобы его состояние оставалось целым. Так делают известные
// замены панели задач (Cairo / RetroBar). После выхода приложения продолжают работать с Explorer как обычно.
// Explorer время от времени поднимает своё окно выше нашего (клавиша Win, показ панели) — тогда значки шли бы
// к нему: ensureFirst возвращает место, resync просит приложения повторить регистрацию.
class TrayHost {
public:
    bool start(const RECT& fakeTaskbarRect);
    void stop();
    void setTaskbarRect(const RECT& rc);
    const std::vector<TrayIcon>& icons() const { return icons_; }
    const TrayIcon* find(uint64_t uid) const;
    std::function<void()> onChanged;

    // Мышь над значком — как на панели задач Windows: приложению уходят те же сообщения в том же порядке.
    // msg — WM_LBUTTONDOWN / WM_LBUTTONUP / WM_LBUTTONDBLCLK / WM_RBUTTONDOWN / WM_RBUTTONUP;
    // anchor — точка под значком (экранные координаты), у неё приложение откроет своё меню или окно
    void mouse(const TrayIcon& icon, UINT msg, POINT anchor);
    // Полный клик — нажатие и отпускание
    void click(const TrayIcon& icon, bool right, POINT anchor);
    // Двойной клик — так многие программы открывают главное окно
    void open(const TrayIcon& icon, POINT anchor);

    // Наше окно должно находиться первым: true — Explorer успел подняться выше и место пришлось вернуть
    // (значки, добавленные за это время, ушли мимо нас — их возвращает resync)
    bool ensureFirst();
    // Попросить все приложения заново зарегистрировать значки (сообщение TaskbarCreated)
    void resync();
    // Убрать значки, чьи окна-владельцы уничтожены (приложение закрылось, не убрав значок)
    void prune();

    static HWND explorerTray(); // настоящее окно Explorer (не наше)

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT onCopyData(HWND from, COPYDATASTRUCT* cds);
    bool handleNotify(DWORD message, const void* nid, size_t size);
    bool removeDead();
    void ensureTopmost();
    // Подобранный значок прислал только подпись — картинку берём у Windows (NotifyIconSettings) или из exe
    void fillMissing(TrayIcon& i);
    static void identify(TrayIcon& i);

    HWND hwnd_ = nullptr;
    std::vector<TrayIcon> icons_;
    uint64_t serial_ = 1;
    uint64_t nextUid_ = 1;
    UINT taskbarCreated_ = 0;
};

} // namespace tahoe
