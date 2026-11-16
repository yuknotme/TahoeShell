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
    // Программа сама прислала нам NIM_ADD. Если нет — значок «подобран» по изменению (программа зарегистрировала его,
    // пока первым было окно Explorer) и сообщения для кликов и версии протокола может не быть
    bool registered = false;
    bool versionKnown = false; // версия протокола известна (NIM_ADD — до NIM_SETVERSION версия 0, или NIM_SETVERSION)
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
    // Показывать ли значок: программа его не прятала, картинка есть, и его можно нажать — значок самой оболочки
    // (громкость Explorer), подобранный без сообщения для кликов, не нажать ни нам, ни через Explorer
    bool shown() const;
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
    // Окно Проводника на миг пропускали вперёд (ExplorerFirst): значок, зарегистрированный в этот миг, ушёл ему — пусть
    // программы повторят регистрацию (App: не чаще, чем обычная повторная регистрация)
    std::function<void()> onYielded;

    // Мышь над значком — как на панели задач Windows: приложению уходят те же сообщения в том же порядке.
    // msg — WM_LBUTTONDOWN / WM_LBUTTONUP / WM_LBUTTONDBLCLK / WM_RBUTTONDOWN / WM_RBUTTONUP;
    // anchor — точка под значком (экранные координаты), у неё приложение откроет своё меню или окно
    void mouse(const TrayIcon& icon, UINT msg, POINT anchor);
    // То же сообщение без запасного пути через Explorer и без журнала — из любого потока (копия значка: повтор щелчка
    // для меню программы, platform/NativeMenus)
    static void postMouse(const TrayIcon& icon, UINT msg, POINT anchor);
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
    // [M] Резерв места (SHAppBarMessage: строка меню, Dock) Проводник применяет, только пока первое окно «Shell_TrayWnd» —
    // его: ABM_SETPOS при нашем окне первым отвечает «да», но рабочую область не пересчитывает и потом сам не догоняет
    // (прототип 29.10.2026, оба монитора; Проводник первым — сразу, 3 из 3). Пока объект жив, первым стоит окно Проводника:
    // наше — сразу за ним, без «поверх всех»; потом — снова наверх. Значки, присланные за эти миллисекунды, уходят
    // Проводнику (их подбирает resync, как после его подъёма)
    class ExplorerFirst {
    public:
        ExplorerFirst();
        ~ExplorerFirst();
        ExplorerFirst(const ExplorerFirst&) = delete;
        ExplorerFirst& operator=(const ExplorerFirst&) = delete;

    private:
        bool moved_ = false;
    };
    // Программа-«хозяин» многих разных значков (Explorer: громкость, сеть, Bluetooth…, rundll32 и т. п.)
    static bool shellHost(const std::wstring& exePath);

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT onCopyData(HWND from, COPYDATASTRUCT* cds);
    // Что ответить программе: как Explorer; «готово» (наш NIM_ADD, который Explorer отверг бы как повтор);
    // «такого значка нет» — значок без регистрации: программа, проверяющая ответ, зарегистрирует его заново
    enum class Reply { Explorer, Yes, No };
    Reply handleNotify(DWORD message, const void* nid, size_t size);
    // Попросить программу зарегистрировать значки заново — TaskbarCreated прямо в её окно (общую рассылку
    // получают не все окна), один раз за время работы
    void requestRegistration(HWND owner);
    // Клик по значку, программа которого не сообщила сообщение для кликов. Сначала — руками Explorer: его скрытая
    // панель задач по-прежнему держит кнопки значков, показанных на панели, и UI Automation может нажать такую кнопку,
    // а Explorer передаст программе клик тем сообщением, которое знает только он (в фоновом потоке: вызовы в чужой
    // процесс ждут ответа). Не вышло — открываем главное окно программы
    void clickByExplorer(const TrayIcon& icon, bool right = false);
    static bool activateApp(DWORD pid);
    bool removeDead();
    void ensureTopmost();
    // Подобранный значок прислал только подпись — картинку берём у Windows (NotifyIconSettings) или из exe
    void fillMissing(TrayIcon& i);
    static void identify(TrayIcon& i);

    HWND hwnd_ = nullptr;
    std::vector<TrayIcon> icons_;
    uint64_t serial_ = 1;
    uint64_t nextUid_ = 1;
    std::vector<HWND> asked_;   // окна программ, которых уже просили зарегистрироваться заново
    UINT taskbarCreated_ = 0;
};

} // namespace tahoe
