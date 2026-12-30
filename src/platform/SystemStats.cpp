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

// Датчики процессора чужих программ. read() у каждой: > 0 — °C; 0 — программа работает, но температуры процессора
// не отдаёт (запущена не от администратора — без драйвера датчиков процессора у неё нет); -1 — программы нет
constexpr float kNoSensor = 0, kNoApp = -1;

// Лучший датчик процессора по имени: «CPU Package» (Intel, весь процессор — как в macOS, не одно ядро),
// «Core (Tctl/Tdie)» / «CPU (Tctl/Tdie)» (AMD); дальше — «Core Max»; иначе — самый горячий датчик процессора
int cpuSensorRank(const std::string& nm) {
    if (nm == "CPU Package" || nm.find("Tctl/Tdie") != std::string::npos) return 3;
    if (nm.find("Core Max") != std::string::npos) return 2;
    return 1;
}

// Общий вид чтения из общей памяти чужой программы: открыть, прочитать, закрыть (дёшево — каждый замер)
template <class Fn>
float readMapping(std::initializer_list<const wchar_t*> names, Fn&& parse) {
    HANDLE m = nullptr;
    for (const wchar_t* n : names)
        if ((m = OpenFileMappingW(FILE_MAP_READ, FALSE, n))) break;
    if (!m) return kNoApp;
    const BYTE* p = (const BYTE*)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(m);
    if (!p) return kNoApp;
    MEMORY_BASIC_INFORMATION mi{};
    const size_t size = VirtualQuery(p, &mi, sizeof(mi)) ? mi.RegionSize : 0;
    // Вид держит память, даже если программа закроется посреди чтения; за размер вида разбор не выходит
    const float v = parse(p, size);
    UnmapViewOfFile(p);
    return v;
}

// HWiNFO: общая память «Global\HWiNFO_SENS_SM2» — в его настройках галочка «Shared Memory Support» (у бесплатной
// версии — на 12 часов после включения). Раскладка — из HWiNFO SDK (выравнивание 1 байт): заголовок 44 байта,
// датчики (имя с 8-го байта), показания (тип 1 = температура, номер датчика, подпись с 12-го байта, единицы с 268-го,
// значение double с 284-го)
float hwinfoParse(const BYTE* p, size_t size) {
    auto u32 = [&](size_t at) {
        uint32_t v = 0;
        if (at + 4 <= size) memcpy(&v, p + at, 4);
        return v;
    };
    auto str = [&](size_t at, size_t max) {
        std::string s;
        for (size_t i = 0; i < max && at + i < size && p[at + i]; ++i) s += (char)p[at + i];
        return s;
    };
    if (size < 44) return kNoApp;
    const bool alive = !memcmp(p, "HWiS", 4) || !memcmp(p, "SiWH", 4); // «DEAD» — HWiNFO закрыт
    if (!alive) return kNoApp;
    const uint32_t sOff = u32(20), sSize = u32(24), sNum = u32(28), rOff = u32(32), rSize = u32(36), rNum = u32(40);
    if (rSize < 292 || sSize < 136) return kNoSensor;
    float best = -1;
    int rank = 0;
    for (uint32_t i = 0; i < rNum && i < 100000; ++i) {
        const size_t r = (size_t)rOff + (size_t)i * rSize;
        if (r + 292 > size) break;
        if (u32(r) != 1) continue; // не температура
        const uint32_t si = u32(r + 4);
        const size_t s = (size_t)sOff + (size_t)si * sSize;
        const std::string sensor = si < sNum ? str(s + 8, 128) : std::string{}, label = str(r + 12, 128), unit = str(r + 268, 16);
        // Датчик процессора: «CPU [#0]: Intel Core i5-13600KF: DTS» / «… Enhanced»; не видеокарта («GPU [#0]…»)
        if (sensor.rfind("CPU", 0) != 0) continue;
        double v = 0;
        memcpy(&v, p + r + 284, 8);
        if (unit.find('F') != std::string::npos) v = (v - 32) * 5 / 9;
        if (!(v > 0 && v < 150)) continue;
        const int rk = cpuSensorRank(label);
        if (rk > rank || (rk == rank && v > best)) {
            rank = rk;
            best = (float)v;
        }
    }
    return best > 0 ? best : kNoSensor;
}

// Core Temp: общая память «CoreTempMappingObjectEx» (старые версии — «CoreTempMappingObject», начало то же).
// Температуры всего процессора у Core Temp нет — только ядра, берём самое горячее
float coreTempParse(const BYTE* p, size_t size) {
    struct Shared { // начало core_temp_shared_data(_ex) из Core Temp SDK
        unsigned uiLoad[256], uiTjMax[128], uiCoreCnt, uiCPUCnt;
        float fTemp[256], fVID, fCPUSpeed, fFSBSpeed, fMultiplier;
        char sCPUName[100];
        unsigned char ucFahrenheit, ucDeltaToTjMax;
    };
    if (size < sizeof(Shared)) return kNoApp;
    Shared d;
    memcpy(&d, p, sizeof(d));
    const unsigned n = std::min(256u, d.uiCoreCnt * std::max(1u, d.uiCPUCnt));
    if (!n || d.uiCoreCnt > 256) return kNoSensor;
    float best = -1;
    for (unsigned i = 0; i < n; ++i) {
        float v = d.fTemp[i];
        if (d.ucDeltaToTjMax) v = (float)d.uiTjMax[std::min(127u, i / std::max(1u, d.uiCoreCnt))] - v;
        if (d.ucFahrenheit) v = (v - 32) * 5 / 9;
        if (v > 0 && v < 150) best = std::max(best, v);
    }
    return best > 0 ? best : kNoSensor;
}

