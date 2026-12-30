#pragma once
#include "common.h"

#include <map>
#include <thread>

namespace tahoe {

// Загрузка в папке «Загрузки»: браузер пишет временный файл (.crdownload, .part…), растущий; закончил — переименовал в
// настоящее имя. Сколько всего, браузер не сообщает — известно только, сколько уже скачано
struct DownloadItem {
    std::wstring key;       // кто это: временный файл, каким его увидели впервые (переименования браузера — та же загрузка)
    std::wstring name;      // имя, которое будет у файла (пусто — ещё неизвестно: у Chrome вначале «Unconfirmed 123»)
    std::wstring path;      // итоговый путь (когда закончилась)
    uint64_t bytes = 0;
    ULONGLONG changedAt = 0; // когда файл последний раз рос (GetTickCount64; 0 — не рос при нас: хвост прошлой загрузки)
    bool done = false;      // закончилась: настоящий файл на месте
    bool gone = false;      // временного файла нет, настоящего тоже — отменили
};

// Папка «Загрузки» — ReadDirectoryChangesW в своём потоке (без опроса). Что идёт, решают не события по одному (браузеры
// переименовывают файлы цепочками: «Unconfirmed 123.crdownload» → «Имя.exe.crdownload» → «Имя.exe»; Firefox заранее кладёт
// пустой «Имя.exe»), а список временных файлов: после изменений в папке он читается заново и сравнивается с прежним. Новый
// или выросший — идёт; пропал — готово (настоящий файл с тем же именем есть и не пустой; или в него переименовали) или
// отменили. Временные файлы, что лежали до запуска, — хвосты прошлых загрузок: не показываются, пока не начнут расти.
// Изменения — WM_APP_DOWNLOAD окну notify
class DownloadWatcher {
public:
    void start(HWND notify);
    void stop();
    std::vector<DownloadItem> take();
    static std::wstring folder();
    static bool tempName(const std::wstring& name, size_t* cut = nullptr); // временный файл загрузки (cut — где его расширение)
    // Самопроверка: та же логика на своей папке, без потока — события подаёт сама
    void testStart(const std::wstring& dir);
    void testChange(DWORD action, const std::wstring& name);
    void testRescan() { rescan(); }

private:
    struct Track {
        DownloadItem item;
        ULONGLONG firstSeen = 0;
    };
    void worker();
    void onChange(DWORD action, const std::wstring& name);
    void rescan(bool initial = false);
    void publish(const DownloadItem& item);

    HWND notify_ = nullptr;
    std::thread thread_;
    HANDLE stop_ = nullptr;
    std::wstring dir_;
    std::mutex mutex_;
    std::vector<DownloadItem> out_;
    bool posted_ = false;
    std::map<std::wstring, Track> known_;         // временные файлы на прошлом прочтении (ключ — путь строчными)
    std::map<std::wstring, std::wstring> renames_; // переименования с прошлого прочтения: старый путь → новый (строчными)
    std::wstring renamedFrom_;                     // FILE_ACTION_RENAMED_OLD_NAME ждёт своего NEW_NAME
    std::map<std::wstring, ULONGLONG> sent_;       // когда последний раз сообщали о ходе (не чаще 4 раз в секунду)
};

// Камера — события Media Foundation о видеопотоках. Резерв для устройств без Frame Server — CapabilityAccessManager.
// Микрофон — CapabilityAccessManager и Core Audio. Изменения
// реестра — RegNotifyChangeKeyValue в своём потоке, без опроса; WM_APP_PRIVACY окну notify.
// Микрофон — ещё и по Core Audio: активная сессия записи на любом устройстве записи (события сессий, без опроса). На втором
// ПК пользователя Windows журнал CapabilityAccessManager не вела (16.11: звонок в Telegram и Discord — записей нет)
class PrivacyWatcher {
public:
    struct State {
        bool mic = false, camera = false;
        std::vector<std::wstring> apps; // кто (имя exe или пакета)
        int recording = 0;              // из них — процессов с активной сессией записи Core Audio (для журнала)
        bool streaming = false;         // подтверждение видеопотока от Media Foundation
    };
    void start(HWND notify);
    void stop();
    State state();

    class MicSessions; // сессии записи Core Audio (IslandSources.cpp)

private:
    void worker();
    // pids — процессы «работающих» программ без пакета и тех, что пишут с микрофона (ждать их выхода)
    State scan(std::vector<DWORD>& pids, MicSessions* mic, const struct CameraUse& camera);
    HWND notify_ = nullptr;
    std::thread thread_;
    HANDLE stop_ = nullptr;
    std::mutex mutex_;
    State state_;
};

} // namespace tahoe
