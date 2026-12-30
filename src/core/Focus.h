#pragma once
#include <chrono>
#include <cmath>
#include <cstdint>

namespace tahoe::focus {
// UTC, в секундах. В отличие от GetTickCount64, переживает сон и перезагрузку.
inline constexpr const char* key = "theme.island.focusUntil";
inline constexpr int64_t forever = -1;
inline int64_t now() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}
inline int64_t parse(double value) {
    if (!std::isfinite(value) || value < -1 || value > 253402300799.0 || std::floor(value) != value) return 0;
    return static_cast<int64_t>(value);
}
inline bool active(int64_t until, int64_t at = now()) { return until == forever || until > at; }
inline int64_t afterMinutes(int minutes, int64_t at = now()) {
    if (minutes <= 0) return minutes == forever ? forever : 0;
    return at + 60LL * minutes;
}
} // namespace tahoe::focus