// LibreHardwareMonitor и OpenHardwareMonitor (если запущены): их WMI, класс Sensor. Нет — повтор подключения раз
// в 30 с (и сразу, когда показания снова открыли — retryNow)
class WmiCpuTemp {
public:
    explicit WmiCpuTemp(const wchar_t* ns) : ns_(ns) {}
    void retryNow() { retryAt_ = 0; }
    float read() {
        const ULONGLONG now = GetTickCount64();
        if (!svc_ && now < retryAt_) return kNoApp;
        if (!svc_ && !connect()) {
            retryAt_ = now + 30000;
            return kNoApp;
        }
        ComPtr<IEnumWbemClassObject> items;
        BSTR lang = SysAllocString(L"WQL"), q = SysAllocString(L"SELECT Name, Value, Parent FROM Sensor WHERE SensorType='Temperature'");
        const HRESULT hr = svc_->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &items);
        SysFreeString(lang);
        SysFreeString(q);
        if (FAILED(hr)) { // программу закрыли — подключиться заново позже
            svc_.Reset();
            retryAt_ = now + 30000;
            return kNoApp;
        }
        float best = -1;
        int rank = 0, count = 0;
        for (;;) {
            ComPtr<IWbemClassObject> o;
            ULONG n = 0;
            const auto hrNext = items->Next(500, 1, &o, &n);
            if (hrNext == WBEM_S_FALSE) break;
            if (hrNext != WBEM_S_NO_ERROR || !n || !o || GetTickCount64() - now > 1200) {
                // Провайдер исчез уже в процессе перечисления. Не держим старое соединение и неполную выборку.
                svc_.Reset();
                retryAt_ = GetTickCount64() + 15000;
                return kNoApp;
            }
            ++count;
            VARIANT name, value, parent;
            VariantInit(&name);
            VariantInit(&value);
            VariantInit(&parent);
            o->Get(L"Name", 0, &name, nullptr, nullptr);
            o->Get(L"Value", 0, &value, nullptr, nullptr);
            o->Get(L"Parent", 0, &parent, nullptr, nullptr);
            const std::wstring nm = name.vt == VT_BSTR ? name.bstrVal : L"", pr = parent.vt == VT_BSTR ? parent.bstrVal : L"";
            const float v = value.vt == VT_R4 ? value.fltVal : value.vt == VT_R8 ? (float)value.dblVal : -1;
            VariantClear(&name);
            VariantClear(&value);
            VariantClear(&parent);
            // Parent — «/intelcpu/0», «/amdcpu/0» (видеокарта — «/gpu-nvidia/0», диски — «/nvme/0»)
            if (pr.find(L"cpu") == std::wstring::npos || !(v > 0 && v < 150)) continue;
            const int r = cpuSensorRank(narrow(nm));
            if (r > rank || (r == rank && v > best)) {
                rank = r;
                best = v;
            }
        }
        // Другие датчики есть, а процессор не опознан. Причину по этому признаку определить нельзя.
        // Совсем ничего — программа закрыта (пространство WMI может остаться после неё)
        return best > 0 ? best : count ? kNoSensor : kNoApp;
    }

private:
    bool connect() {
        ComPtr<IWbemLocator> locator;
        if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&locator)))) return false;
        BSTR ns = SysAllocString(ns_);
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
    const wchar_t* ns_;
    ComPtr<IWbemServices> svc_;
    ULONGLONG retryAt_ = 0;
};

