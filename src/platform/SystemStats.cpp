#include "platform/SystemStats.h"
#include "core/Log.h"

#include <winternl.h>
#include <d3dkmthk.h>
#include <dxgi1_6.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <wbemidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cwctype>

namespace tahoe {

using Microsoft::WRL::ComPtr;

namespace {

std::wstring cpuName() {
    wchar_t buf[256] = {};
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", RRF_RT_REG_SZ,
                     nullptr, buf, &size) != ERROR_SUCCESS)
        return {};
    std::wstring s = buf;
    // «13th Gen Intel(R) Core(TM) i5-13600KF» → без «(R)», «(TM)» и лишних пробелов
    for (const wchar_t* junk : {L"(R)", L"(TM)", L"(tm)", L"(r)"})
        for (size_t at; (at = s.find(junk)) != std::wstring::npos;) s.erase(at, wcslen(junk));
    size_t a = s.find_first_not_of(L' '), b = s.find_last_not_of(L' ');
    return a == std::wstring::npos ? std::wstring{} : s.substr(a, b - a + 1);
}

// Загрузка процессора по разнице GetSystemTimes (время простоя — в том числе внутри времени ядра)
class CpuLoad {
public:
    float read() {
        FILETIME idle, kernel, user;
        if (!GetSystemTimes(&idle, &kernel, &user)) return -1;
        auto u64 = [](FILETIME f) { return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime; };
        const uint64_t i = u64(idle), t = u64(kernel) + u64(user);
        float v = -1;
        if (lastTotal_ && t > lastTotal_) v = 1.0f - (float)(i - lastIdle_) / (float)(t - lastTotal_);
        lastIdle_ = i;
        lastTotal_ = t;
        return v < 0 ? v : std::clamp(v, 0.0f, 1.0f);
    }

private:
    uint64_t lastIdle_ = 0, lastTotal_ = 0;
};

