// Общее для прототипа: журнал, время, сведения об окнах чужих программ, отбор окон для светофора.
#pragma once
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace tl {

void logInit(const std::wstring& path);
void logf(const wchar_t* fmt, ...);

double nowMs();                    // мс от запуска (QPC)
double qpcToMs(int64_t qpc);       // отметка QPC → те же мс
int64_t qpcNow();

std::wstring exeOfWindow(HWND h, DWORD* pid = nullptr);
std::wstring baseName(const std::wstring& path);
std::wstring lower(std::wstring s);
std::wstring classOf(HWND h);
std::wstring titleOf(HWND h);
bool isCloaked(HWND h);
RECT frameBounds(HWND h);          // видимые края окна (без невидимой рамки изменения размера)
bool isElevated(DWORD pid);        // программа администратора: сообщения ей из обычного процесса не доходят (UIPI)
bool coversMonitor(HWND h);        // окно во весь монитор без рамки — полноэкранный режим

struct Filter {
    std::vector<std::wstring> only; // имена exe строчными (пусто — все)
    bool allowGames = false;
};
// nullptr — окно подходит для светофора; иначе причина, почему нет
const wchar_t* skipReason(HWND h, const Filter& f);

struct Color { float r = 0, g = 0, b = 0, a = 1; };
float luma(Color c);
Color mix(Color a, Color b, float t);

} // namespace tl
