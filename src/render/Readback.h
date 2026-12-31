#pragma once
#include "common.h"
#include "render/Device.h"

namespace tahoe {

// Чтение с GPU без остановки конвейера: копия участка текстуры ставится в очередь GPU сейчас, а данные забираются
// в одном из следующих кадров, когда GPU до неё дошёл (Map с D3D11_MAP_FLAG_DO_NOT_WAIT). [M] Обычный Map ждал, пока
// GPU доделает всё, что ему дали (стекло Dock, «Джинн», захваты): 6–8 мс посреди кадра на каждое чтение — строка меню
// каждого монитора читала яркость фона, когда под ней сворачивалось окно, и «Джинн» терял 3–4 кадра из 240 в секунду
// (журнал «hitch:», 29.10.2026)
class GpuReadback {
public:
    // Скопировать участок box уровня level текстуры src (формат — её); прежняя копия, если не прочитана, отменяется
    bool copy(Device& dev, ID3D11Texture2D* src, UINT level, const D3D11_BOX& box) {
        D3D11_TEXTURE2D_DESC d{};
        src->GetDesc(&d);
        const UINT w = box.right - box.left, h = box.bottom - box.top;
        if (!w || !h) return false;
        if (!staging_ || w_ != w || h_ != h || format_ != d.Format) {
            D3D11_TEXTURE2D_DESC sd{};
            sd.Width = w;
            sd.Height = h;
            sd.MipLevels = sd.ArraySize = 1;
            sd.Format = d.Format;
            sd.SampleDesc.Count = 1;
            sd.Usage = D3D11_USAGE_STAGING;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            staging_.Reset();
            if (FAILED(dev.d3d->CreateTexture2D(&sd, nullptr, &staging_))) return false;
            w_ = w;
            h_ = h;
            format_ = d.Format;
        }
        dev.ctx->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, src, level, &box);
        pending_ = true;
        return true;
    }
    bool pending() const { return pending_; }
    // Копия готова — fn(данные BGRA, шаг строки, ширина, высота) и true; GPU ещё не дошёл — false (спросить позже)
    template <typename Fn>
    bool read(Device& dev, Fn&& fn) {
        if (!pending_ || !staging_) return false;
        D3D11_MAPPED_SUBRESOURCE m{};
        const HRESULT hr = dev.ctx->Map(staging_.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return false;
        pending_ = false;
        if (FAILED(hr)) return false;
        fn(static_cast<const uint8_t*>(m.pData), m.RowPitch, w_, h_);
        dev.ctx->Unmap(staging_.Get(), 0);
        return true;
    }
    void reset() {
        staging_.Reset();
        pending_ = false;
    }
    // Забыть заказанную копию (есть новее), текстуру оставить
    void cancel() { pending_ = false; }

private:
    ComPtr<ID3D11Texture2D> staging_;
    UINT w_ = 0, h_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    bool pending_ = false;
};

} // namespace tahoe
