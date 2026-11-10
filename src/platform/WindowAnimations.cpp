#include "platform/WindowAnimations.h"
#include "core/Log.h"
#include "core/Paths.h"

namespace tahoe::winanim {

namespace {

std::vector<HWND> g_still;  // окна администратора, которым анимации Windows сейчас не нужны
bool g_taken = false;       // общий переключатель выключили мы (у пользователя он был включён)

std::wstring markerPath() { return appDataDir() + L"\\animations-off"; }

bool globalOn() {
    ANIMATIONINFO a{sizeof(a)};
    return SystemParametersInfoW(SPI_GETANIMATION, sizeof(a), &a, 0) && a.iMinAnimate != 0;
}

void setGlobal(bool on) {
    ANIMATIONINFO a{sizeof(a)};
    a.iMinAnimate = on ? 1 : 0;
    // Без SPIF_UPDATEINIFILE: только до выхода из Windows, профиль пользователя не меняется
    SystemParametersInfoW(SPI_SETANIMATION, sizeof(a), &a, 0);
}

void apply() {
    std::erase_if(g_still, [](HWND w) { return !IsWindow(w); });
    const bool want = !g_still.empty();
    if (want && !g_taken) {
        if (!globalOn()) return; // у пользователя анимация и так выключена — нечего возвращать
        // Отметка — раньше переключения: упадём между ними — сторож вернёт
        HANDLE f = CreateFileW(markerPath().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        setGlobal(false);
        g_taken = true;
        TLOG("winanim: Windows minimize animation off for an administrator's window");
    } else if (!want && g_taken) {
        setGlobal(true);
        g_taken = false;
        DeleteFileW(markerPath().c_str());
        TLOG("winanim: Windows minimize animation back on");
    }
}

} // namespace

void setForWindow(HWND w, bool animate) {
    // Сначала — убрать окна, которых уже нет. Раньше чистка была только в apply(), а до него вызов для мёртвого
    // окна или для обычного (атрибут DWM удался) не доходил: закрытое окно администратора оставалось в списке,
    // и анимация сворачивания Windows была выключена до выхода оболочки
    if (g_taken) apply();
    if (!w || !IsWindow(w)) return;
    const BOOL off = animate ? FALSE : TRUE;
    const bool known = std::find(g_still.begin(), g_still.end(), w) != g_still.end();
    if (SUCCEEDED(DwmSetWindowAttribute(w, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof(off))) && !known) return;
    if (animate) std::erase(g_still, w);
    else if (!known) g_still.push_back(w);
    apply();
}

void releaseAll() {
    g_still.clear();
    apply();
}

void restoreFromDisk() {
    if (GetFileAttributesW(markerPath().c_str()) == INVALID_FILE_ATTRIBUTES) return;
    setGlobal(true);
    DeleteFileW(markerPath().c_str());
}

} // namespace tahoe::winanim
