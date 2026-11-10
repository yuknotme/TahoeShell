#include "platform/BrightnessService.h"
#include "core/Log.h"

#include <highlevelmonitorconfigurationapi.h>
#include <physicalmonitorenumerationapi.h>
#include <wbemidl.h>

namespace tahoe {

void BrightnessService::start(HWND notify) {
    notify_ = notify;
    quit_ = false;
    thread_ = std::thread([this] { worker(); });
}

void BrightnessService::stop() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void BrightnessService::setBrightness(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    value_ = v;
    {
        std::lock_guard lock(mutex_);
        pending_ = v;
    }
    cv_.notify_one();
}

void BrightnessService::reprobe() {
    {
        std::lock_guard lock(mutex_);
        reprobe_ = true;
    }
    cv_.notify_one();
}

namespace {

struct Phys { HANDLE h; DWORD min, max; };

// Физические мониторы, которые отвечают на DDC/CI. Ответ «нет» бывает разовым — каждого спрашиваем до трёх раз
std::vector<Phys> probeMonitors(float& value) {
    std::vector<Phys> list;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hm, HDC, LPRECT, LPARAM lp) -> BOOL {
        auto& out = *reinterpret_cast<std::vector<Phys>*>(lp);
        DWORD count = 0;
        if (!GetNumberOfPhysicalMonitorsFromHMONITOR(hm, &count) || !count) return TRUE;
        std::vector<PHYSICAL_MONITOR> pm(count);
        if (!GetPhysicalMonitorsFromHMONITOR(hm, count, pm.data())) return TRUE;
        for (auto& m : pm) {
            bool ok = false;
            DWORD mn = 0, cur = 0, mx = 0;
            for (int i = 0; i < 3 && !ok; ++i) {
                if (i) Sleep(40);
                ok = GetMonitorBrightness(m.hPhysicalMonitor, &mn, &cur, &mx) && mx > mn;
            }
            if (ok) out.push_back({m.hPhysicalMonitor, mn, mx});
            else DestroyPhysicalMonitor(m.hPhysicalMonitor);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&list));
    if (!list.empty()) {
        DWORD mn = 0, cur = 0, mx = 0;
        if (GetMonitorBrightness(list.front().h, &mn, &cur, &mx) && mx > mn) value = float(cur - mn) / float(mx - mn);
    }
    return list;
}

void release(std::vector<Phys>& list) {
    for (auto& m : list) DestroyPhysicalMonitor(m.h);
    list.clear();
}

// Встроенный экран ноутбука: у него нет DDC/CI, яркость — через WMI. На настольном ПК классов нет («Not supported»)
class WmiBrightness {
public:
    // Есть ли встроенный экран с яркостью WMI; value — текущая (0..1)
    bool probe(float& value) {
        if (!svc_ && !connect()) return false;
        ComPtr<IWbemClassObject> obj = first(L"SELECT CurrentBrightness FROM WmiMonitorBrightness WHERE Active = TRUE");
        if (!obj) return false;
        VARIANT v;
        VariantInit(&v);
        bool ok = SUCCEEDED(obj->Get(L"CurrentBrightness", 0, &v, nullptr, nullptr));
        if (ok) {
            VARIANT n;
            VariantInit(&n);
            ok = SUCCEEDED(VariantChangeType(&n, &v, 0, VT_I4));
            if (ok) value = std::clamp(n.lVal / 100.0f, 0.0f, 1.0f);
            VariantClear(&n);
        }
        VariantClear(&v);
        return ok;
    }
    bool set(float value) {
        if (!svc_) return false;
        ComPtr<IWbemClassObject> obj = first(L"SELECT * FROM WmiMonitorBrightnessMethods WHERE Active = TRUE");
        if (!obj) return false;
        VARIANT path;
        VariantInit(&path);
        if (FAILED(obj->Get(L"__PATH", 0, &path, nullptr, nullptr)) || path.vt != VT_BSTR) {
            VariantClear(&path);
            return false;
        }
        bool ok = false;
        ComPtr<IWbemClassObject> cls, inDef, in;
        BSTR clsName = SysAllocString(L"WmiMonitorBrightnessMethods"), method = SysAllocString(L"WmiSetBrightness");
        if (SUCCEEDED(svc_->GetObject(clsName, 0, nullptr, &cls, nullptr)) && SUCCEEDED(cls->GetMethod(method, 0, &inDef, nullptr)) &&
            SUCCEEDED(inDef->SpawnInstance(0, &in))) {
            VARIANT timeout, level;
            VariantInit(&timeout);
            VariantInit(&level);
            timeout.vt = VT_I4;
            timeout.lVal = 0;
            level.vt = VT_UI1;
            level.bVal = (BYTE)std::lround(std::clamp(value, 0.0f, 1.0f) * 100);
            ok = SUCCEEDED(in->Put(L"Timeout", 0, &timeout, 0)) && SUCCEEDED(in->Put(L"Brightness", 0, &level, 0)) &&
                 SUCCEEDED(svc_->ExecMethod(path.bstrVal, method, 0, nullptr, in.Get(), nullptr, nullptr));
        }
        SysFreeString(clsName);
        SysFreeString(method);
        VariantClear(&path);
        return ok;
    }

private:
    bool connect() {
        ComPtr<IWbemLocator> locator;
        if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&locator)))) return false;
        BSTR ns = SysAllocString(L"ROOT\\WMI");
        const HRESULT hr = locator->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc_);
        SysFreeString(ns);
        if (FAILED(hr)) return false;
        CoSetProxyBlanket(svc_.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr,
                          EOAC_NONE);
        return true;
    }
    ComPtr<IWbemClassObject> first(const wchar_t* query) {
        ComPtr<IEnumWbemClassObject> items;
        BSTR lang = SysAllocString(L"WQL"), q = SysAllocString(query);
        const HRESULT hr = svc_->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &items);
        SysFreeString(lang);
        SysFreeString(q);
        ComPtr<IWbemClassObject> obj;
        ULONG n = 0;
        if (FAILED(hr) || items->Next(2000, 1, &obj, &n) != WBEM_S_NO_ERROR || !n) return nullptr;
        return obj;
    }
    ComPtr<IWbemServices> svc_;
};

} // namespace

