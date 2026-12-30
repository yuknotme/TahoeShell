// Test-only sensors. Run.ps1 appends the original SystemStats method definitions to this stub.
#if !defined(TAHOE_QA_ARGUS) || !defined(TAHOE_QA_STATS)
#error Test configuration only
#endif
#include "platform/SystemStats.h"
#define TLOG(...) ((void)0)
namespace tahoe {
namespace {
struct CpuLoad { float read() const { return .5f; } };
struct GpuLoad { float read(const std::vector<std::wstring>&) const {return -1;} };
struct Gpu {
    std::wstring name;
    std::vector<std::wstring> luidTags;
    bool open() const {return false;}
    float temperature() const {return -1;}
};
struct CpuTemp {
    void retryNow() {}
    float read(bool& missing) { missing=false; return 38.5f; }
};
std::wstring cpuName() {return L"Fixture";}
} // namespace
// namespace tahoe ends in the appended code
