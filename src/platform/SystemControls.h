#pragma once
#include "common.h"

// Действия Windows для элементов управления Tahoe (ui/Controls): экран и сеанс, питание, универсальный доступ,
// раскладка окон. Только документированные функции Windows и её стандартные сочетания клавиш.
namespace tahoe::sys {

// Экран и сеанс
bool lockScreen();                      // «Заблокировать экран»
bool startScreenSaver();                // заставка из настроек Windows; не выбрана — «Мистификатор»
void displaySleep(HWND appWindow);      // мониторы — в сон (после отпускания кнопки мыши, иначе она их разбудит)
bool switchUser();                      // экран входа, сеанс продолжает работать (как «Сменить пользователя» в «Пуске»)
std::wstring userDisplayName();

// Питание
struct PowerState {
    bool hasBattery = false;
    bool onAC = true;
    bool charging = false;
    bool saver = false;                 // «Экономия заряда» Windows
    int percent = -1;                   // < 0 — нет батареи
};
PowerState powerState();
struct PowerPlan {
    GUID guid{};
    std::wstring name;
    bool active = false;
};
std::vector<PowerPlan> powerPlans();    // схемы электропитания Windows («Сбалансированная», «Высокая производительность»…)
bool setPowerPlan(const GUID& guid);

// Универсальный доступ
bool processRunning(const wchar_t* exeName); // процесс с таким именем exe есть (без учёта регистра)
bool magnifierOn();
void setMagnifier(bool on);             // экранная лупа Windows
bool narratorOn();
void toggleNarrator();                  // экранный диктор: Win+Ctrl+Enter
bool onscreenKeyboardOn();
void setOnscreenKeyboard(bool on);
bool liveCaptionsOn();
void toggleLiveCaptions();              // живые субтитры: Win+Ctrl+L
bool colorFiltersOn();
bool toggleColorFilters();              // false — сочетание Win+Ctrl+C выключено в настройках (тогда — открыть настройки)
bool stickyKeysOn();
void setStickyKeys(bool on);

// Окна: раскладка как «Окна-плитки» в macOS — окна верхнего уровня (верхнее первым) по половинам и четвертям
// рабочей области монитора, на котором верхнее окно
enum class TileLayout { LeftRight, Quarters, LeftQuarters };
int tileWindows(TileLayout layout);     // сколько окон разложено
std::vector<HWND> visibleWindowsInZOrder(HMONITOR monitor);

// Приложения
bool packagedAppInstalled(const wchar_t* aumid);
void openPrintQueue();                  // очередь печати принтера по умолчанию, иначе — «Принтеры и сканеры»

} // namespace tahoe::sys
