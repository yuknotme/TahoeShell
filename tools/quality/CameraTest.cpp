// Проверка IMFSensorActivitiesReport без активации камеры. Настоящий монитор только слушает события.
#include "platform/CameraActivity.h"
#include "platform/PrivacyProcess.h"
#include <mfapi.h>
#include <mfidl.h>
#include <wrl/implements.h>
#include <cstdio>

using namespace Microsoft::WRL;
using namespace tahoe;

struct Actor final : RuntimeClass<RuntimeClassFlags<ClassicCom>, IMFSensorProcessActivity> {
    BOOL video = FALSE;
    ULONG pid = 0;
    bool error = false;
    HRESULT STDMETHODCALLTYPE GetProcessId(ULONG* id) override { *id = pid; return pid ? S_OK : E_FAIL; }
    HRESULT STDMETHODCALLTYPE GetStreamingState(BOOL* on) override { *on = video; return error ? E_FAIL : S_OK; }
    HRESULT STDMETHODCALLTYPE GetStreamingMode(MFSensorDeviceMode*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetReportTime(FILETIME*) override { return E_NOTIMPL; }
};
struct Camera final : RuntimeClass<RuntimeClassFlags<ClassicCom>, IMFSensorActivityReport> {
    std::vector<ComPtr<Actor>> clients;
    HRESULT STDMETHODCALLTYPE GetFriendlyName(LPWSTR, ULONG, ULONG*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetSymbolicLink(LPWSTR, ULONG, ULONG*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetProcessCount(ULONG* n) override { *n = (ULONG)clients.size(); return S_OK; }
    HRESULT STDMETHODCALLTYPE GetProcessActivity(ULONG i, IMFSensorProcessActivity** entry) override {
        return i < clients.size() ? clients[i].CopyTo(entry) : E_INVALIDARG;
    }
};
struct Frame final : RuntimeClass<RuntimeClassFlags<ClassicCom>, IMFSensorActivitiesReport> {
    std::vector<ComPtr<Camera>> cameras;
    bool error = false;
    HRESULT STDMETHODCALLTYPE GetCount(ULONG* count) override { *count = (ULONG)cameras.size(); return error ? E_FAIL : S_OK; }
    HRESULT STDMETHODCALLTYPE GetActivityReport(ULONG i, IMFSensorActivityReport** out) override {
        return i < cameras.size() && cameras[i] ? cameras[i].CopyTo(out) : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE GetActivityReportByDeviceName(LPCWSTR, IMFSensorActivityReport**) override { return E_NOTIMPL; }
};

int main() {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 2;
    int count = 0;
    auto check = [&](bool valid, const char* what) {
        printf("%s %s\n", valid ? "PASS" : "FAIL", what);
        if (!valid) exit(1);
        count++;
    };
    CameraUse use;
    auto frame = Make<Frame>();
    check(!readCameraUse(nullptr, use) && !use.active(), "no report");
    check(readCameraUse(frame.Get(), use) && !use.active(), "no camera");
    auto webcam = Make<Camera>(), virtualCam = Make<Camera>();
    auto a = Make<Actor>(), b = Make<Actor>();
    frame->cameras = {webcam, virtualCam};
    webcam->clients = {a};
    a->pid = 101;
    check(readCameraUse(frame.Get(), use) && !use.active(), "open without video");
    a->video = TRUE;
    check(readCameraUse(frame.Get(), use) && use.active() && use.pids.size()==1 && use.pids[0]==101, "one stream");
    b->pid = 44;
    b->video = TRUE;
    virtualCam->clients = {a,b};
    check(readCameraUse(frame.Get(), use) && use.pids.size()==2 && use.pids[0]==44, "deduplicate concurrent cameras");
    a->video = FALSE;
    check(readCameraUse(frame.Get(), use) && use.active() && use.pids.size()==1 && use.pids[0]==44, "one of two stopped");
    b->pid = 0;
    check(readCameraUse(frame.Get(), use) && use.anonymous && use.active(), "protected client with no PID");
    b->error = true;
    check(!readCameraUse(frame.Get(), use) && use.active(), "incomplete event cannot erase active stream");
    b->error = false;
    frame->error = true;
    check(!readCameraUse(frame.Get(), use) && use.active(), "failed enumeration");
    frame->error = false;
    b->video = FALSE;
    check(readCameraUse(frame.Get(), use) && !use.active(), "stop");
    frame->cameras = {nullptr, webcam};
    a->video = TRUE;
    check(readCameraUse(frame.Get(), use) && use.active(), "positive evidence with a second device unavailable");
    frame->cameras.clear();
    check(readCameraUse(frame.Get(), use) && !use.active(), "hot-unplug last camera");
    const PrivacyProcess browser{L"C:\\Tools\\Browser.exe", {}, 11, 502};
    const PrivacyProcess phone{L"C:\\Apps\\App.exe", L"CameraApp_ABCD", 12, 123};
    check(!PrivacyProcess::outstanding(0,0), "no start");
    check(PrivacyProcess::outstanding(200,0), "start before stop written");
    check(PrivacyProcess::outstanding(200,150), "previous stop older than start");
    check(!PrivacyProcess::outstanding(200,200) && !PrivacyProcess::outstanding(200,201), "stopped and same time");
    check(browser.matches(L"c:\\tools\\BROWSER.EXE",false,502), "same executable during call");
    check(!browser.matches(L"C:\\Tools\\Browser.exe",false,501), "crash and relaunch");
    check(!browser.matches(L"D:\\Tools\\Browser.exe",false,503), "wrong executable");
    check(phone.matches(L"cameraapp_abcd",true,124), "package family");
    check(!phone.matches(L"cameraapp_abcd",true,122), "package relaunched");
    check(!phone.matches(L"AnotherPackage_abcd",true,124), "unrelated package");
    int starts = 0;
    for(int i = 0; i < 4; ++i) {
        CameraActivity listener;
        const auto hr=listener.start();
        if (SUCCEEDED(hr)) {
            starts++;
            check(listener.event() != nullptr && listener.start()==S_FALSE, "start once");
            WaitForSingleObject(listener.event(), 180);
            printf("Active video: %d\n", listener.current().active());
        } else {
            printf("Sensor activity monitor unavailable: %08lx\n", (unsigned long)hr);
            check(!listener.event() && !listener.current().active(), "safe fallback");
        }
    }
    printf("Camera tests: %d, successful native starts: %d/4\n",count,starts);
    CoUninitialize();
    return starts==4 ? 0 : 3;
}
