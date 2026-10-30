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
    // [M] Бета-тестер: Windows «откатывает» автоскрытие панели задач — и строка меню и Dock ломаются. Спрятанная окном
    // панель без автоскрытия снова держит место внизу экрана (замер: рабочая область до 1032 вместо 1080 — развёрнутые
    // окна не доходят до низа, резервы строки меню и Dock пересчитываются). Пока панель спрятана нами, автоскрытие —
    // наше: выключил его кто угодно (Windows, «Параметры», другая программа) — включаем снова. why — для журнала.
    // Не чаще kMaxReapply раз в минуту: если его выключают снова и снова (политика), не воюем — пишем в журнал
    void enforceAutoHide(const char* why);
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
    std::vector<ULONGLONG> reapplied_; // когда включали автоскрытие снова (за последнюю минуту)
};

} // namespace tahoe
