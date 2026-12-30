#pragma once
#include "common.h"
#include "platform/SerialJobs.h"

#include <condition_variable>
#include <deque>
#include <thread>

namespace tahoe {

struct IconImage {
    int width = 0, height = 0;
    std::vector<uint8_t> pixels; // BGRA, премультиплицированная альфа, сверху вниз
    bool fromPack = false;       // иконка из пака пользователя — рисуем как есть, без подложки
    bool valid() const { return width > 0 && height > 0 && pixels.size() == size_t(width) * height * 4; }
};

// Загружает иконки 256 px в отдельном STA-потоке (шелл-расширения иконок могут быть медленными).
// Сначала ищет пак пользователя: <packDir>\<имя exe>.png или <packDir>\<AUMID>.png.
class IconLoader {
public:
    using Callback = std::function<void(uint64_t requestId, IconImage image)>;

    ~IconLoader() { stop(); }
    void start(HWND notifyWindow, std::wstring packDir);
    void stop();
    // source: путь к exe/lnk, "aumid:<AUMID>", "thumb:<путь>" (превью файла, нет — его значок) или "ext:.txt" (значок
    // типа файла по расширению), "stock:shield" — щит UAC, "shelf:<путь>" — фото с полки через WIC
    uint64_t request(const std::wstring& source, int size = 256);
    // Вызывать из UI-потока по WM_APP_ICON_READY
    // Drop just this subscriber. Other clients of the same decode keep their result.
    void cancel(uint64_t requestId);
    void deliver(const Callback& cb);

    static IconImage loadNow(const std::wstring& source, int size, const std::wstring& packDir);

private:
    friend struct IconLoaderTestPeer;
    struct Job {
        std::wstring source;
        int size;
        std::vector<uint64_t> ids;
        IconImage image;
    };
    using Entry = std::shared_ptr<Job>;
    struct Queue {
        std::mutex mutex;
        std::condition_variable cv;
        HWND notify = nullptr;
        std::wstring pack;
        std::deque<Entry> jobs;
        Entry active;
        std::deque<Entry> done;
        size_t outstanding = 0, bytes = 0;
        bool busy = false, quit = false;
    };
    static void pump(const std::shared_ptr<Queue>& q);
    std::shared_ptr<Queue> queue_;
    std::unique_ptr<SerialJobs> worker_;
    uint64_t nextId_ = 1;
};

} // namespace tahoe
