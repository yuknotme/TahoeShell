#pragma once
#include "common.h"

namespace tahoe::inputlang {

// У редактора фокус иногда принадлежит дочернему окну другого потока.
struct Target {
    HWND window = nullptr;
    DWORD thread = 0;
    HKL layout = nullptr;
};
struct Choice {
    HKL layout = nullptr;
    std::wstring label, name;
};
Target foreground();
std::wstring languageCode(HKL layout);
std::vector<Choice> installed();
std::wstring labelFor(HKL layout);
bool select(const Target& target, HKL layout);

} // namespace tahoe::inputlang
