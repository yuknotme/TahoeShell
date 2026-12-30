#pragma once
#include "common.h"
#include <array>
#include <dxgi1_4.h>
#include <psapi.h>

namespace tahoe {

// A snapshot of the shell process only. No window names, paths, user data,
// shared buffers or persistent timers. Wire values are unsigned and offset
// by 1 so the normal DefWindowProc result 0 means an older shell.
struct RuntimeMetrics {
    enum Field : size_t {
        Version, WorkingKiB, PrivateKiB, Handles, Gdi, User, GpuLocalKiB, GpuSharedKiB,
        CpuTenths, IntervalMs, Captures, Waiting, BufferKiB, Listener, Count
    };
    static constexpr WPARAM signature = 0x54483282;
    static constexpr uint32_t missing = 0x7ffffffe;
    std::array<uint32_t,Count> data{};
    RuntimeMetrics() { data.fill(missing); }
    uint32_t operator[](Field field) const { return data[field]; }
    LRESULT result(WPARAM token,LPARAM field) const {
        if (token!=signature || field<0 || field>=Count) return 0;
        return (LRESULT)data[size_t(field)]+1;
    }
    static RuntimeMetrics read(HWND app) {
        RuntimeMetrics out;
        if (!app) return out;
        auto start=GetTickCount64();
        for (size_t i=0;i<Count;i++) {
            DWORD_PTR n=0;
            const auto elapsed=GetTickCount64()-start;
            if (elapsed>=160 || !SendMessageTimeoutW(app,WM_APP_RUNTIME,signature,LPARAM(i),
                    SMTO_ABORTIFHUNG|SMTO_BLOCK|SMTO_ERRORONEXIT,UINT(160-elapsed),&n) ||
                !n || n>missing+1u) return {};
            out.data[i]=uint32_t(n-1);
        }
        return out;
    }
};

class RuntimeSampler {
    RuntimeMetrics value_;
    ULONGLONG at_=0,cpuAt_=0,cpuTicks_=0;
    static ULONGLONG ticks(FILETIME time) {return (ULONGLONG(time.dwHighDateTime)<<32)|time.dwLowDateTime;}
public:
    const RuntimeMetrics& sample(IDXGIDevice* device,int version,size_t active,size_t queued,uint64_t buffers,unsigned listener) {
        const auto now=GetTickCount64();
        if (at_ && now-at_<250) return value_;
        at_=now;
        using M=RuntimeMetrics;
        value_={};
        auto& v=value_.data;
        v[M::Version]=uint32_t(version);
        v[M::Captures]=uint32_t(active);
        v[M::Waiting]=uint32_t(queued);
        v[M::BufferKiB]=uint32_t(buffers/1024);
        v[M::Listener]=listener;
        HANDLE self=GetCurrentProcess();
        PROCESS_MEMORY_COUNTERS_EX mem{};
        mem.cb=sizeof(mem);
        if (GetProcessMemoryInfo(self,reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem),sizeof(mem))) {
            v[M::WorkingKiB]=uint32_t(mem.WorkingSetSize/1024);
            v[M::PrivateKiB]=uint32_t(mem.PrivateUsage/1024);
        }
        DWORD handles=0;
        if (GetProcessHandleCount(self,&handles)) v[M::Handles]=handles;
        v[M::Gdi]=GetGuiResources(self,GR_GDIOBJECTS);
        v[M::User]=GetGuiResources(self,GR_USEROBJECTS);
        FILETIME birth{},end{},kernel{},user{};
        if (GetProcessTimes(self,&birth,&end,&kernel,&user)) {
            const auto cpu=ticks(kernel)+ticks(user);
            if (cpuAt_ && now>cpuAt_ && cpu>=cpuTicks_) {
                const auto cores=std::max<DWORD>(1,GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
                v[M::IntervalMs]=uint32_t(std::min<ULONGLONG>(now-cpuAt_,M::missing-1));
                v[M::CpuTenths]=uint32_t(std::min(1000.,.5+double(cpu-cpuTicks_)/(10.*double(now-cpuAt_)*cores)));
            }
            cpuAt_=now;
            cpuTicks_=cpu;
        }
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIAdapter3> info;
        if (device && SUCCEEDED(device->GetAdapter(&adapter)) && adapter && SUCCEEDED(adapter.As(&info)) && info) {
            DXGI_QUERY_VIDEO_MEMORY_INFO bytes{};
            if (SUCCEEDED(info->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&bytes)))
                v[M::GpuLocalKiB]=uint32_t(bytes.CurrentUsage/1024);
            if (SUCCEEDED(info->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL,&bytes)))
                v[M::GpuSharedKiB]=uint32_t(bytes.CurrentUsage/1024);
        }
        return value_;
    }
};
} // namespace tahoe
