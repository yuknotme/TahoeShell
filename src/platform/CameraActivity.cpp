#include "platform/CameraActivity.h"
#include <mfapi.h>
#include <mfidl.h>
#include <wrl/implements.h>

namespace tahoe {

bool readCameraUse(IMFSensorActivitiesReport* report, CameraUse& use) {
    ULONG sensors = 0;
    if (!report || FAILED(report->GetCount(&sensors)) || sensors > 256) return false;
    CameraUse next;
    bool complete = true;
    for (ULONG i = 0; i < sensors; ++i) {
        ComPtr<IMFSensorActivityReport> device;
        ULONG count = 0;
        if (FAILED(report->GetActivityReport(i, &device)) || !device || FAILED(device->GetProcessCount(&count)) || count > 4096) {
            complete = false;
            continue;
        }
        for (ULONG j = 0; j < count; ++j) {
            ComPtr<IMFSensorProcessActivity> process;
            BOOL streaming = FALSE;
            if (FAILED(device->GetProcessActivity(j, &process)) || !process || FAILED(process->GetStreamingState(&streaming))) {
                complete = false;
                continue;
            }
            if (!streaming) continue; // открытая сессия и передача видео — разные состояния
            ULONG pid = 0;
            if (SUCCEEDED(process->GetProcessId(&pid)) && pid) next.pids.push_back(pid);
            else next.anonymous = true;
        }
    }
    if (!complete && !next.active()) return false;
    std::sort(next.pids.begin(), next.pids.end());
    next.pids.erase(std::unique(next.pids.begin(), next.pids.end()), next.pids.end());
    use = std::move(next);
    return true;
}

namespace {

// Callback владеет событием. Запоздалый отчёт после Stop не обращается ни к окну, ни к PrivacyWatcher.
class CameraCallback final : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                                              IMFSensorActivitiesReportCallback, Microsoft::WRL::FtmBase> {
public:
    ~CameraCallback() { if (changed) CloseHandle(changed); }
    HANDLE changed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CameraUse current() {
        std::lock_guard lock(mutex_);
        return value_;
    }
    HRESULT STDMETHODCALLTYPE OnActivitiesReport(IMFSensorActivitiesReport* report) noexcept override {
        try {
            CameraUse next;
            if (!readCameraUse(report, next)) return S_OK;
            std::lock_guard lock(mutex_);
            if (next == value_) return S_OK;
            value_ = std::move(next);
            SetEvent(changed);
            return S_OK;
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }
private:
    std::mutex mutex_;
    CameraUse value_;
};
} // namespace

struct CameraActivity::Impl {
    HMODULE module = nullptr;
    bool mf = false, started = false;
    ComPtr<CameraCallback> callback;
    ComPtr<IMFSensorActivityMonitor> monitor;
    ~Impl() {
        if (started) monitor->Stop();
        monitor.Reset();
        callback.Reset();
        if (mf) MFShutdown();
        if (module) FreeLibrary(module);
    }
};

CameraActivity::CameraActivity() = default;
CameraActivity::~CameraActivity() = default;

HRESULT CameraActivity::start() {
    // Без компонента Windows Media Foundation Sensor Group остаётся ConsentStore.
    if (impl_) return S_FALSE;
    auto impl = std::make_unique<Impl>();
    impl->module = LoadLibraryExW(L"mfsensorgroup.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!impl->module) return HRESULT_FROM_WIN32(GetLastError());
    auto create = reinterpret_cast<decltype(&MFCreateSensorActivityMonitor)>(
        GetProcAddress(impl->module, "MFCreateSensorActivityMonitor"));
    if (!create) return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(hr)) return hr;
    impl->mf = true;
    impl->callback = Microsoft::WRL::Make<CameraCallback>();
    if (!impl->callback || !impl->callback->changed) return E_OUTOFMEMORY;
    hr = create(impl->callback.Get(), &impl->monitor);
    if (FAILED(hr) || !impl->monitor) return FAILED(hr) ? hr : E_UNEXPECTED;
    hr = impl->monitor->Start();
    if (FAILED(hr)) return hr;
    impl->started = true;
    impl_ = std::move(impl);
    return S_OK;
}

HANDLE CameraActivity::event() const { return impl_ ? impl_->callback->changed : nullptr; }
CameraUse CameraActivity::current() const { return impl_ ? impl_->callback->current() : CameraUse{}; }

} // namespace tahoe
