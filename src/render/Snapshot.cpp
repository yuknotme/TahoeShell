#include "render/Snapshot.h"
#include "core/Log.h"

namespace tahoe {

namespace {

bool readTexture(Device& dev, ID3D11Texture2D* tex, std::vector<uint8_t>& out, UINT& w, UINT& h) {
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    w = d.Width;
    h = d.Height;
    D3D11_TEXTURE2D_DESC sd = d;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev.d3d->CreateTexture2D(&sd, nullptr, &staging))) return false;
    dev.ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(dev.ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    out.resize((size_t)w * h * 4);
    for (UINT y = 0; y < h; ++y) memcpy(out.data() + (size_t)y * w * 4, (const uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
    dev.ctx->Unmap(staging.Get(), 0);
    return true;
}

} // namespace

bool writePng(Device& dev, const std::vector<uint8_t>& out, UINT w, UINT h, const std::wstring& path) {
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (!dev.wic || FAILED(dev.wic->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)))
        return false;
    if (FAILED(dev.wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)))
        return false;
    if (FAILED(enc->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr))) return false;
    frame->SetSize(w, h);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    frame->SetPixelFormat(&fmt);
    frame->WritePixels(h, w * 4, (UINT)out.size(), const_cast<uint8_t*>(out.data()));
    frame->Commit();
    enc->Commit();
    TLOG("snapshot: saved %s", narrow(path).c_str());
    return true;
}

bool writePngFile(Device& dev, const std::vector<uint8_t>& px, UINT w, UINT h, const std::wstring& path) { return writePng(dev, px, w, h, path); }

bool saveTexturePng(Device& dev, ID3D11Texture2D* tex, const std::wstring& path) {
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (!readTexture(dev, tex, px, w, h)) return false;
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
    return writePng(dev, px, w, h, path);
}

bool saveCompositePng(Device& dev, ID3D11Texture2D* foreground, ID3D11Texture2D* background, const std::wstring& path) {
    std::vector<uint8_t> fg, bg;
    UINT w = 0, h = 0, bw = 0, bh = 0;
    if (!readTexture(dev, foreground, fg, w, h)) return false;
    if (background) readTexture(dev, background, bg, bw, bh);
    std::vector<uint8_t> out((size_t)w * h * 4);
    for (UINT y = 0; y < h; ++y) {
        for (UINT x = 0; x < w; ++x) {
            size_t i = ((size_t)y * w + x) * 4;
            float a = fg[i + 3] / 255.0f;
            uint8_t b[3] = {40, 40, 40};
            if (!bg.empty() && x < bw && y < bh) {
                size_t j = ((size_t)y * bw + x) * 4;
                b[0] = bg[j]; b[1] = bg[j + 1]; b[2] = bg[j + 2];
            }
            for (int c = 0; c < 3; ++c) out[i + c] = (uint8_t)std::min(255.0f, fg[i + c] + b[c] * (1.0f - a));
            out[i + 3] = 255;
        }
    }
    return writePng(dev, out, w, h, path);
}

bool saveScreenPng(Device& dev, const RECT& r, const std::wstring& path) {
    std::vector<uint8_t> px;
    return readScreenPixels(r, px) && writePng(dev, px, (UINT)(r.right - r.left), (UINT)(r.bottom - r.top), path);
}

bool readScreenPixels(const RECT& r, std::vector<uint8_t>& out) {
    const int W = r.right - r.left, H = r.bottom - r.top;
    if (W <= 0 || H <= 0) return false;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (bmp && bits) {
        HGDIOBJ old = SelectObject(mem, bmp);
        ok = BitBlt(mem, 0, 0, W, H, screen, r.left, r.top, SRCCOPY | CAPTUREBLT) != FALSE;
        GdiFlush();
        if (ok) {
            out.assign(static_cast<const uint8_t*>(bits), static_cast<const uint8_t*>(bits) + (size_t)W * H * 4);
            for (size_t i = 3; i < out.size(); i += 4) out[i] = 255;
        }
        SelectObject(mem, old);
    }
    if (bmp) DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return ok;
}

} // namespace tahoe
