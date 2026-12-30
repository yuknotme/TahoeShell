#include "app/Tray.h"
#include "core/Lang.h"

namespace tahoe {

HICON Tray::makeIcon() {
    // Маленький Dock: скруглённая плашка и три «иконки» над ней. Рисуем попиксельно с альфой.
    const int s = GetSystemMetrics(SM_CXSMICON);
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = s;
    bi.bV5Height = -s;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    auto* px = static_cast<uint32_t*>(bits);
    auto roundRect = [&](float x0, float y0, float x1, float y1, float r, float px_, float py_) {
        float cx = std::clamp(px_, x0 + r, x1 - r), cy = std::clamp(py_, y0 + r, y1 - r);
        float d = std::hypot(px_ - cx, py_ - cy) - r;
        return std::clamp(0.5f - d, 0.0f, 1.0f);
    };
    const float u = s / 16.0f;
    for (int y = 0; y < s; ++y) {
        for (int x = 0; x < s; ++x) {
            float fx = x + 0.5f, fy = y + 0.5f;
            float a = roundRect(1 * u, 10 * u, 15 * u, 15 * u, 2.5f * u, fx, fy) * 0.95f;
            for (int i = 0; i < 3; ++i) {
                float l = (2.5f + i * 4.0f) * u;
                a = std::max(a, roundRect(l, 5 * u, l + 3.2f * u, 8.2f * u, 0.9f * u, fx, fy));
            }
            uint8_t A = (uint8_t)(a * 255);
            px[y * s + x] = ((uint32_t)A << 24) | ((uint32_t)A << 16) | ((uint32_t)A << 8) | A; // белый, премультипл.
        }
    }
    HBITMAP mask = CreateBitmap(s, s, 1, 1, nullptr);
    ICONINFO ii{TRUE, 0, 0, mask, color};
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(color);
    return icon;
}

bool Tray::create(HWND owner) {
    owner_ = owner;
    if (!icon_) icon_ = makeIcon();
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = owner_;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    nid.uID = 1;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = icon_;
    wcscpy_s(nid.szTip, L"TahoeShell");
    Shell_NotifyIconW(NIM_DELETE, &nid); // на случай «призрака» после падения
    added_ = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
    return added_;
}

void Tray::readd() { create(owner_); }

void Tray::notice(const std::wstring& detail) {
    if(!added_ || detail.empty()) return;
    NOTIFYICONDATAW n{sizeof(n)};
    n.hWnd=owner_;n.uID=1;n.uFlags=NIF_INFO;n.dwInfoFlags=NIIF_INFO|NIIF_NOSOUND|NIIF_RESPECT_QUIET_TIME;
    wcscpy_s(n.szInfoTitle,L"TahoeShell");
    wcsncpy_s(n.szInfo,detail.c_str(),_TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY,&n);
}

void Tray::destroy() {
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = owner_;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    added_ = false;
    if (icon_) DestroyIcon(icon_);
    icon_ = nullptr;
}

UINT Tray::showMenu(bool fpsOn, int glassDebug) {
    HMENU menu = CreatePopupMenu();
    HMENU glass = CreatePopupMenu();
    const wchar_t* modes[] = {L"Выключена", L"Маска формы", L"Нормали края", L"Смещение (линза)", L"Только блик"};
    for (int i = 0; i < 5; ++i)
        AppendMenuW(glass, MF_STRING | (glassDebug == i ? MF_CHECKED : 0), kGlassOff + i, lang::tr(modes[i]).c_str());
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"TahoeShell");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kReload, lang::tr(L"Перечитать настройки").c_str());
    AppendMenuW(menu, MF_STRING, kOpenConfig, lang::tr(L"Открыть папку настроек").c_str());
    AppendMenuW(menu, MF_STRING | (fpsOn ? MF_CHECKED : 0), kFps, lang::tr(L"Показывать FPS").c_str());
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(glass), lang::tr(L"Отладка стекла").c_str());
    AppendMenuW(menu, MF_STRING, kSnapshot, lang::tr(L"Сохранить снимок Dock").c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kRestart, lang::tr(L"Перезапустить").c_str());
    AppendMenuW(menu, MF_STRING, kQuit, lang::tr(L"Выйти (вернуть панель задач)").c_str());
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(owner_);
    UINT cmd = (UINT)TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, p.x, p.y, owner_, nullptr);
    PostMessageW(owner_, WM_NULL, 0, 0);
    DestroyMenu(menu); // уничтожает и подменю
    return cmd;
}

} // namespace tahoe
