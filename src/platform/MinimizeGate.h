#pragma once
#include "common.h"

namespace tahoe {

// Шлюз крючка сворачивания (hook/: TahoeHook.dll в программах, их ставят TahoeHookHost-ы). Окно-сообщение в потоке окон:
// крючок в программе спрашивает его перед сворачиванием окна и ждёт ответа — оболочка ставит картинку окна на его место,
// пока окно ещё на экране (hook/MinimizeHook.cpp, ответы — hook/HookProtocol.h). Помощники: обычные программы — 64- и
// 32-битный (запускает шлюз), программы администратора — задание планировщика с наивысшими правами (создаётся один раз,
// с подтверждением Windows: installElevated)
class MinimizeGate {
public:
    // onMinimizing(окно, сворачивает другой процесс) → ответ крючку (tahoehook::Reply)
    bool create(std::function<LRESULT(HWND, bool)> onMinimizing);
    // Окно вот-вот появится или исчезнет: (окно, tahoehook::Transition) → ответ крючку (ui/WindowTransition)
    std::function<LRESULT(HWND, LPARAM)> onTransition;
    // Сочетание снимка экрана над окном администратора — от помощника администратора (hook/HookProtocol.h, kCaptureKeyMessage):
    // (что, VK) — как WM_APP_CAPTURE_KEY. setCaptureFlags — что ему брать (tahoehook::CaptureFlags, свойство шлюза)
    std::function<void(WPARAM, LPARAM)> onCaptureKey;
    void setCaptureFlags(UINT_PTR flags);
    void setResizeAnimation(bool on);
    // Заряд трекпада Apple — от помощника администратора (HookProtocol.h, kBatteryMessage): requestBattery просит,
    // onBattery(заряд 0…100 или −1 — трекпада нет, tahoehook::BatterySource) — ответ. Помощника нет — ответа не будет
    std::function<void(int, int)> onBattery;
    void requestBattery();
    void destroy();
    void startHosts();                  // помощники (обычные; и администратора — если его задание создано)
    static bool elevatedInstalled();    // задание помощника администратора есть
    static bool installElevated(bool on); // создать или убрать задание (спросит Windows — права администратора)
    // Крючок на поток своего процесса (--genie-lab: окно лаборатории в своём потоке) — как у программ
    bool hookThread(DWORD tid);
    void unhookThread(DWORD tid);

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    HWND hwnd_ = nullptr;
    UINT message_ = 0, transition_ = 0, captureKey_ = 0, battery_ = 0;
    HANDLE batteryRequest_ = nullptr;
    UINT_PTR captureFlags_ = 0;
    std::function<LRESULT(HWND, bool)> onMinimizing_;
    HMODULE dll_ = nullptr;
    struct OwnHooks {
        HHOOK cbt = nullptr, wnd = nullptr;
    };
    std::unordered_map<DWORD, OwnHooks> own_;
};

} // namespace tahoe