// Видеокарта: та, у которой больше всего своей памяти (дискретная, а не встроенная), — имя, LUID, температура (D3DKMT)
class Gpu {
public:
    bool open() {
        ComPtr<IDXGIFactory1> f;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return false;
        SIZE_T best = 0;
        ComPtr<IDXGIAdapter1> a;
        for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i, a.Reset()) {
            DXGI_ADAPTER_DESC1 d{};
            if (FAILED(a->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
            if (d.DedicatedVideoMemory < best && !name.empty()) continue;
            best = d.DedicatedVideoMemory;
            name = d.Description;
            luid = d.AdapterLuid;
            vendor = d.VendorId;
            device = d.DeviceId;
        }
        if (name.empty()) return false;
        D3DKMT_OPENADAPTERFROMLUID o{};
        o.AdapterLuid = luid;
        if (D3DKMTOpenAdapterFromLuid(&o) == 0) handle_ = o.hAdapter;
        // Счётчики движков этой видеокарты: «pid_…_luid_0x00000000_0x0000f63e_phys_0_eng_N_engtype_3D». [M] 27.10.2026:
        // LUID в счётчиках — строчными буквами, и он не тот, что у DXGI (DXGI 0x1b1f1, счётчики 0x0f63e — одна и та же
        // RTX 4060 Ti: у видеокарты в Windows несколько LUID, адрес на шине PCI — только у одного из них). Поэтому — все
        // LUID с теми же кодами производителя и модели PCI, что у видеокарты DXGI
        auto tagOf = [](LUID l) {
            wchar_t tag[64];
            swprintf_s(tag, L"luid_0x%08x_0x%08x", (unsigned)l.HighPart, (unsigned)l.LowPart);
            return std::wstring(tag);
        };
        luidTags.push_back(tagOf(luid));
        {
            D3DKMT_ENUMADAPTERS2 e{};
            if (D3DKMTEnumAdapters2(&e) == 0 && e.NumAdapters) {
                std::vector<D3DKMT_ADAPTERINFO> all(e.NumAdapters);
                e.pAdapters = all.data();
                if (D3DKMTEnumAdapters2(&e) == 0)
                    for (ULONG i = 0; i < e.NumAdapters; ++i) {
                        D3DKMT_QUERY_DEVICE_IDS ids{};
                        D3DKMT_QUERYADAPTERINFO q{};
                        q.hAdapter = all[i].hAdapter;
                        q.Type = KMTQAITYPE_PHYSICALADAPTERDEVICEIDS;
                        q.pPrivateDriverData = &ids;
                        q.PrivateDriverDataSize = sizeof(ids);
                        if (D3DKMTQueryAdapterInfo(&q) == 0 && ids.DeviceIds.VendorID == vendor && ids.DeviceIds.DeviceID == device) {
                            const std::wstring t = tagOf(all[i].AdapterLuid);
                            if (std::find(luidTags.begin(), luidTags.end(), t) == luidTags.end()) luidTags.push_back(t);
                        }
                        D3DKMT_CLOSEADAPTER c{all[i].hAdapter};
                        D3DKMTCloseAdapter(&c);
                    }
            }
        }
        return true;
    }
    ~Gpu() {
        if (handle_) {
            D3DKMT_CLOSEADAPTER c{handle_};
            D3DKMTCloseAdapter(&c);
        }
    }
    float temperature() const {
        if (!handle_) return -1;
        D3DKMT_ADAPTER_PERFDATA pd{};
        D3DKMT_QUERYADAPTERINFO q{};
        q.hAdapter = handle_;
        q.Type = KMTQAITYPE_ADAPTERPERFDATA;
        q.pPrivateDriverData = &pd;
        q.PrivateDriverDataSize = sizeof(pd);
        if (D3DKMTQueryAdapterInfo(&q) != 0 || pd.Temperature == 0) return -1;
        return pd.Temperature / 10.0f;
    }
    std::wstring name;
    std::vector<std::wstring> luidTags; // «luid_0x…_0x…» всех LUID этой видеокарты (счётчики PDH)
    LUID luid{};
    UINT vendor = 0, device = 0; // коды PCI

private:
    D3DKMT_HANDLE handle_ = 0;
};

// Загрузка видеокарты — как в Диспетчере задач: по каждому движку (3D, копирование, кодирование видео…) — сумма всех
// процессов, загрузка видеокарты — самый занятый движок. [M] Только 3D не видела, например, запись экрана NVIDIA
// (кодировщик видео — 29 %, 3D — единицы процентов)
class GpuLoad {
public:
    ~GpuLoad() {
        if (query_) PdhCloseQuery(query_);
    }
    float read(const std::vector<std::wstring>& luidTags) {
        if (!query_) {
            if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS ||
                PdhAddEnglishCounterW(query_, L"\\GPU Engine(*)\\Utilization Percentage", 0, &counter_) != ERROR_SUCCESS) {
                if (query_) PdhCloseQuery(query_);
                query_ = nullptr;
                return -1;
            }
            PdhCollectQueryData(query_); // первый замер — точка отсчёта
            return -1;
        }
        if (PdhCollectQueryData(query_) != ERROR_SUCCESS) return -1;
        DWORD bytes = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(counter_, PDH_FMT_DOUBLE, &bytes, &count, nullptr) != PDH_MORE_DATA) return -1;
        buf_.resize(bytes);
        auto* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)buf_.data();
        if (PdhGetFormattedCounterArrayW(counter_, PDH_FMT_DOUBLE, &bytes, &count, items) != ERROR_SUCCESS) return -1;
        // Движок — имя без «pid_N_» в начале; суммы по движкам, ответ — самая большая
        std::vector<std::pair<std::wstring, double>> engines;
        for (DWORD i = 0; i < count; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA) continue;
            std::wstring name = items[i].szName;
            std::transform(name.begin(), name.end(), name.begin(), ::towlower);
            const size_t at = name.find(L"luid_");
            if (at == std::wstring::npos) continue;
            if (!luidTags.empty() && std::none_of(luidTags.begin(), luidTags.end(), [&](const std::wstring& t) {
                    return name.compare(at, t.size(), t) == 0;
                }))
                continue;
            name.erase(0, at);
            auto it = std::find_if(engines.begin(), engines.end(), [&](const auto& e) { return e.first == name; });
            if (it == engines.end()) engines.emplace_back(std::move(name), items[i].FmtValue.doubleValue);
            else it->second += items[i].FmtValue.doubleValue;
        }
        double best = 0;
        for (const auto& e : engines) best = std::max(best, e.second);
        return std::clamp((float)(best / 100.0), 0.0f, 1.0f);
    }

private:
    PDH_HQUERY query_ = nullptr;
    PDH_HCOUNTER counter_ = nullptr;
    std::vector<BYTE> buf_;
};

// Температура процессора из LibreHardwareMonitor (если запущен): его WMI. Нет — повтор подключения раз в 30 с
class LhmCpuTemp {
public:
    float read() {
        const ULONGLONG now = GetTickCount64();
        if (!svc_ && now < retryAt_) return -1;
        if (!svc_ && !connect()) {
            retryAt_ = now + 30000;
            return -1;
        }
        ComPtr<IEnumWbemClassObject> items;
        BSTR lang = SysAllocString(L"WQL"), q = SysAllocString(L"SELECT Name, Value, Parent FROM Sensor WHERE SensorType='Temperature'");
        const HRESULT hr = svc_->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &items);
        SysFreeString(lang);
        SysFreeString(q);
        if (FAILED(hr)) { // программу закрыли — подключиться заново позже
            svc_.Reset();
            retryAt_ = now + 30000;
            return -1;
        }
        float best = -1;
        int rank = 0;
        for (;;) {
            ComPtr<IWbemClassObject> o;
            ULONG n = 0;
            if (items->Next(2000, 1, &o, &n) != WBEM_S_NO_ERROR || !n) break;
            VARIANT name, value, parent;
            VariantInit(&name);
            VariantInit(&value);
            VariantInit(&parent);
            o->Get(L"Name", 0, &name, nullptr, nullptr);
            o->Get(L"Value", 0, &value, nullptr, nullptr);
            o->Get(L"Parent", 0, &parent, nullptr, nullptr);
            const std::wstring nm = name.vt == VT_BSTR ? name.bstrVal : L"", pr = parent.vt == VT_BSTR ? parent.bstrVal : L"";
            float v = value.vt == VT_R4 ? value.fltVal : value.vt == VT_R8 ? (float)value.dblVal : -1;
            VariantClear(&name);
            VariantClear(&value);
            VariantClear(&parent);
            if (pr.find(L"cpu") == std::wstring::npos || v <= 0) continue;
            // Лучше всего — «CPU Package» (Intel), «Core (Tctl/Tdie)» (AMD); иначе — самый горячий датчик процессора
            const int r = nm == L"CPU Package" || nm == L"Core (Tctl/Tdie)" ? 3 : nm.find(L"Core Max") != std::wstring::npos ? 2 : 1;
            if (r > rank || (r == rank && v > best)) {
                rank = r;
                best = v;
            }
        }
        return best;
    }

