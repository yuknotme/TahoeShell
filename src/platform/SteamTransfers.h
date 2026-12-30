#pragma once
#include "core/Transfer.h"
#include <map>
#include <thread>

namespace tahoe {

// Только текстовые AppState в локальных библиотеках. Нет доступа к аккаунту,
// игровым файлам, сети и журналу Steam. Пауза в записях не означает завершение.
class SteamTransfers {
public:
    ~SteamTransfers() {stop();}
    void start(HWND target,std::wstring folder={});
    void stop();
    std::vector<DownloadItem> take();

    struct Manifest {
        uint32_t app=0,flags=0;
        uint64_t bytes=0,total=0;
        std::wstring name;
    };
    static std::optional<Manifest> manifest(std::string_view input);
    static std::vector<std::wstring> folders(std::string_view input);
    bool ready() const {return ready_.load();}
private:
    struct Track {
        uint64_t stamp=0;
        DWORD size=0;
        DownloadItem item;
        TransferRate speed;
        bool active=false;
        unsigned epoch=0;
    };
    using Library=std::map<std::wstring,Track>;
    void publish(const DownloadItem& item);
    void scan(const std::wstring& path,Library& library,unsigned epoch);
    void run(std::wstring folder);
    std::atomic<bool> ready_=false;
    HANDLE stop_=nullptr;
    HWND target_=nullptr;
    std::thread worker_;
    std::mutex mutex_;
    std::vector<DownloadItem> queue_;
    bool posted_=false;
};
} // namespace tahoe
