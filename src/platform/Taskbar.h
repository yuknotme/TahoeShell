#pragma once
#include "common.h"

namespace tahoe {

// Прячет панель задач Windows и возвращает её обратно.
// Состояние (была ли включена автоскрытие) пишется на диск до изменения — чтобы watchdog
// или `TahoeShell --restore-taskbar` могли всё вернуть даже после падения.
class Taskbar {
public:
    void hide();
    void restore();
    // Explorer мог перезапуститься или сам показать панель — прячем снова.
    void enforceHidden();
    bool isTaskbarWindow(HWND hwnd) const;
    bool hidden() const { return hidden_; }

    // Вернуть панель по сохранённому на диске состоянию (для watchdog / аварийного режима).
    static void restoreFromDisk();
    // Панель всё ещё спрятана нами: состояние на диске есть (рабочий процесс упал или его завершили, не дав вернуть)
    static bool needsRestore();

private:
    static std::wstring statePath();
    static void forEachTaskbar(const std::function<void(HWND)>& fn);
    static void setAutoHide(bool on);
    static bool autoHideEnabled();

    bool hidden_ = false;
};

} // namespace tahoe
