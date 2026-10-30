// --test-tray-app <журнал>: «программа» со значками в трее для самопроверки меню значков (раздел tray-menu,
// platform/NativeMenus). Отдельный процесс — как настоящая программа: оболочка своё меню не перехватывает.
// Значок 1 по правому щелчку показывает меню Win32 (TrackPopupMenu с TPM_RETURNCMD): пункт с сочетанием, серый,
// подменю, которое наполняется в WM_INITMENUPOPUP (как у многих программ), с галочкой; выбор пишет в журнал
// «returned <команда>». Значок 2 на щелчки не отвечает — у него оболочка покажет своё меню. Выход — WM_CLOSE окну
// TahoeShell.TestTrayApp или через минуту сам
#include "common.h"

#include <shellapi.h>

namespace tahoe {

namespace {
constexpr UINT kCallback = WM_APP + 1;
constexpr wchar_t kClass[] = L"TahoeShell.TestTrayApp";
std::wstring g_log;
HMENU g_sub = nullptr;

void logLine(const char* line) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_log.c_str(), L"a") == 0 && f) {
        fputs(line, f);
        fputs("\n", f);
        fclose(f);
    }
}

void addIcon(HWND hwnd, UINT id, const wchar_t* tip) {
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = hwnd;
    nid.uID = id;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kCallback;
    nid.hIcon = LoadIconW(nullptr, id == 1 ? IDI_APPLICATION : IDI_INFORMATION);
    wcscpy_s(nid.szTip, tip);
    Shell_NotifyIconW(NIM_ADD, &nid);
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
}

void removeIcons(HWND hwnd) {
    for (UINT id : {1u, 2u}) {
        NOTIFYICONDATAW nid{sizeof(nid)};
        nid.hWnd = hwnd;
        nid.uID = id;
        Shell_NotifyIconW(NIM_DELETE, &nid);
    }
}

void showMenu(HWND hwnd, POINT at) {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 101, L"&Открыть окно\tCtrl+O");
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 102, L"Серый пункт");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    g_sub = CreatePopupMenu();
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)g_sub, L"Подменю");
    AppendMenuW(menu, MF_STRING | MF_CHECKED, 103, L"С галочкой");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 104, L"Выход...");
    SetForegroundWindow(hwnd); // как делают программы трея — иначе меню не закрывается щелчком мимо
    const int r = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, hwnd, nullptr);
    char line[64];
    sprintf_s(line, "returned %d", r);
    logLine(line);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
    g_sub = nullptr;
}

LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case kCallback: {
        // Версия 4: LOWORD(lParam) — событие, HIWORD — номер значка, wParam — точка привязки
        const UINT event = LOWORD(lp), id = HIWORD(lp);
        if (id == 1 && event == WM_CONTEXTMENU) showMenu(hwnd, POINT{(short)LOWORD(wp), (short)HIWORD(wp)});
        return 0;
    }
    case WM_INITMENUPOPUP:
        if ((HMENU)wp == g_sub && GetMenuItemCount(g_sub) == 0) {
            AppendMenuW(g_sub, MF_STRING, 201, L"Под-один");
            AppendMenuW(g_sub, MF_STRING, 202, L"Под-два");
        }
        return 0;
    case WM_TIMER:
    case WM_CLOSE:
        removeIcons(hwnd);
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

int runTestTrayApp(const std::wstring& logPath) {
    g_log = logPath;
    DeleteFileW(g_log.c_str());
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(0, kClass, L"TahoeShell test tray app", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!hwnd) return 1;
    addIcon(hwnd, 1, L"Проверка меню трея");
    addIcon(hwnd, 2, L"Молчаливый значок");
    logLine("ready");
    SetTimer(hwnd, 1, 60000, nullptr);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

} // namespace tahoe
