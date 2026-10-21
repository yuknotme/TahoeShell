#include "platform/NotifyIconSettings.h"

#include <shlobj.h>
#include <wincodec.h>

namespace tahoe {

namespace {

std::wstring lower(std::wstring s) {
    CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

std::wstring upper(std::wstring s) {
    CharUpperBuffW(s.data(), (DWORD)s.size());
    return s;
}

// ExecutablePath начинается с GUID известной папки: «{6D809377-…}\Telegram Desktop\Telegram.exe»
std::wstring resolvePath(std::wstring exe) {
    if (!exe.empty() && exe[0] == L'{') {
        size_t close = exe.find(L'}');
        GUID id;
        PWSTR folder = nullptr;
        if (close != std::wstring::npos && SUCCEEDED(CLSIDFromString(exe.substr(0, close + 1).c_str(), &id)) &&
            SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &folder)))
            exe = std::wstring(folder) + exe.substr(close + 1);
        CoTaskMemFree(folder);
    }
    return lower(exe);
}

} // namespace

std::map<std::wstring, WindowsTrayIcon> readWindowsTrayIcons() {
    std::map<std::wstring, WindowsTrayIcon> out;
    HKEY root;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &root) != ERROR_SUCCESS) return out;
    wchar_t name[256];
    for (DWORD i = 0;; ++i) {
        DWORD len = 256;
        if (RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        wchar_t path[MAX_PATH * 2] = {};
        DWORD size = sizeof(path);
        if (RegGetValueW(root, name, L"ExecutablePath", RRF_RT_REG_SZ, nullptr, path, &size) != ERROR_SUCCESS) continue;
        std::wstring tail;
        wchar_t guid[64] = {};
        DWORD gsize = sizeof(guid), uid = 0, usize = sizeof(uid);
        if (RegGetValueW(root, name, L"IconGuid", RRF_RT_REG_SZ, nullptr, guid, &gsize) == ERROR_SUCCESS && guid[0])
            tail = upper(guid);
        else if (RegGetValueW(root, name, L"UID", RRF_RT_REG_DWORD, nullptr, &uid, &usize) == ERROR_SUCCESS)
            tail = L"#" + std::to_wstring(uid);
        else
            continue;
        WindowsTrayIcon& e = out[resolvePath(path) + L"|" + tail];
        DWORD promoted = 0, psize = sizeof(promoted);
        RegGetValueW(root, name, L"IsPromoted", RRF_RT_REG_DWORD, nullptr, &promoted, &psize);
        // У значка бывает несколько записей (старые версии программы) — показан, если показан хоть в одной
        e.promoted = e.promoted || promoted != 0;
        wchar_t tip[256] = {};
        DWORD tsize = sizeof(tip);
        if (e.tooltip.empty() && RegGetValueW(root, name, L"InitialTooltip", RRF_RT_REG_SZ, nullptr, tip, &tsize) == ERROR_SUCCESS)
            e.tooltip = tip;
        DWORD bsize = 0;
        if (RegGetValueW(root, name, L"IconSnapshot", RRF_RT_REG_BINARY, nullptr, nullptr, &bsize) == ERROR_SUCCESS && bsize > 8 &&
            bsize > e.snapshot.size()) {
            e.snapshot.resize(bsize);
            if (RegGetValueW(root, name, L"IconSnapshot", RRF_RT_REG_BINARY, nullptr, e.snapshot.data(), &bsize) != ERROR_SUCCESS)
                e.snapshot.clear();
        }
    }
    RegCloseKey(root);
    return out;
}

HICON iconFromPng(const std::vector<uint8_t>& png) {
    if (png.empty()) return nullptr;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return nullptr;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(png.data()), (DWORD)png.size())) ||
        FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return nullptr;
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    if (!w || !h || w > 256 || h > 256) return nullptr;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = (LONG)w;
    bi.bV5Height = -(LONG)h;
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
    if (!color) return nullptr;
    HICON icon = nullptr;
    if (SUCCEEDED(conv->CopyPixels(nullptr, w * 4, w * h * 4, static_cast<BYTE*>(bits)))) {
        HBITMAP mask = CreateBitmap((int)w, (int)h, 1, 1, nullptr);
        ICONINFO ii{TRUE, 0, 0, mask, color};
        icon = CreateIconIndirect(&ii);
        DeleteObject(mask);
    }
    DeleteObject(color);
    return icon;
}

} // namespace tahoe
