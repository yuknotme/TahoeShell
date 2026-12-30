#pragma once
#include "common.h"
#include "platform/NoticeModel.h"
#include "platform/SerialJobs.h"

#include <condition_variable>
#include <deque>
#include <thread>

namespace tahoe {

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
    ~NotificationService() { stop(); }
    void start(HWND notify, double pollSeconds);
    void stop();
    void setPoll(double seconds);
    static constexpr WPARAM kAvailabilityChanged = 4;
    void setPictureMax(UINT px) { pictureMax_ = std::clamp(px, 16u, kNoticeMaxSide); } // картинки сообщений — не больше по стороне
    bool available() const { return available_; }        // последнее чтение действительно удалось
    bool delivering() const { return available_ && consumed_; } // UI уже принял хотя бы один срез
    bool alive() const { return alive_; }                 // поток сверки работает (самопроверка: переживает выкл./вкл.)
    std::optional<NoticeBatch> take();
    std::vector<Notice> current();                        // последние kNoticeCount записей
    void remove(const Notice& notice);                             // убрать из Центра уведомлений
    void refresh();                                       // сверить сейчас
    // Нажали на уведомление — как нажатие на баннер Windows: открыть то, на что оно ведёт (чат, письмо). Адрес (launch
    // и activationType тоста) — из базы уведомлений Windows (wpndatabase.db, читает системная winsqlite3.dll); протокол —
    // ShellExecute, у программы свой активатор COM (CustomActivator, ToastActivatorCLSID ярлыка) — INotificationActivationCallback,
    // упакованная — запуск с этими аргументами. Не вышло — WM_APP_NOTIFY (wParam 2, получить AUMID через takeFallback()):
    // тогда просто программу вперёд. В своём потоке: поиск ярлыка и запуск COM-сервера могут занять доли секунды
    // Активатор ответил «да», но за wait секунд вперёд ничего не вышло (Discord) — тоже WM_APP_NOTIFY 2
    void activate(const Notice& n, double wait);
    std::wstring takeFallback();
    std::vector<std::pair<uint32_t,bool>> takeReplies();
    // Ответить из острова — как кнопка «Отправить» под полем баннера Windows: активатор программы, аргументы кнопки и
    // введённый текст (NOTIFICATION_USER_INPUT_DATA). Итог — WM_APP_NOTIFY (wParam 3, lParam — номер запроса и признак успеха в младшем бите)
    bool reply(const Notice& n, const std::wstring& text, uint32_t request);
    static bool replyNow(const std::wstring& aumid, uint32_t id, const std::wstring& text, std::string* why = nullptr, const ToastReply* expected = nullptr);
    // Проверка без нажатия (--notice-check): куда повело бы уведомление — launch, activationType, активатор
    static std::string describe(uint32_t id, const std::wstring& aumid);

private:
    void worker();
    void run();
    void sync(bool initial);
    void setAvailable(bool available);
    static void CALLBACK winEvent(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG obj, LONG child, DWORD thread, DWORD time);

    HWND notify_ = nullptr;
    std::thread thread_;
    std::atomic<DWORD> threadId_ = 0;
    std::mutex mutex_;
    NoticeInbox inbox_;
    std::vector<NoticeStamp> toRemove_;
    UINT_PTR bannerTimer_ = 0;
    double poll_ = 3.0;
    std::atomic<UINT> pictureMax_ = 360;
    std::atomic<bool> quit_ = false;
    std::atomic<bool> poke_ = false;
    bool availabilityPending_ = false, retryPost_ = false;
    struct Dispatch {
        std::mutex mutex;
        HWND window = nullptr;
        std::deque<std::wstring> fallback;
        std::vector<std::pair<uint32_t,bool>> replies;
        bool repliesPosted=false;
        void wakeReplies() {
            if (window && !replies.empty() && !repliesPosted)
                repliesPosted=!!PostMessageW(window,WM_APP_NOTIFY,3,0);
        }
    };
    std::shared_ptr<Dispatch> dispatch_ = std::make_shared<Dispatch>();
    SerialJobs actions_;
    std::atomic<bool> available_ = false, alive_ = false, consumed_ = false;
    uint32_t disabledReads_ = 0;
};

} // namespace tahoe