private:
    bool connect() {
        ComPtr<IWbemLocator> locator;
        if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&locator)))) return false;
        BSTR ns = SysAllocString(L"ROOT\\LibreHardwareMonitor");
        const HRESULT hr = locator->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc_);
        SysFreeString(ns);
        if (FAILED(hr)) {
            svc_.Reset();
            return false;
        }
        CoSetProxyBlanket(svc_.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr,
                          EOAC_NONE);
        return true;
    }
    ComPtr<IWbemServices> svc_;
    ULONGLONG retryAt_ = 0;
};

} // namespace

void SystemStats::start(HWND notify) {
    notify_ = notify;
    thread_ = std::thread([this] { worker(); });
}

void SystemStats::stop() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void SystemStats::setActive(bool active) {
    {
        std::lock_guard lock(mutex_);
        if (active_ == active) return;
        active_ = active;
    }
    cv_.notify_all();
}

void SystemStats::setInterval(float seconds) {
    std::lock_guard lock(mutex_);
    interval_ = std::clamp(seconds, 0.5f, 60.0f);
}

SystemStatsSample SystemStats::sample() const {
    std::lock_guard lock(mutex_);
    return sample_;
}

void SystemStats::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell SystemStats");
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED); // WMI LibreHardwareMonitor
    CpuLoad cpu;
    GpuLoad gpuLoad;
    LhmCpuTemp cpuTemp;
    Gpu gpu;
    const bool hasGpu = gpu.open();
    const std::wstring cpuNm = cpuName();
    {
        std::lock_guard lock(mutex_);
        sample_.cpuName = cpuNm;
        sample_.gpuName = hasGpu ? gpu.name : L"";
    }
    std::wstring tags;
    for (const std::wstring& t : gpu.luidTags) tags += L" " + t;
    TLOG("stats: cpu '%s', gpu '%s'%s", narrow(cpuNm).c_str(), narrow(gpu.name).c_str(), narrow(tags).c_str());
    bool fresh = true; // после простоя первые замеры загрузки — точка отсчёта, сразу второй
    for (;;) {
        {
            std::unique_lock lock(mutex_);
            if (!quit_ && !active_) {
                cv_.wait(lock, [&] { return quit_ || active_; });
                fresh = true;
            } else if (!quit_ && !fresh) {
                const auto wait = std::chrono::milliseconds((int)(interval_ * 1000));
                cv_.wait_for(lock, wait, [&] { return quit_ || !active_; });
                if (!active_ && !quit_) continue;
            }
            if (quit_) break;
        }
        SystemStatsSample s;
        s.cpuName = cpuNm;
        s.gpuName = hasGpu ? gpu.name : L"";
        s.cpuLoad = cpu.read();
        s.gpuLoad = hasGpu ? gpuLoad.read(gpu.luidTags) : -1;
        s.gpuTemp = hasGpu ? gpu.temperature() : -1;
        s.cpuTemp = cpuTemp.read();
        MEMORYSTATUSEX ms{sizeof(ms)};
        if (GlobalMemoryStatusEx(&ms)) {
            s.memTotal = (double)ms.ullTotalPhys;
            s.memUsed = (double)(ms.ullTotalPhys - ms.ullAvailPhys);
        }
        if (fresh) {
            // Точка отсчёта для загрузки — через короткую паузу второй замер, чтобы сразу показать числа
            fresh = false;
            std::unique_lock lock(mutex_);
            cv_.wait_for(lock, std::chrono::milliseconds(300), [&] { return quit_; });
            if (quit_) break;
            lock.unlock();
            s.cpuLoad = cpu.read();
            s.gpuLoad = hasGpu ? gpuLoad.read(gpu.luidTags) : -1;
        }
        {
            std::lock_guard lock(mutex_);
            sample_ = s;
        }
        if (notify_) PostMessageW(notify_, WM_APP_STATS, 0, 0);
    }
    if (SUCCEEDED(co)) CoUninitialize();
}

} // namespace tahoe
