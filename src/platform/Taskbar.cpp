#include "platform/Taskbar.h"
#include "core/Config.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "platform/TrayHost.h"

namespace tahoe {

std::wstring Taskbar::statePath() { return appDataDir() + L"\\taskbar-state.txt"; }

void Taskbar::forEachTaskbar(const std::function<void(HWND)>& fn) {
    if (HWND primary = TrayHost::explorerTray()) fn(primary); // не наше окно-«трей»
    HWND h = nullptr;
    while ((h = FindWindowExW(nullptr, h, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) fn(h);
}

bool Taskbar::autoHideEnabled() {
    APPBARDATA abd{sizeof(abd)};
    return (SHAppBarMessage(ABM_GETSTATE, &abd) & ABS_AUTOHIDE) != 0;
}

void Taskbar::setAutoHide(bool on) {
    APPBARDATA abd{sizeof(abd)};
    abd.hWnd = TrayHost::explorerTray();
    abd.lParam = on ? ABS_AUTOHIDE : ABS_ALWAYSONTOP;
    SHAppBarMessage(ABM_SETSTATE, &abd);
}

void Taskbar::hide() {
    if (hidden_) return;
    // Если состояние уже на диске (прошлый запуск упал) — исходное значение берём оттуда.
    if (!fileExists(statePath())) {
        bool wasAutoHide = autoHideEnabled();
        writeFileUtf8(statePath(), wasAutoHide ? "autohide=1\n" : "autohide=0\n");
    }
    // Автоскрытие освобождает рабочую область, которую панель держала снизу.
    setAutoHide(true);
    forEachTaskbar([](HWND h) { ShowWindow(h, SW_HIDE); });
    hidden_ = true;
    TLOG("taskbar: hidden");
}

void Taskbar::enforceHidden() {
    if (!hidden_) return;
    forEachTaskbar([](HWND h) {
        if (IsWindowVisible(h)) ShowWindow(h, SW_HIDE);
    });
}

void Taskbar::enforceAutoHide(const char* why) {
    constexpr size_t kMaxReapply = 5;
    if (!hidden_ || autoHideEnabled()) return;
    const ULONGLONG now = GetTickCount64();
    std::erase_if(reapplied_, [now](ULONGLONG t) { return now - t > 60000; });
    if (reapplied_.size() >= kMaxReapply) {
        if (reapplied_.size() == kMaxReapply) TLOG("taskbar: auto-hide keeps being turned off (%s) - leaving it for now", why);
        reapplied_.push_back(now); // одна строка в журнал, а не на каждое событие
        return;
    }
    reapplied_.push_back(now);
    setAutoHide(true);
    forEachTaskbar([](HWND h) {
        if (IsWindowVisible(h)) ShowWindow(h, SW_HIDE);
    });
    TLOG("taskbar: auto-hide was turned off (%s) - on again: %s", why, autoHideEnabled() ? "ok" : "failed");
}

bool Taskbar::isTaskbarWindow(HWND hwnd) const {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) return false;
    wchar_t cls[64];
    if (!GetClassNameW(hwnd, cls, (int)std::size(cls))) return false;
    return wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}

void Taskbar::restore() {
    if (!hidden_) return;
    // «Больше не прячем» — до возврата: Проводник в ответ на выключение автоскрытия рассылает WM_SETTINGCHANGE, и оно может
    // прийти прямо внутри ABM_SETSTATE (поток ждёт ответа и разбирает присланное). Пока hidden_ был true, обработчик
    // (enforceAutoHide) включал автоскрытие обратно — после выхода панель задач оставалась с автоскрытием
    hidden_ = false;
    restoreFromDisk();
}

bool Taskbar::needsRestore() { return fileExists(statePath()); }

void Taskbar::restoreFromDisk() {
    bool ok = false;
    std::string saved = readFileUtf8(statePath(), &ok);
    bool wasAutoHide = ok && saved.find("autohide=1") != std::string::npos;
    // Файла состояния нет — автоскрытие включали не мы (панель уже вернули или ещё не прятали): его не трогаем, только
    // показываем окна. Раньше тут оно выключалось «по умолчанию»: падение после возврата панели или --restore-taskbar
    // при закрытой оболочке отнимали у пользователя его собственное автоскрытие (и новая оболочка запоминала «выключено»)
    if (ok) setAutoHide(wasAutoHide);
    // Поверх всех — обратно: пока работал TahoeShell, окно панели опускалось вниз (см. TrayHost::ensureFirst)
    forEachTaskbar([](HWND h) {
        ShowWindow(h, SW_SHOWNA);
        SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    });
    DeleteFileW(statePath().c_str());
    TLOG("taskbar: restored (autohide=%d)", wasAutoHide);
}

} // namespace tahoe
