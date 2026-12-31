#pragma once
#include "common.h"
namespace tahoe::finder {
struct Options {
    std::wstring configDir, shaderDir;
    std::wstring path,instance;
    std::wstring appearance,lang;
    float uiScale=0;
};
int run(const Options& options);
} // namespace tahoe::finder
