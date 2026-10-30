// Где у окна чужой программы стоят кнопки «Свернуть / Развернуть / Закрыть»: три способа спросить.
//   1) WM_NCHITTEST — программа сама отвечает «здесь кнопка» (HTCLOSE / HTMINBUTTON / HTMAXBUTTON). Так отвечают окна
//      с рамкой Windows и программы, которые рисуют кнопки сами, но поддерживают макеты прикрепления Windows 11.
//   2) UI Automation — кнопки с именами Close / Minimize / Maximize в дереве специальных возможностей (Electron, CEF).
//   3) DWMWA_CAPTION_BUTTON_BOUNDS — где кнопки рисует сам Windows (только для журнала).
#pragma once
#include <windows.h>

#include <string>

namespace tl {

enum Btn { BtnClose = 0, BtnMin = 1, BtnMax = 2 };

struct Buttons {
    RECT r[3]{};          // экранные координаты в момент опроса
    bool has[3]{};
    bool inferred[3]{};   // не нашли, а достроили по соседней кнопке
    std::wstring source;  // nchittest / uia / none
    RECT extra{};         // ещё закрыть подложкой (кнопки, которые рисует DWM, — по DWMWA_CAPTION_BUTTON_BOUNDS)
    RECT window{};        // GetWindowRect в момент опроса
    RECT frame{};         // видимые края
    double ms = 0;        // сколько длился опрос
    int calls = 0;        // сколько раз спросили программу
    bool any() const { return has[0] || has[1] || has[2]; }
    RECT unionRect() const;
};

Buttons probeHitTest(HWND h);
Buttons probeUia(HWND h, int budgetMs = 2500); // поток — с COM (STA или MTA)
RECT dwmCaptionBounds(HWND h);                  // в координатах окна; пусто — нет
Buttons probeAll(HWND h, bool allowUia = true);
std::wstring describe(const Buttons& b);        // для журнала: кнопки относительно правого верхнего угла окна

} // namespace tl