void BrightnessService::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Brightness");
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED); // WMI встроенного экрана
    WmiBrightness builtin;
    bool hasBuiltin = false;
    // [M] монитор не ответил при запуске (его как раз опрашивал другой процесс) — яркость пропадала до перезапуска.
    // Пустой опрос повторяем через 1, 3, 10 и 30 с; дальше — только по reprobe()
    static const int kRetryMs[] = {1000, 3000, 10000, 30000};
    std::vector<Phys> monitors;
    int retry = 0;
    bool probe = true;
    for (;;) {
        if (probe) {
            probe = false;
            release(monitors);
            float v = value_;
            monitors = probeMonitors(v);
            // Встроенный экран — его яркость и показывает ползунок (как у Mac)
            hasBuiltin = builtin.probe(v);
            const bool had = supported_;
            supported_ = !monitors.empty() || hasBuiltin;
            if (supported_) value_ = v;
            TLOG("brightness: %zu DDC/CI monitors, built-in display %s, value %.2f (try %d)", monitors.size(), hasBuiltin ? "yes" : "no",
                 (float)value_, retry + 1);
            if (supported_ || had) PostMessageW(notify_, WM_APP_BRIGHTNESS, 0, 0);
            // Счёт повторов сбрасывают только найденные мониторы DDC/CI. Было «if (supported_)»: у ноутбука (встроенный
            // экран есть, мониторов DDC нет) счёт обнулялся каждый раз, и пустой опрос повторялся раз в секунду без конца
            if (!monitors.empty()) retry = 0;
        }
        float v;
        {
            std::unique_lock lock(mutex_);
            auto ready = [&] { return quit_ || reprobe_ || pending_ >= 0; };
            if (monitors.empty() && retry < (int)std::size(kRetryMs)) {
                if (!cv_.wait_for(lock, std::chrono::milliseconds(kRetryMs[retry]), ready)) {
                    ++retry;
                    probe = true;
                    continue;
                }
            } else {
                cv_.wait(lock, ready);
            }
            if (quit_) break;
            if (reprobe_) {
                reprobe_ = false;
                retry = 0;
                probe = true;
                continue; // несделанная установка яркости остаётся в pending_ и применится после опроса
            }
            v = pending_;
            pending_ = -1;
        }
        if (hasBuiltin && !builtin.set(v)) TLOG("brightness: built-in display did not take %.2f", v);
        for (auto& m : monitors) {
            const DWORD level = m.min + (DWORD)std::lround(v * (m.max - m.min));
            if (!SetMonitorBrightness(m.h, level)) {
                Sleep(40);
                SetMonitorBrightness(m.h, level);
            }
        }
    }
    release(monitors);
    builtin = WmiBrightness{}; // соединение WMI — до CoUninitialize
    if (SUCCEEDED(co)) CoUninitialize();
}

} // namespace tahoe
