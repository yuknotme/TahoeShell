// --test-toast-app <журнал>: «мессенджер» для проверки ответа из острова (--reply-check, самопроверка island-scenarios).
// Отдельный процесс, как Telegram Desktop: своя программа без пакета (AUMID TahoeShell.ReplyTest в реестре HKCU с
// CustomActivator), свой активатор COM (INotificationActivationCallback, зарегистрирован на время работы) и одно
// уведомление с полем ответа и кнопкой «Send» — та же разметка, что у Telegram Desktop (input fastReply, action
// hint-inputId). Каждый вызов активатора — строка журнала «activate args=… input fastReply=…». Настоящих чатов не касается.
// При выходе (WM_CLOSE окну TahoeShell.TestToastApp или через минуту) уведомление и ключи реестра убираются
#include "common.h"

#include <notificationactivationcallback.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Notifications.h>

namespace tahoe {

namespace {
constexpr wchar_t kAumid[] = L"TahoeShell.ReplyTest";
constexpr wchar_t kClass[] = L"TahoeShell.TestToastApp";
// {7E1B2C4A-3D5F-4A6B-9C8D-1E2F3A4B5C6D}
constexpr CLSID kClsid = {0x7e1b2c4a, 0x3d5f, 0x4a6b, {0x9c, 0x8d, 0x1e, 0x2f, 0x3a, 0x4b, 0x5c, 0x6d}};
std::wstring g_log;

void logLine(const std::string& line) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_log.c_str(), L"a") == 0 && f) {
        fputs(line.c_str(), f);
        fputs("\n", f);
        fclose(f);
    }
}

class Activator final : public INotificationActivationCallback, public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == IID_IUnknown || riid == __uuidof(INotificationActivationCallback)) *out = static_cast<INotificationActivationCallback*>(this);
        else if (riid == IID_IClassFactory) *out = static_cast<IClassFactory*>(this);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; } // живёт всё время процесса
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE Activate(LPCWSTR app, LPCWSTR args, const NOTIFICATION_USER_INPUT_DATA* data, ULONG count) override {
        std::string line = "activate app=" + narrow(app ? app : L"") + " args=" + narrow(args ? args : L"");
        for (ULONG i = 0; i < count; ++i) line += " input " + narrow(data[i].Key ? data[i].Key : L"") + "=" + narrow(data[i].Value ? data[i].Value : L"");
        logLine(line);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** out) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        return QueryInterface(riid, out);
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
};
Activator g_activator;

void setKey(const std::wstring& path, const wchar_t* name, const std::wstring& value) {
    RegSetKeyValueW(HKEY_CURRENT_USER, path.c_str(), name, REG_SZ, value.c_str(), (DWORD)((value.size() + 1) * sizeof(wchar_t)));
}

LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_CLOSE || (m == WM_TIMER && w == 1)) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
} // namespace

int runTestToastApp(const std::wstring& logPath) {
    g_log = logPath;
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    wchar_t guid[64];
    StringFromGUID2(kClsid, guid, 64);
    const std::wstring appKey = std::wstring(L"Software\\Classes\\AppUserModelId\\") + kAumid;
    setKey(appKey, L"DisplayName", L"TahoeShell Reply Test");
    setKey(appKey, L"CustomActivator", guid);
    DWORD cookie = 0;
    HRESULT hr = CoRegisterClassObject(kClsid, static_cast<IClassFactory*>(&g_activator), CLSCTX_LOCAL_SERVER, REGCLS_MULTIPLEUSE, &cookie);
    logLine("register activator " + std::to_string((long)hr));

    WNDCLASSW wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, kClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    SetTimer(hwnd, 1, 60000, nullptr);

    namespace wn = winrt::Windows::UI::Notifications;
    try {
        winrt::Windows::Data::Xml::Dom::XmlDocument doc;
        doc.LoadXml(LR"(<toast launch="action=open&amp;chat=42"><visual><binding template="ToastGeneric">)"
                    LR"(<text>Test chat</text><text>Tester</text><text>Reply to me</text></binding></visual>)"
                    LR"(<actions><input id="fastReply" type="text" placeHolderContent="Reply"/>)"
                    LR"(<action content="Send" arguments="action=reply&amp;chat=42" activationType="background" hint-inputId="fastReply"/>)"
                    LR"(<action content="Mark as read" arguments="action=mark&amp;chat=42" activationType="background"/></actions></toast>)");
        wn::ToastNotification toast(doc);
        toast.Tag(L"reply-test");
        wn::ToastNotificationManager::CreateToastNotifier(kAumid).Show(toast);
        logLine("shown");
    } catch (const winrt::hresult_error& e) {
        logLine("show failed " + std::to_string((unsigned)e.code()));
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);

    try {
        wn::ToastNotificationManager::History().Clear(kAumid);
    } catch (...) {
    }
    if (cookie) CoRevokeClassObject(cookie);
    RegDeleteTreeW(HKEY_CURRENT_USER, appKey.c_str());
    logLine("bye");
    winrt::uninit_apartment();
    return 0;
}

} // namespace tahoe