// Температура процессора — у первой программы-датчика, которая её отдаёт: HWiNFO, LibreHardwareMonitor,
// OpenHardwareMonitor, Core Temp (у неё только ядра). Сама Windows температуры процессора не даёт
class CpuTemp {
public:
    void retryNow() {
        lhm_.retryNow();
        ohm_.retryNow();
    }
    // °C или -1; noAccess — программа-датчик работает, но температуры процессора не отдаёт
    float read(bool& noAccess) {
        noAccess = false;
        float v = kNoApp;
        const char* from = nullptr;
        auto take = [&](const char* name, float t) {
            if (t == kNoSensor) noAccess = true;
            if (t > 0) {
                v = t;
                from = name;
            }
            return t > 0;
        };
        take("HWiNFO", readMapping({L"Global\\HWiNFO_SENS_SM2", L"HWiNFO_SENS_SM2"}, hwinfoParse)) || take("LibreHardwareMonitor", lhm_.read()) ||
            take("OpenHardwareMonitor", ohm_.read()) ||
            take("Core Temp", readMapping({L"CoreTempMappingObjectEx", L"CoreTempMappingObject", L"Global\\CoreTempMappingObjectEx"}, coreTempParse));
        if (v > 0) noAccess = false;
        const std::string now = from ? from : noAccess ? "no CPU sensor" : "none";
        if (now != last_) { // в журнал — только когда источник сменился
            TLOG("stats: cpu temperature from %s", now.c_str());
            last_ = now;
        }
        return v;
    }

private:
    WmiCpuTemp lhm_{L"ROOT\\LibreHardwareMonitor"}, ohm_{L"ROOT\\OpenHardwareMonitor"};
    std::string last_;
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
        ++revision_;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void SystemStats::setActive(bool active, bool useArgus) {
    {
        std::lock_guard lock(mutex_);
        if (active_ == active && useArgus_ == useArgus) return;
        active_ = active;
        useArgus_ = useArgus;
        ++revision_;
        sample_.cpuTemp = -1;
        sample_.cpuTempMissing = false;
        sample_.argus = ArgusState::Off;
        sample_.argusExpires = 0;
    }
    cv_.notify_all();
}

void SystemStats::setInterval(float seconds) {
    std::lock_guard lock(mutex_);
    interval_ = std::clamp(seconds, 0.5f, 60.0f);
}

SystemStatsSample SystemStats::sample() const {
    std::lock_guard lock(mutex_);
    auto s = sample_;
    if (s.argus == ArgusState::Ok && GetTickCount64() >= s.argusExpires) {
        s.cpuTemp = -1;
        s.argus = ArgusState::Stale;
    }
    return s;
}

void SystemStats::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell SystemStats");
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED); // WMI LibreHardwareMonitor / OpenHardwareMonitor
    CpuLoad cpu;
    GpuLoad gpuLoad;
    CpuTemp cpuTemp;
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
    ArgusTemperature argus;
    uint64_t consumed = ~uint64_t{0};
    for (;;) {
        bool useArgus = false, fresh = false;
        uint64_t revision = 0;
        {
            std::unique_lock lock(mutex_);
            if (!quit_ && !active_) {
                lock.unlock();
                argus.disconnect(); // закрытие stdio не должно задерживать читателей sample()
                lock.lock();
                cv_.wait(lock, [&] { return quit_ || active_; });
            }
            if (!quit_ && consumed == revision_.load()) {
                auto wait = std::chrono::milliseconds((int)(interval_ * 1000));
                if (sample_.argus == ArgusState::Ok) {
                    const auto now = GetTickCount64();
                    auto remaining = std::chrono::milliseconds(sample_.argusExpires > now ? sample_.argusExpires - now : 0);
                    wait = std::min(wait, std::max(remaining, std::chrono::milliseconds(250)));
                }
                cv_.wait_for(lock, wait, [&] { return quit_ || consumed != revision_.load(); });
            }
            if (quit_) break;
            if (!active_) continue;
            revision = revision_.load();
            fresh = consumed != revision;
            consumed = revision;
            useArgus = useArgus_;
        }
        const auto cancelled = [&] { return revision_.load() != revision; };
        if (fresh) {
            argus.disconnect();
            cpuTemp.retryNow();
        }
        SystemStatsSample s;
        s.cpuName = cpuNm;
        s.gpuName = hasGpu ? gpu.name : L"";
        s.cpuLoad = cpu.read();
        s.gpuLoad = hasGpu ? gpuLoad.read(gpu.luidTags) : -1;
        s.gpuTemp = hasGpu ? gpu.temperature() : -1;
        if (useArgus) {
            const auto reading = argus.read(cancelled);
            s.argus = reading.state;
            s.argusExpires = reading.expires;
            s.cpuTemp = reading.celsius;
        }
        if (cancelled()) continue;
        if (s.cpuTemp < 0) s.cpuTemp = cpuTemp.read(s.cpuTempMissing);
        MEMORYSTATUSEX ms{sizeof(ms)};
        if (GlobalMemoryStatusEx(&ms)) {
            s.memTotal = (double)ms.ullTotalPhys;
            s.memUsed = (double)(ms.ullTotalPhys - ms.ullAvailPhys);
        }
        if (fresh) {
            // Точка отсчёта для загрузки — через короткую паузу второй замер, чтобы сразу показать числа
            std::unique_lock lock(mutex_);
            if (cv_.wait_for(lock, std::chrono::milliseconds(300), cancelled)) continue;
            lock.unlock();
            s.cpuLoad = cpu.read();
            s.gpuLoad = hasGpu ? gpuLoad.read(gpu.luidTags) : -1;
        }
        {
            std::lock_guard lock(mutex_);
            if (cancelled()) continue;
            sample_ = s;
        }
        if (notify_) PostMessageW(notify_, WM_APP_STATS, 0, 0);
    }
    argus.disconnect();
    if (SUCCEEDED(co)) CoUninitialize();
}

} // namespace tahoe
