#pragma once
#include "common.h"

#include <condition_variable>
#include <deque>
#include <thread>

namespace tahoe {

// Уведомление Windows (то, что показано в Центре уведомлений)
struct Notice {
    uint32_t id = 0;
    std::wstring aumid, app;          // программа: AppUserModelID и имя
    std::wstring title, body;         // первая строка (отправитель, заголовок) и остальные
    int64_t time = 0;                 // когда пришло: мс от 1970 (UTC)
    std::vector<uint8_t> logo;        // значок программы от Windows (PBGRA, logoSide²), если она его отдаёт
    UINT logoSide = 0;
    float accent[3] = {1, 1, 1};      // цвет программы — самый живой цвет значка
    std::vector<uint8_t> photo;       // фото отправителя из тоста (PBGRA, photoSide², квадрат из середины), если программа его кладёт
    UINT photoSide = 0;
    bool photoRound = false;          // программа просила круг (hint-crop="circle"); иначе — скруглённый квадрат
    std::vector<uint8_t> picture;     // картинка сообщения из тоста (PBGRA, pictureW × pictureH, не больше pictureMax по стороне)
    UINT pictureW = 0, pictureH = 0;
    bool canReply = false;            // в тосте поле ответа и кнопка к нему, у программы свой активатор COM (Telegram Desktop)
    std::wstring replyHint;           // подсказка поля ответа из тоста (placeHolderContent)
};

// Ответ из тоста: <input id="…" type="text"/> и кнопка <action hint-inputId="…" arguments="…"/> — так Telegram Desktop
// предлагает «ответить» в баннере Windows
struct ToastReply {
    std::wstring inputId, placeholder, arguments;
};
ToastReply toastReply(const std::string& xml);

// Картинка тоста на месте значка программы — так Telegram, Discord и браузеры кладут фото отправителя:
// <image placement="appLogoOverride" src="…" hint-crop="circle"/>, у старых шаблонов (ToastImageAndText…) — первая <image>
struct ToastImage {
    std::wstring src;                 // адрес как в тосте (пусто — картинки нет)
    bool round = false;
};
ToastImage toastImage(const std::string& xml);
// Картинка самого сообщения: <image> ToastGeneric без placement (в тексте) или placement="hero" (крупно сверху) — не аватар
// (appLogoOverride). Пусто — картинки нет
ToastImage toastPicture(const std::string& xml);
// Картинка из файла → n.picture, по большей стороне не больше maxSide px (пропорции — как есть)
bool noticePictureFromFile(const std::wstring& path, UINT maxSide, Notice& n);
// Строки текста тоста (непустые, по порядку) → заголовок и текст уведомления
void noticeLines(const std::vector<std::wstring>& lines, Notice& n);
// Текст в одну строку (баннер, строка списка): переводы строк сообщения — пробелами, иначе видна только первая
std::wstring noticeOneLine(const std::wstring& s);
// Адрес картинки → файл: file:///…, путь на диске, ms-appdata:/// упакованной программы. Сеть и ms-appx (картинки из
// установки программы — её же значок, не фото) — пусто
std::wstring toastImagePath(const std::wstring& src, const std::wstring& aumid);
// Фото из файла → n.photo (квадрат из середины); false — не картинка или слишком мелкая (растянутая — размытое пятно)
bool noticePhotoFromFile(const std::wstring& path, bool round, Notice& n);

// Уведомления Windows через UserNotificationListener (Центр уведомлений). Доступ — с разрешения Windows «Доступ к
// уведомлениям» (обычной программе без пакета его даёт общий переключатель). Событие «пришло новое» Windows отдаёт только
// упакованным программам — у нас его нет (Element not found): новые узнаём сверкой списка. Сверка — по событию появления
// окна-баннера Windows (ShellExperienceHost) и, на случай выключенных баннеров, раз в pollSeconds в своём потоке.
// Новые и ушедшие — WM_APP_NOTIFY окну notify; забрать — take()
class NotificationService {
public:
    void start(HWND notify, double pollSeconds);
    void stop();
    void setPoll(double seconds);
    static constexpr WPARAM kAvailabilityChanged = 4;
    void setPictureMax(UINT px) { pictureMax_ = std::max(16u, px); } // картинки сообщений — не больше по стороне
    bool available() const { return available_; }        // последнее чтение действительно удалось
    bool alive() const { return alive_; }                 // поток сверки работает (самопроверка: переживает выкл./вкл.)
    void take(std::vector<Notice>& added, std::vector<uint32_t>& removed);
    std::vector<Notice> current();                        // всё, что сейчас в Центре уведомлений (история при запуске)
    void remove(uint32_t id);                             // убрать из Центра уведомлений
    void refresh();                                       // сверить сейчас
    // Нажали на уведомление — как нажатие на баннер Windows: открыть то, на что оно ведёт (чат, письмо). Адрес (launch
    // и activationType тоста) — из базы уведомлений Windows (wpndatabase.db, читает системная winsqlite3.dll); протокол —
    // ShellExecute, у программы свой активатор COM (CustomActivator, ToastActivatorCLSID ярлыка) — INotificationActivationCallback,
    // упакованная — запуск с этими аргументами. Не вышло — WM_APP_NOTIFY (wParam 2, lParam — new std::wstring AUMID):
    // тогда просто программу вперёд. В своём потоке: поиск ярлыка и запуск COM-сервера могут занять доли секунды
    // Активатор ответил «да», но за wait секунд вперёд ничего не вышло (Discord) — тоже WM_APP_NOTIFY 2
    static void activate(const Notice& n, HWND notify, double wait);
    // Ответить из острова — как кнопка «Отправить» под полем баннера Windows: активатор программы, аргументы кнопки и
    // введённый текст (NOTIFICATION_USER_INPUT_DATA). Итог — WM_APP_NOTIFY (wParam 3, lParam 1 — ушло)
    static void reply(const Notice& n, const std::wstring& text, HWND notify);
    static bool replyNow(const std::wstring& aumid, uint32_t id, const std::wstring& text, std::string* why = nullptr);
    // Проверка без нажатия (--notice-check): куда повело бы уведомление — launch, activationType, активатор
    static std::string describe(uint32_t id, const std::wstring& aumid);

private:
    void worker();
    void sync(bool initial);
    void setAvailable(bool available);
    static void CALLBACK winEvent(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG obj, LONG child, DWORD thread, DWORD time);

    HWND notify_ = nullptr;
    std::thread thread_;
    std::atomic<DWORD> threadId_ = 0;
    std::mutex mutex_;
    std::vector<Notice> added_, all_;
    std::vector<uint32_t> removed_, toRemove_;
    std::vector<uint32_t> seen_;
    double poll_ = 3.0;
    std::atomic<UINT> pictureMax_ = 360;
    bool quit_ = false, pending_ = false;
    std::atomic<bool> available_ = false, alive_ = false;
};

} // namespace tahoe
