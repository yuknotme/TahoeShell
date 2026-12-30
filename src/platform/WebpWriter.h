#pragma once
#include <cstdint>
#include <span>
#include <vector>

namespace tahoe::shelfops {
std::vector<uint8_t> writeWebp(unsigned width,unsigned height,std::span<const uint8_t> bgra);
}
