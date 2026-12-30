#pragma once
#include "settings/PrefsBuild.h"
namespace tahoe::prefs {
Row effectMotionCard(const Ctx& context,std::string name,std::wstring title,std::wstring detail);
Row closeMotionCard(const Ctx& context);
} // namespace tahoe::prefs
