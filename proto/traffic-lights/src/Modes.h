// Режимы прототипа (traffic-lights.exe --help — список)
#pragma once
#include "Overlay.h"

#include <string>

namespace tl {

struct LagOptions {
    std::wstring target = L"helper"; // helper — своё окно-испытуемое с рамкой Windows; иначе имя exe программы
    std::wstring outDir = L".";
    Side side = Side::Right;
    double speed = 1500;             // пикс/с
    bool vblank = true;              // шаг сдвига — на каждом обновлении экрана (иначе раз в 1 мс, как мышь)
    int cycles = 2;                  // туда-обратно
    int range = 600;                 // на сколько пикселей ездит окно
    bool child = false;
    bool hookGlobal = true;
    bool follow = true;
    bool realDrag = false;           // настоящее перетаскивание мышью (SendInput) — двигает курсор пользователя!
};

int runHelper(const std::wstring& mapName, int x, int y, int w, int h);
int runLagTest(const LagOptions& o);
int runClickTest(const std::wstring& outDir); // настоящей мышью — двигает курсор пользователя (возвращает на место)

} // namespace tl
