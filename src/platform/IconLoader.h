#pragma once
#include "common.h"

#include <condition_variable>
#include <deque>
#include <thread>

namespace tahoe {

struct IconImage {
    int width = 0, height = 0;
    std::vector<uint8_t> pixels; // BGRA, премультиплицированная альфа, сверху вниз
    bool fromPack = false;       // иконка из пака пользователя — рисуем как есть, без подложки
    bool valid() const { return width > 0 && height > 0; }
};

// Загружает иконки 256 px в отдельном STA-потоке (шелл-расширения иконок могут быть медленными).
// Сначала ищет пак пользователя: <packDir>\<имя exe>.png или <packDir>\<AUMID>.png.
class IconLoader {
public:
    using Callback = std::function<void(uint64_t requestId, IconImage image)>;

    void start(HWND notifyWindow, std::wstring packDir);
    void stop();
    // source: путь к exe/lnk, "aumid:<AUMID>", "thumb:<путь>" (превью файла, нет — его значок) или "ext:.txt" (значок
    // типа файла по расширению), "stock:shield" — щит UAC, "shelf:<путь>" — фото с полки через WIC
    uint64_t request(const std::wstring& source, int size = 256);
    // Вызывать из UI-потока по WM_APP_ICON_READY
    void deliver(const Callback& cb);

    static IconImage loadNow(const std::wstring& source, int size, const std::wstring& packDir);

private:
    struct Job { uint64_t id; std::wstring source; int size; };
    void worker();

    HWND notify_ = nullptr;
    std::wstring packDir_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    std::vector<std::pair<uint64_t, IconImage>> done_;
    uint64_t nextId_ = 1;
    bool quit_ = false;
};

} // namespace tahoe
