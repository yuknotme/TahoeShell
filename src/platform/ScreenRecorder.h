#pragma once
#include "common.h"

namespace tahoe {

// Что записывать (панель снимка в острове → «Записать экран» / «Записать область», как ⌘⇧5 у Mac)
struct RecordRequest {
    HMONITOR monitor = nullptr;  // монитор, на котором область
    RECT monitorRect{};          // где этот монитор на экране (физические точки)
    RECT rect{};                 // что записывать: экран, физические точки, целиком внутри monitorRect
    std::wstring path;           // файл .mp4 или .gif — создаётся заново
    bool gif = false;            // GIF без звука (для чатов) вместо MP4
    bool cursor = true;          // указатель мыши в записи
    bool systemAudio = true;     // MP4: звук компьютера (то, что слышно в колонках)
    bool microphone = false;     // MP4: микрофон по умолчанию, подмешанный к звуку компьютера
    UINT fps = 30;               // MP4: не чаще стольких кадров в секунду
    UINT gifFps = 15;            // GIF: не чаще стольких кадров в секунду
    UINT gifMaxWidth = 960;      // GIF шире — уменьшается (пропорционально)
};

// Чем кончилось — PostMessage(notify, WM_APP_RECORD_DONE, 0, (LPARAM)new RecordResult)
struct RecordResult {
    std::wstring path;
    bool ok = false;
    bool limited = false;        // кодировщик отстал или система приостанавливалась
    bool cancelled = false;      // cancel(): файла нет
    std::wstring error;          // что не вышло — по-русски (журнал)
    double seconds = 0;          // длина записи
    UINT width = 0, height = 0;  // размер кадра в файле
};

// Запись экрана в файл: Windows.Graphics.Capture монитора (окна с WDA_EXCLUDEFROMCAPTURE в запись не попадают — остров) →
// вырезка области → Media Foundation (H.264 + AAC в MP4) или WIC (GIF). Всё — в своих потоках и со своим устройством D3D:
// поток интерфейса не ждёт ни кадров, ни кодировщика. Реализация — platform/ScreenRecorder.cpp
class ScreenRecorder {
public:
    ScreenRecorder();
    ~ScreenRecorder();
    ScreenRecorder(const ScreenRecorder&) = delete;
    ScreenRecorder& operator=(const ScreenRecorder&) = delete;

    // Начать запись. false — сразу не вышло (error — почему, по-русски); тогда сообщения не будет
    bool start(const RecordRequest& req, HWND notify, std::wstring* error = nullptr);
    void stop();          // закончить и дописать файл (в фоне); результат — сообщением WM_APP_RECORD_DONE
    void cancel();        // закончить без файла (недописанный файл удаляется); результат — сообщением с cancelled
    // Закончить и дождаться, пока файл допишется (не дольше timeoutMs): выход оболочки во время записи — запись не пропадает
    void finish(DWORD timeoutMs);
    std::unique_ptr<RecordResult> takeResult();
    bool busy() const;
    bool running() const; // идёт (от start до stop/cancel)
    double elapsed() const; // секунд с начала записи (0 — не идёт)

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace tahoe
