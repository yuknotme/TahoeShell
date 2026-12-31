#include "render/Backdrop.h"
#include "core/Config.h"
#include "core/Log.h"
#include "core/Stats.h"
#include "platform/WindowCapture.h"
#include "platform/AsyncRead.h"
#include "platform/CallbackTarget.h"

#include <array>
#include <chrono>
#include <cmath>
#include <d3dcompiler.h>
#include <shobjidl.h>
#include <thread>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

namespace tahoe {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;

namespace {
HWND g_ambientForTest = nullptr; // самопроверка: окно, чьи кадры сверяются, как кадры рабочего стола
}

struct Backdrop::Impl {
    struct Region {
        RECT rect{};
        bool rectChanged = true;
        bool hasContent = false;
        bool unused = false, notifyPending = false;
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<ID3D11RenderTargetView> rtv; // mip 0 — для рисования окон поверх обоев
        UINT w = 0, h = 0;
        std::vector<std::pair<HWND, uint64_t>> composed; // из каких кадров окон собрана область
        std::function<void()> onChanged;
        // «Отпечаток» содержимого (см. kSigLevel) — тот, что потребители видели последним. sigPending — в sigStaging
        // копия, ещё не сверенная; sigAnnounce — если она другая, разбудить потребителей (иначе их уже разбудили при
        // сборке); sigRect — часть mip sigLevel, по которой снят отпечаток
        ComPtr<ID3D11Texture2D> sigStaging;
        std::vector<uint8_t> signature;
        RECT sigRect{};
        UINT sigLevel = 0;
        UINT64 sigFence = 0; // отметка забора GPU, после которой копия готова (0 — ещё не отправлена)
        bool sigPending = false, sigAnnounce = false;
        uint32_t sigChecks = 0, sigChanges = 0; // самопроверка: сверки кадров «рабочего стола» и найденные перемены
        // Часть области, изменения в которой важны (координаты области). Пусто — вся область.
        RECT watch{};
        HWND owner = nullptr; // окно, чьё это стекло: оно и слои над ним области не видны (setRegionOwner)
    };

    // Сколько верхних слоёв область не видит: её окно-владелец и всё, что над ним (слои — верхний первым)
    static size_t hiddenTop(const Region& r, const std::vector<BackdropLayer>& layers) {
        if (!r.owner) return 0;
        for (size_t k = 0; k < layers.size(); ++k)
            if (layers[k].hwnd == r.owner) return k + 1;
        return 0;
    }

    Device* dev = nullptr;
    HWND notify = nullptr;
    WPARAM tag = 0;
    wdx::Direct3D11::IDirect3DDevice winrtDevice{nullptr};
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::event_token frameToken{};
    wgc::Direct3D11CaptureFrame current{nullptr};
    ComPtr<ID3D11Texture2D> currentTex;
    winrt::Windows::Graphics::SizeInt32 size{};
    std::atomic<bool> pending{false};
    CallbackTarget<Impl> frameTarget;
    bool dirtySupported = false;
    std::vector<Region> regions;
    // Режим «обои»
    bool wallpaper = false;
    bool wallpaperChanged = false;
    RECT monitorRect{};
    ComPtr<ID3D11Texture2D> wallTex;
    // Режим «составной»: обои + окна
    bool composite = false;
    WindowCaptures* captures = nullptr;
    std::vector<BackdropLayer> layers;
    bool layersChanged = false;
    // Сам рабочий стол (окно Progman: обои, живые обои Wallpaper Engine, значки) — нижний слой;
    // пока его захват не пришёл, снизу лежит декодированная картинка обоев
    HWND desktop = nullptr;
    RECT desktopRect{};
    int desktopIntervalMs = 0;
    // update() может войти сам в себя (обработчики областей рисуют, а те — снова просят фон)
    bool updating = false, updateAgain = false;
    // Сверка отпечатков без остановки конвейера: копии уходят в staging, за ними — отметка забора GPU (ID3D11Fence).
    // GPU прошёл её — событие sigEvent, ожидание в пуле потоков будит UI-поток сообщением WM_APP_BACKDROP, и копия
    // читается сразу. [M] Map с D3D11_MAP_FLAG_DO_NOT_WAIT после такого сигнала ещё ~10 мс отвечал «рисуется»
    // (драйвер узнаёт о готовности позже GPU) — поэтому готовность — по самому забору, а чтение — обычное
    ComPtr<ID3D11Fence> fence;
    ComPtr<ID3D11DeviceContext4> ctx4;
    UINT64 fenceValue = 0;
    HANDLE sigEvent = nullptr, sigWait = nullptr;
    std::atomic<bool> sigPosted{false};
    bool sigQueued = false; // в этом проходе отправлены копии отпечатков
    ULONGLONG sigArmedAt = 0;
    ComPtr<ID3D11VertexShader> blitVs;
    ComPtr<ID3D11PixelShader> blitPs;
    ComPtr<ID3D11PixelShader> shadowPs;
    ComPtr<ID3D11Buffer> blitCb;
    ComPtr<ID3D11Buffer> shadowCb;
    ComPtr<ID3D11SamplerState> blitSampler;
    ComPtr<ID3D11BlendState> blitBlend, blitOpaque;
    ComPtr<ID3D11RasterizerState> blitRaster;
    // Продолжение края: видимая часть области, из неё рисуется вся область с «зажатыми» координатами
    ComPtr<ID3D11Texture2D> edgeTex;
    ComPtr<ID3D11ShaderResourceView> edgeSrv;
    UINT edgeW = 0, edgeH = 0;

    bool buildWallpaper();
    bool initBlit();
    void blitLayer(Region& r, const RECT& regionScreen, const BackdropLayer& l, ID3D11Texture2D* tex, SIZE content, POINT shift);
    void drawShadow(Region& r, const RECT& regionScreen, const BackdropLayer& l);
    void drawQuad(Region& r, const float cb[8], ID3D11ShaderResourceView* srv, ID3D11BlendState* blend, ID3D11PixelShader* ps = nullptr);
    void extendEdges(Region& r);
    void updateComposite();
    // Один флаг на область. Маска uint32_t ошибочно связывала 33-ю область с первой.
    void notifyChanges() {
        const size_t count = regions.size();
        for (size_t i = 0; i < count; ++i) {
            if (!regions[i].notifyPending) continue;
            regions[i].notifyPending = false;
            // Обработчик может закрыть своё окно и освободить область.
            if (auto callback = regions[i].onChanged) callback();
        }
    }

    bool ensureRegionTexture(Region& r) {
        UINT w = (UINT)std::max<LONG>(1, r.rect.right - r.rect.left);
        UINT h = (UINT)std::max<LONG>(1, r.rect.bottom - r.rect.top);
        if (r.tex && r.w == w && r.h == h) return true;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 0; // полная цепочка mip — для размытия
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        r.tex.Reset();
        r.srv.Reset();
        r.rtv.Reset();
        r.composed.clear();
        if (FAILED(dev->d3d->CreateTexture2D(&td, nullptr, &r.tex))) return false;
        if (FAILED(dev->d3d->CreateShaderResourceView(r.tex.Get(), nullptr, &r.srv))) return false;
        r.w = w;
        r.h = h;
        r.hasContent = false;
        return true;
    }

    // Копия кадра в область + продолжение края + mip. false — область вне кадра
    bool copyRegion(Region& r) {
        if (!copyRegionRaw(r)) return false;
        extendEdges(r);
        dev->ctx->GenerateMips(r.srv.Get());
        r.hasContent = true;
        return true;
    }

    // Только копия кадра в область (без mip и сигнатуры)
    bool copyRegionRaw(Region& r) {
        if (!currentTex || !ensureRegionTexture(r)) return false;
        D3D11_BOX box{};
        box.left = (UINT)std::clamp<LONG>(r.rect.left, 0, size.Width);
        box.top = (UINT)std::clamp<LONG>(r.rect.top, 0, size.Height);
        box.right = (UINT)std::clamp<LONG>(r.rect.right, 0, size.Width);
        box.bottom = (UINT)std::clamp<LONG>(r.rect.bottom, 0, size.Height);
        box.back = 1;
        if (box.right <= box.left || box.bottom <= box.top) return false;
        // Часть области может выходить за монитор — копируем видимую часть на своё место
        UINT dx = (UINT)((LONG)box.left - r.rect.left);
        UINT dy = (UINT)((LONG)box.top - r.rect.top);
        dev->ctx->CopySubresourceRegion(r.tex.Get(), 0, dx, dy, 0, currentTex.Get(), 0, &box);
        return true;
    }

    // «Отпечаток» области — её уменьшенная копия (mip 2: точка на 4×4 px). Окна сообщают, где изменились, но не
    // насколько: живые обои отдают весь экран каждый кадр, даже если под стеклом ничего не сдвинулось (дождь в другом
    // углу, шум видео). Такой кадр будит потребителей, только если отпечаток стал другим — иначе Dock перерисовывался
    // 24 раза в секунду впустую (~2.3 мс процессора на кадр). Кадры окон будят сразу, как раньше: прокрутка и видео под
    // стеклом — без лишней задержки. [M] шум живых обоев на mip 2 — до ±3 из 255 (две картинки экрана с интервалом
    // 0.3 и 1 с), капли дождя — до 55
    static constexpr UINT kSigLevel = 2;
    static constexpr int kSigTolerance = 3;
    static constexpr ULONGLONG kSigTimeoutMs = 250; // сигнал GPU так и не пришёл — читаем с ожиданием

    // Кадры этого слоя будят потребителей только после сверки: рабочий стол (живые обои)
    bool ambient(HWND h) const { return h == desktop || (g_ambientForTest && h == g_ambientForTest); }

    // Копия отпечатка — в staging: прочитаем, когда GPU её закончит. false — не вышло (будить сразу, как без сверки)
    bool queueSignature(Region& r, bool announce) {
        D3D11_TEXTURE2D_DESC td{};
        r.tex->GetDesc(&td);
        const UINT level = std::min(kSigLevel, td.MipLevels - 1);
        const UINT w = std::max(1u, r.w >> level), h = std::max(1u, r.h >> level);
        D3D11_TEXTURE2D_DESC sd{};
        if (r.sigStaging) r.sigStaging->GetDesc(&sd);
        if (!r.sigStaging || sd.Width != w || sd.Height != h) {
            sd = {};
            sd.Width = w;
            sd.Height = h;
            sd.MipLevels = 1;
            sd.ArraySize = 1;
            sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            sd.SampleDesc.Count = 1;
            sd.Usage = D3D11_USAGE_STAGING;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            r.sigStaging.Reset();
            r.signature.clear();
            r.sigPending = false;
            if (FAILED(dev->d3d->CreateTexture2D(&sd, nullptr, &r.sigStaging))) return false;
        }
        dev->ctx->CopySubresourceRegion(r.sigStaging.Get(), 0, 0, 0, 0, r.tex.Get(), level, nullptr);
        r.sigLevel = level;
        r.sigFence = 0; // отметку поставит armSignatures
        r.sigPending = true;
        r.sigAnnounce = announce;
        sigQueued = true;
        return true;
    }

    // Сверить готовый отпечаток с тем, что видели потребители. true — изменился (или прочитать не вышло)
    bool readSignature(Region& r) {
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(dev->ctx->Map(r.sigStaging.Get(), 0, D3D11_MAP_READ, 0, &m))) return true;
        D3D11_TEXTURE2D_DESC sd{};
        r.sigStaging->GetDesc(&sd);
        const UINT w = sd.Width, h = sd.Height, level = r.sigLevel;
        // Сравниваем только «важную» часть
        const RECT wr = IsRectEmpty(&r.watch) ? RECT{0, 0, (LONG)r.w, (LONG)r.h} : r.watch;
        const UINT x0 = std::min(w - 1, (UINT)std::max<LONG>(0, wr.left) >> level), x1 = std::min(w, ((UINT)std::max<LONG>(0, wr.right) >> level) + 1);
        const UINT y0 = std::min(h - 1, (UINT)std::max<LONG>(0, wr.top) >> level), y1 = std::min(h, ((UINT)std::max<LONG>(0, wr.bottom) >> level) + 1);
        std::vector<uint8_t> cur;
        cur.reserve((size_t)(x1 - x0) * (y1 - y0) * 4);
        for (UINT y = y0; y < y1; ++y) {
            const uint8_t* row = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
            cur.insert(cur.end(), row + x0 * 4, row + x1 * 4);
        }
        dev->ctx->Unmap(r.sigStaging.Get(), 0);
        const RECT sr{(LONG)x0, (LONG)y0, (LONG)x1, (LONG)y1};
        bool changed = !EqualRect(&sr, &r.sigRect) || cur.size() != r.signature.size();
        for (size_t k = 0; !changed && k < cur.size(); ++k) changed = std::abs((int)cur[k] - (int)r.signature[k]) > kSigTolerance;
        // Образец — то, что видели потребители: их будили при сборке или разбудим сейчас. Иначе образец прежний, и
        // медленный сдвиг (рассвет на обоях) копится, пока не станет заметен
        if (changed || !r.sigAnnounce) {
            r.signature.swap(cur);
            r.sigRect = sr;
        }
        return changed;
    }

    // Сверить отпечатки, которые GPU уже закончил (wait — все, с ожиданием). Маска областей, которые надо разбудить
    void resolveSignatures(bool wait) {
        sigPosted = false; // до чтения: сигнал о следующих копиях снова разбудит
        const UINT64 done = fence ? fence->GetCompletedValue() : 0; // у потерянного устройства — UINT64_MAX
        const bool late = GetTickCount64() - sigArmedAt > kSigTimeoutMs;
        for (size_t i = 0; i < regions.size(); ++i) {
            auto& r = regions[i];
            if (!r.sigPending) continue;
            if (IsRectEmpty(&r.rect) || !r.sigStaging) {
                r.sigPending = false; // область выключили — будить некого
                continue;
            }
            if (!wait && !late && !(r.sigFence && r.sigFence <= done)) continue; // не готова — сигнал придёт
            r.sigPending = false;
            const bool differs = readSignature(r);
            if (!r.sigAnnounce) continue;
            ++r.sigChecks;
            if (!differs) continue;
            ++r.sigChanges;
            r.notifyPending = true;
        }
    }

    // Копии отпечатков отправлены: за ними — отметка забора, событие — когда GPU её пройдёт. Нечем — читаем сразу
    void armSignatures() {
        sigQueued = false;
        sigArmedAt = GetTickCount64();
        if (sigEvent && fence) {
            ++fenceValue;
            for (auto& r : regions)
                if (r.sigPending && !r.sigFence) r.sigFence = fenceValue;
            if (SUCCEEDED(ctx4->Signal(fence.Get(), fenceValue)) && SUCCEEDED(fence->SetEventOnCompletion(fenceValue, sigEvent))) {
                dev->ctx->Flush(); // иначе команды так и лежат в очереди, и GPU до отметки не дойдёт
                return;
            }
        }
        resolveSignatures(true);
    }

    static void CALLBACK onSignatureReady(PVOID param, BOOLEAN) {
        auto* s = static_cast<Impl*>(param);
        if (!s->sigPosted.exchange(true) && !PostMessageW(s->notify,WM_APP_BACKDROP,s->tag,0)) s->sigPosted=false;
    }

    // Нужно окно для WM_APP_BACKDROP (notify/tag) и забор GPU (D3D11.4); без них сверка — сразу, с ожиданием GPU
    void initSignatures() {
        if (sigEvent || !notify) return;
        ComPtr<ID3D11Device5> d5;
        if (SUCCEEDED(dev->d3d.As(&d5)) && SUCCEEDED(dev->ctx.As(&ctx4)) &&
            SUCCEEDED(d5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
            sigEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (sigEvent && RegisterWaitForSingleObject(&sigWait, sigEvent, &Impl::onSignatureReady, this, INFINITE, WT_EXECUTEINWAITTHREAD))
                return;
        }
        TLOG("backdrop: no GPU fence — signatures are read right away");
        stopSignatures();
    }

    void stopSignatures() {
        if (sigWait) UnregisterWaitEx(sigWait, INVALID_HANDLE_VALUE); // ждёт, пока обработчик закончит
        fence.Reset(); // отметки больше не сработают
        ctx4.Reset();
        if (sigEvent) CloseHandle(sigEvent);
        sigEvent = sigWait = nullptr;
    }
};

namespace {
std::wstring g_wallpaperOverride; // --backdrop: картинка вместо обоев (самопроверка, сравнение с Mac)
}

void Backdrop::setWallpaperOverride(std::wstring path) { g_wallpaperOverride = std::move(path); }
void Backdrop::setAmbientWindowForTest(HWND hwnd) { g_ambientForTest = hwnd; }
bool Backdrop::wallpaperOverridden() { return !g_wallpaperOverride.empty(); }

// Картинка обоев монитора — так, как её раскладывает Windows (заполнить, вписать, растянуть, плитка, по центру)
bool Backdrop::Impl::buildWallpaper() {
    const UINT W = (UINT)std::max<LONG>(1, monitorRect.right - monitorRect.left);
    const UINT H = (UINT)std::max<LONG>(1, monitorRect.bottom - monitorRect.top);
    std::vector<uint32_t> px((size_t)W * H, 0xFF000000);
    ComPtr<IDesktopWallpaper> dw;
    std::wstring path;
    DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
    COLORREF bgColor = 0;
    if (SUCCEEDED(CoCreateInstance(__uuidof(DesktopWallpaper), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw)))) {
        dw->GetPosition(&pos);
        dw->GetBackgroundColor(&bgColor);
        UINT n = 0;
        dw->GetMonitorDevicePathCount(&n);
        for (UINT i = 0; i < n; ++i) {
            LPWSTR id = nullptr;
            if (FAILED(dw->GetMonitorDevicePathAt(i, &id))) continue;
            RECT r{};
            if (SUCCEEDED(dw->GetMonitorRECT(id, &r)) && EqualRect(&r, &monitorRect)) {
                LPWSTR wp = nullptr;
                if (SUCCEEDED(dw->GetWallpaper(id, &wp)) && wp) {
                    path = wp;
                    CoTaskMemFree(wp);
                }
            }
            CoTaskMemFree(id);
        }
    }
    if (path.empty()) {
        wchar_t buf[MAX_PATH] = {};
        SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, buf, 0);
        path = buf;
    }
    if (!g_wallpaperOverride.empty()) {
        path = g_wallpaperOverride;
        pos = DWPOS_FILL;
    }
    const uint32_t fillColor = 0xFF000000u | ((uint32_t)GetRValue(bgColor) << 16) | ((uint32_t)GetGValue(bgColor) << 8) | GetBValue(bgColor);
    std::fill(px.begin(), px.end(), fillColor);
    IWICImagingFactory* wic = dev->wic.Get();
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (!path.empty() && wic &&
        SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame))) {
        UINT iw = 0, ih = 0;
        frame->GetSize(&iw, &ih);
        if (iw && ih) {
            // Куда и в каком размере ложится картинка
            float sx = 1, sy = 1;
            if (pos == DWPOS_FILL || pos == DWPOS_SPAN) sx = sy = std::max((float)W / iw, (float)H / ih);
            else if (pos == DWPOS_FIT) sx = sy = std::min((float)W / iw, (float)H / ih);
            else if (pos == DWPOS_STRETCH) {
                sx = (float)W / iw;
                sy = (float)H / ih;
            }
            UINT dw2 = std::max(1u, (UINT)std::lround(iw * sx)), dh2 = std::max(1u, (UINT)std::lround(ih * sy));
            ComPtr<IWICBitmapScaler> scaler;
            ComPtr<IWICFormatConverter> conv;
            if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(frame.Get(), dw2, dh2, WICBitmapInterpolationModeHighQualityCubic)) &&
                SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
                SUCCEEDED(conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                           WICBitmapPaletteTypeCustom))) {
                std::vector<uint32_t> img((size_t)dw2 * dh2);
                if (SUCCEEDED(conv->CopyPixels(nullptr, dw2 * 4, (UINT)img.size() * 4, (BYTE*)img.data()))) {
                    auto blit = [&](int ox, int oy) {
                        for (UINT y = 0; y < dh2; ++y) {
                            int ty = oy + (int)y;
                            if (ty < 0 || ty >= (int)H) continue;
                            for (UINT x = 0; x < dw2; ++x) {
                                int tx = ox + (int)x;
                                if (tx >= 0 && tx < (int)W) px[(size_t)ty * W + tx] = img[(size_t)y * dw2 + x] | 0xFF000000u;
                            }
                        }
                    };
                    if (pos == DWPOS_TILE) {
                        for (UINT y = 0; y < H; y += dh2)
                            for (UINT x = 0; x < W; x += dw2) blit((int)x, (int)y);
                    } else {
                        blit(((int)W - (int)dw2) / 2, ((int)H - (int)dh2) / 2);
                    }
                }
            }
        }
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = W;
    td.Height = H;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{px.data(), W * 4, 0};
    wallTex.Reset();
    if (FAILED(dev->d3d->CreateTexture2D(&td, &init, &wallTex))) return false;
    currentTex = wallTex;
    size = {(int32_t)W, (int32_t)H};
    wallpaperChanged = true;
    TLOG("backdrop: wallpaper %ux%u pos=%d '%s'", W, H, (int)pos, narrow(path).c_str());
    return true;
}

// ───────────────────────────── составной фон: окна поверх обоев ─────────────────────────────

namespace {
// Четырёхугольник по прямоугольнику назначения (NDC) и координатам текстуры; альфа премультиплицирована
constexpr char kBlitHlsl[] = R"(
cbuffer CB : register(b0) { float4 dst; float4 src; };
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut VSMain(uint id : SV_VertexID) {
    float2 q = float2(id & 1, (id >> 1) & 1);
    VSOut o;
    o.pos = float4(lerp(dst.x, dst.z, q.x), lerp(dst.y, dst.w, q.y), 0, 1);
    o.uv = float2(lerp(src.x, src.z, q.x), lerp(src.y, src.w, q.y));
    return o;
}
Texture2D tex : register(t0);
SamplerState smp : register(s0);
float4 PSMain(VSOut i) : SV_Target { return tex.Sample(smp, i.uv); }
// Тень окна: box — окно в координатах области, key и ambient — непрозрачность, сигма, сдвиг вниз
cbuffer Shadow : register(b1) { float4 box; float4 key; float4 ambient; };
float erfApprox(float x) {
    float s = sign(x), a = abs(x);
    float y = 1 + (0.278393 + (0.230389 + 0.078108 * (a * a)) * a) * a;
    y *= y;
    return s - s / (y * y);
}
float shadowOf(float2 p, float4 s) {
    if (s.x <= 0) return 0;
    float k = 1 / (1.41421 * s.y);
    float2 q = p - float2(0, s.z);
    float2 e = 0.5 * (float2(erfApprox((q.x - box.x) * k), erfApprox((q.y - box.y) * k)) -
                      float2(erfApprox((q.x - box.z) * k), erfApprox((q.y - box.w) * k)));
    return s.x * e.x * e.y;
}
float4 PSShadow(VSOut i) : SV_Target {
    return float4(0, 0, 0, 1 - (1 - shadowOf(i.pos.xy, key)) * (1 - shadowOf(i.pos.xy, ambient)));
}
)";

// Насколько тень окна выходит за него, px (дальше — меньше 1/255)
LONG shadowReach(const BackdropLayer& l) {
    float reach = 0;
    for (size_t i = 0; i < 6; i += 3)
        if (l.shadow[i] > 0) reach = std::max(reach, l.shadow[i + 1] * 3.2f + std::abs(l.shadow[i + 2]));
    return (LONG)std::ceil(reach);
}
} // namespace

bool Backdrop::Impl::initBlit() {
    if (blitVs) return true;
    auto build = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& out) {
        ComPtr<ID3DBlob> err;
        HRESULT hr = D3DCompile(kBlitHlsl, sizeof(kBlitHlsl) - 1, "blit.hlsl", nullptr, nullptr, entry, target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &err);
        if (FAILED(hr)) TLOG("backdrop: blit %s failed: %s", entry, err ? (const char*)err->GetBufferPointer() : "?");
        return SUCCEEDED(hr);
    };
    ComPtr<ID3DBlob> vsb, psb, sdb;
    if (!build("VSMain", "vs_5_0", vsb) || !build("PSMain", "ps_5_0", psb) || !build("PSShadow", "ps_5_0", sdb)) return false;
    if (FAILED(dev->d3d->CreatePixelShader(sdb->GetBufferPointer(), sdb->GetBufferSize(), nullptr, &shadowPs))) return false;
    if (FAILED(dev->d3d->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &blitVs))) return false;
    if (FAILED(dev->d3d->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &blitPs))) return false;
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 32;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    dev->d3d->CreateBuffer(&bd, nullptr, &blitCb);
    bd.ByteWidth = 48;
    dev->d3d->CreateBuffer(&bd, nullptr, &shadowCb);
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    dev->d3d->CreateSamplerState(&sd, &blitSampler);
    D3D11_BLEND_DESC blend{};
    auto& rt = blend.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = D3D11_BLEND_ONE;
    rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D11_BLEND_ONE;
    rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev->d3d->CreateBlendState(&blend, &blitBlend);
    rt.BlendEnable = FALSE;
    dev->d3d->CreateBlendState(&blend, &blitOpaque);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    dev->d3d->CreateRasterizerState(&rd, &blitRaster);
    return blitCb && shadowCb && blitSampler && blitBlend && blitOpaque && blitRaster;
}

void Backdrop::Impl::blitLayer(Region& r, const RECT& regionScreen, const BackdropLayer& l, ID3D11Texture2D* tex, SIZE content,
                               POINT shift) {
    if (!r.rtv) {
        D3D11_RENDER_TARGET_VIEW_DESC vd{};
        vd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        vd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        vd.Texture2D.MipSlice = 0;
        if (FAILED(dev->d3d->CreateRenderTargetView(r.tex.Get(), &vd, &r.rtv))) return;
    }
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(dev->d3d->CreateShaderResourceView(tex, nullptr, &srv))) return;
    // [M] Кадр захвата окна — его видимая часть, без невидимых рамок изменения размера (у окна 820×560 кадр
    // 806×553). Раньше кадр растягивался на весь GetWindowRect — всё под стеклом сдвигалось и растягивалось
    // на 7–8 px. Содержимое лежит в левом верхнем углу текстуры (пул бывает больше окна)
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    const float TW = (float)std::max(1u, td.Width), TH = (float)std::max(1u, td.Height);
    const float cw = content.cx > 0 ? (float)content.cx : TW, ch = content.cy > 0 ? (float)content.cy : TH;
    const float fw = (float)(l.frame.right - l.frame.left), fh = (float)(l.frame.bottom - l.frame.top);
    const float rw = (float)(l.rect.right - l.rect.left), rh = (float)(l.rect.bottom - l.rect.top);
    float u0 = 0, v0 = 0, u1 = cw / TW, v1 = ch / TH; // кадр = видимая часть окна
    RECT dst = l.frame;
    if (shift.x || shift.y) {
        // [M] Развёрнутое окно с рамкой Windows: кадр начинается на 8 px выше видимой части (WindowCapture::shift) — раньше
        // он ложился на неё, и всё под стеклом съезжало вниз, а полоса под строкой меню («Погружение») видела прозрачный
        // верх кадра — обои вместо заголовка окна
        dst = RECT{l.frame.left + shift.x, l.frame.top + shift.y, l.frame.left + shift.x + (LONG)cw, l.frame.top + shift.y + (LONG)ch};
    } else if ((std::abs(cw - fw) > 2 || std::abs(ch - fh) > 2) && std::abs(cw - rw) <= 2 && std::abs(ch - rh) <= 2) {
        // кадр — всё окно с рамками: берём из него видимую часть
        u0 = (l.frame.left - l.rect.left) / TW;
        v0 = (l.frame.top - l.rect.top) / TH;
        u1 = (l.frame.right - l.rect.left) / TW;
        v1 = (l.frame.bottom - l.rect.top) / TH;
    }
    // Видимая часть окна → место в области (NDC) и доля текстуры
    float cb[8] = {
        (dst.left - regionScreen.left) * 2.0f / r.w - 1.0f, 1.0f - (dst.top - regionScreen.top) * 2.0f / r.h,
        (dst.right - regionScreen.left) * 2.0f / r.w - 1.0f, 1.0f - (dst.bottom - regionScreen.top) * 2.0f / r.h,
        u0, v0, u1, v1,
    };
    drawQuad(r, cb, srv.Get(), blitBlend.Get());
}

// [M] несжатые снимки «Системных настроек» у краёв экрана: у macOS стекло у края экрана не темнеет — размытие видит
// продолжение края картинки. Часть области за монитором (поле под размытие и тень) раньше оставалась чёрной, и у окна
// с размытием 140 у края экрана цвет уходил в серый на 20–30 из 255. Теперь видимая часть копируется в сторону, и
// вся область рисуется из неё с «зажатыми» координатами текстуры — за краем монитора повторяется крайний пиксель
void Backdrop::Impl::extendEdges(Region& r) {
    const LONG l = std::clamp<LONG>(r.rect.left, 0, size.Width), t = std::clamp<LONG>(r.rect.top, 0, size.Height);
    const LONG rr = std::clamp<LONG>(r.rect.right, 0, size.Width), b = std::clamp<LONG>(r.rect.bottom, 0, size.Height);
    if (rr <= l || b <= t) return;
    if (l == r.rect.left && t == r.rect.top && rr == r.rect.right && b == r.rect.bottom) return; // целиком на мониторе
    if (!initBlit()) return;
    const UINT vw = (UINT)(rr - l), vh = (UINT)(b - t), dx = (UINT)(l - r.rect.left), dy = (UINT)(t - r.rect.top);
    if (!edgeTex || edgeW < vw || edgeH < vh) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = std::max(vw, edgeW);
        td.Height = std::max(vh, edgeH);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        edgeTex.Reset();
        edgeSrv.Reset();
        if (FAILED(dev->d3d->CreateTexture2D(&td, nullptr, &edgeTex)) ||
            FAILED(dev->d3d->CreateShaderResourceView(edgeTex.Get(), nullptr, &edgeSrv))) {
            edgeTex.Reset();
            return;
        }
        edgeW = td.Width;
        edgeH = td.Height;
    }
    D3D11_BOX box{dx, dy, 0, dx + vw, dy + vh, 1};
    dev->ctx->CopySubresourceRegion(edgeTex.Get(), 0, 0, 0, 0, r.tex.Get(), 0, &box);
    // Края — полосами из крайних строк и столбцов видимой части (координаты — центры крайних пикселей копии), углы —
    // угловыми пикселями; сама видимая часть в области уже есть
    const float W = (float)r.w, H = (float)r.h;
    auto ndcX = [&](float x) { return x * 2.0f / W - 1.0f; };
    auto ndcY = [&](float y) { return 1.0f - y * 2.0f / H; };
    const float x0 = (float)dx, y0 = (float)dy, x1 = (float)(dx + vw), y1 = (float)(dy + vh);
    const float ex = 1.0f / edgeW, ey = 1.0f / edgeH; // один пиксель копии
    const float cu0 = 0.5f * ex, cv0 = 0.5f * ey, cu1 = (vw - 0.5f) * ex, cv1 = (vh - 0.5f) * ey; // центры крайних пикселей
    struct Q { float x0, y0, x1, y1, u0, v0, u1, v1; };
    const Q quads[8] = {
        {0, y0, x0, y1, cu0, 0, cu0, vh * ey},                 // слева
        {x1, y0, W, y1, cu1, 0, cu1, vh * ey},                 // справа
        {x0, 0, x1, y0, 0, cv0, vw * ex, cv0},                 // сверху
        {x0, y1, x1, H, 0, cv1, vw * ex, cv1},                 // снизу
        {0, 0, x0, y0, cu0, cv0, cu0, cv0}, {x1, 0, W, y0, cu1, cv0, cu1, cv0},  // углы
        {0, y1, x0, H, cu0, cv1, cu0, cv1}, {x1, y1, W, H, cu1, cv1, cu1, cv1},
    };
    for (const Q& q : quads) {
        if (q.x1 <= q.x0 || q.y1 <= q.y0) continue;
        const float c[8] = {ndcX(q.x0), ndcY(q.y0), ndcX(q.x1), ndcY(q.y1), q.u0, q.v0, q.u1, q.v1};
        drawQuad(r, c, edgeSrv.Get(), blitOpaque.Get());
    }
}

// Тень окна — прямо под его кадром, поверх всего, что ниже: как у композитора
void Backdrop::Impl::drawShadow(Region& r, const RECT& regionScreen, const BackdropLayer& l) {
    const LONG reach = shadowReach(l);
    if (reach <= 0) return;
    RECT area = l.frame, part{};
    InflateRect(&area, reach, reach);
    if (!IntersectRect(&part, &area, &regionScreen)) return;
    const float ox = (float)regionScreen.left, oy = (float)regionScreen.top;
    const float sc[12] = {l.frame.left - ox, l.frame.top - oy, l.frame.right - ox, l.frame.bottom - oy,
                          l.shadow[0], l.shadow[1], l.shadow[2], 0,
                          l.shadow[3], l.shadow[4], l.shadow[5], 0};
    auto* ctx = dev->ctx.Get();
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(shadowCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, sc, sizeof(sc));
    ctx->Unmap(shadowCb.Get(), 0);
    ctx->PSSetConstantBuffers(1, 1, shadowCb.GetAddressOf());
    const float cb[8] = {(part.left - ox) * 2.0f / r.w - 1.0f, 1.0f - (part.top - oy) * 2.0f / r.h,
                         (part.right - ox) * 2.0f / r.w - 1.0f, 1.0f - (part.bottom - oy) * 2.0f / r.h, 0, 0, 1, 1};
    drawQuad(r, cb, nullptr, blitBlend.Get(), shadowPs.Get());
}

void Backdrop::Impl::drawQuad(Region& r, const float cb[8], ID3D11ShaderResourceView* srv, ID3D11BlendState* blend, ID3D11PixelShader* ps) {
    if (!r.rtv) {
        D3D11_RENDER_TARGET_VIEW_DESC vd{};
        vd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        vd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        vd.Texture2D.MipSlice = 0;
        if (FAILED(dev->d3d->CreateRenderTargetView(r.tex.Get(), &vd, &r.rtv))) return;
    }
    auto* ctx = dev->ctx.Get();
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(blitCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, cb, sizeof(float) * 8);
    ctx->Unmap(blitCb.Get(), 0);
    D3D11_VIEWPORT vp{0, 0, (float)r.w, (float)r.h, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(blitRaster.Get());
    ID3D11RenderTargetView* rtv = r.rtv.Get();
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    const float blendFactor[4] = {0, 0, 0, 0};
    ctx->OMSetBlendState(blend, blendFactor, 0xFFFFFFFF);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(blitVs.Get(), nullptr, 0);
    ctx->PSSetShader(ps ? ps : blitPs.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, blitCb.GetAddressOf());
    ID3D11ShaderResourceView* s = srv;
    ctx->PSSetShaderResources(0, 1, &s);
    ctx->PSSetSamplers(0, 1, blitSampler.GetAddressOf());
    ctx->Draw(4, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);
    ID3D11RenderTargetView* noRtv = nullptr;
    ctx->OMSetRenderTargets(1, &noRtv, nullptr);
}

void Backdrop::Impl::updateComposite() {
    resolveSignatures(false);
    if (!desktop || !IsWindow(desktop)) desktop = FindWindowW(L"Progman", nullptr);
    BackdropLayer desktopLayer{desktop};
    if (desktop && GetWindowRect(desktop, &desktopLayer.rect)) desktopLayer.frame = desktopLayer.rect;
    else desktopLayer.hwnd = nullptr;
    // Своя копия: указатели на слои живут до конца обхода, даже если слои тем временем сменят
    const std::vector<BackdropLayer> snapshot = layers;
    for (size_t i = 0; i < regions.size(); ++i) {
        auto& r = regions[i];
        if (IsRectEmpty(&r.rect)) continue;
        RECT rs = r.rect;
        OffsetRect(&rs, monitorRect.left, monitorRect.top);
        // Рабочий стол и окна под областью, снизу вверх (без окна-владельца области и того, что над ним)
        std::vector<const BackdropLayer*> hit;
        std::vector<const BackdropLayer*> order; // что рисовать, снизу вверх: ещё и окна, от которых сюда падает только тень
        if (desktopLayer.hwnd) {
            hit.push_back(&desktopLayer);
            order.push_back(&desktopLayer);
        }
        for (size_t k = snapshot.size(), top = hiddenTop(r, snapshot); k-- > top;) {
            RECT tmp, area = snapshot[k].frame;
            const LONG reach = shadowReach(snapshot[k]);
            InflateRect(&area, reach, reach);
            if (IntersectRect(&tmp, &snapshot[k].frame, &rs)) hit.push_back(&snapshot[k]);
            if (IntersectRect(&tmp, &area, &rs)) order.push_back(&snapshot[k]);
        }
        // Что важно в области: её «окно наблюдения» (например, плашка Dock) или вся область
        RECT interest = rs;
        if (!IsRectEmpty(&r.watch)) {
            interest = r.watch;
            OffsetRect(&interest, rs.left, rs.top);
        }
        // Сдвинулась, впервые, сменились обои или окна, пришёл кадр окна — будим потребителей сразу. Кадры самого
        // рабочего стола (now = false) — только если отпечаток области стал другим
        const bool fresh = r.rectChanged || !r.hasContent || wallpaperChanged || layersChanged;
        bool need = fresh, now = fresh;
        std::vector<std::pair<HWND, uint64_t>> frames;
        for (auto* l : hit) {
            if (captures) captures->want(l->hwnd, l->hwnd == desktop ? desktopIntervalMs : 0);
            WindowCapture* c = captures ? captures->get(l->hwnd) : nullptr;
            const uint64_t count = c ? c->frameCount() : 0;
            frames.push_back({l->hwnd, count});
            if (now || !c) continue;
            // Новые кадры этого окна с тех пор, как область собиралась: перерисовываем, только если
            // изменение попало в область (окно сообщает, что изменилось; иначе — на всякий случай)
            auto prev = std::find_if(r.composed.begin(), r.composed.end(), [&](auto& p) { return p.first == l->hwnd; });
            if (prev != r.composed.end() && prev->second == count) continue;
            bool touched = prev == r.composed.end() || c->allDirty() || c->dirty().empty();
            if (!touched)
                for (const RECT& d : c->dirty()) {
                    RECT tmp;
                    if (IntersectRect(&tmp, &d, &interest)) {
                        touched = true;
                        break;
                    }
                }
            if (!touched) continue;
            need = true;
            if (!ambient(l->hwnd)) now = true;
        }
        if (!need) {
            r.composed = std::move(frames); // кадры учтены: область они не задели
            continue;
        }
        if (!copyRegionRaw(r)) continue;
        for (auto* l : order) {
            drawShadow(r, rs, *l);
            WindowCapture* c = captures ? captures->get(l->hwnd) : nullptr;
            if (c && c->texture()) blitLayer(r, rs, *l, c->texture(), c->size(), c->shift());
        }
        extendEdges(r);
        dev->ctx->GenerateMips(r.srv.Get());
        r.hasContent = true;
        r.composed = std::move(frames);
        ++g_stats.regionCopies;
        if (!queueSignature(r, !now) || now) r.notifyPending = true;
        r.rectChanged = false;
    }
    wallpaperChanged = false;
    layersChanged = false;
    if (sigQueued) armSignatures();
    notifyChanges();
}

bool Backdrop::startComposite(Device& dev, HMONITOR monitor, const RECT& monitorRect, WindowCaptures* captures, int desktopMaxFps,
                              HWND notifyWindow, WPARAM tag) {
    if (!startWallpaper(dev, monitor, monitorRect)) return false;
    impl_->composite = impl_->initBlit();
    impl_->captures = captures;
    impl_->desktopIntervalMs = desktopMaxFps > 0 ? std::max(1, 1000 / desktopMaxFps) : 0;
    impl_->notify = notifyWindow;
    impl_->tag = tag;
    impl_->initSignatures();
    TLOG("backdrop: composite mode %s", impl_->composite ? "on" : "unavailable (blit shader)");
    return impl_->composite;
}

void Backdrop::describeShadow(BackdropLayer& layer, const Config& cfg, bool active) {
    BOOL frame = FALSE;
    if (FAILED(DwmGetWindowAttribute(layer.hwnd, DWMWA_NCRENDERING_ENABLED, &frame, sizeof(frame))) || !frame || IsZoomed(layer.hwnd)) return;
    const std::array<float, 6>& s = active ? cfg.theme().windowShadowActive : cfg.theme().windowShadowInactive;
    const float k = (float)GetDpiForWindow(layer.hwnd) / 96.0f;
    layer.shadow = {s[0], s[1] * k, s[2] * k, s[3], s[4] * k, s[5] * k};
}

void Backdrop::setLayers(const std::vector<BackdropLayer>& layers) {
    auto& s = *impl_;
    std::vector<BackdropLayer> mine;
    for (auto& l : layers) {
        RECT tmp, area = l.frame;
        const LONG reach = shadowReach(l);
        InflateRect(&area, reach, reach); // окно на соседнем мониторе: сюда может падать только его тень
        if (IntersectRect(&tmp, &area, &s.monitorRect)) mine.push_back(l);
    }
    bool same = mine.size() == s.layers.size();
    for (size_t i = 0; same && i < mine.size(); ++i)
        same = mine[i].hwnd == s.layers[i].hwnd && EqualRect(&mine[i].rect, &s.layers[i].rect) && EqualRect(&mine[i].frame, &s.layers[i].frame) &&
               mine[i].shadow == s.layers[i].shadow;
    if (same) return;
    s.layers = std::move(mine);
    s.layersChanged = true;
}

std::vector<HWND> Backdrop::neededWindows() const {
    auto& s = *impl_;
    std::vector<HWND> out;
    if (!s.composite) return out;
    for (auto& r : s.regions) {
        if (IsRectEmpty(&r.rect)) continue;
        if (s.desktop && out.empty()) out.push_back(s.desktop);
        RECT rs = r.rect;
        OffsetRect(&rs, s.monitorRect.left, s.monitorRect.top);
        for (size_t k = Impl::hiddenTop(r, s.layers); k < s.layers.size(); ++k) {
            const BackdropLayer& l = s.layers[k];
            RECT tmp;
            if (IntersectRect(&tmp, &l.frame, &rs) && std::find(out.begin(), out.end(), l.hwnd) == out.end()) out.push_back(l.hwnd);
        }
    }
    return out;
}

bool Backdrop::compositeMode() const { return impl_->composite; }

bool Backdrop::copyScreen(const RECT& screenRect, ComPtr<ID3D11Texture2D>& out) const {
    auto& s = *impl_;
    if (s.wallpaper || !s.currentTex) return false;
    RECT r = screenRect;
    OffsetRect(&r, -s.monitorRect.left, -s.monitorRect.top);
    D3D11_BOX box{(UINT)std::clamp<LONG>(r.left, 0, s.size.Width), (UINT)std::clamp<LONG>(r.top, 0, s.size.Height), 0,
                  (UINT)std::clamp<LONG>(r.right, 0, s.size.Width), (UINT)std::clamp<LONG>(r.bottom, 0, s.size.Height), 1};
    if (box.right <= box.left + 8 || box.bottom <= box.top + 8) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = box.right - box.left;
    td.Height = box.bottom - box.top;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    out.Reset();
    if (FAILED(s.dev->d3d->CreateTexture2D(&td, nullptr, &out))) return false;
    s.dev->ctx->CopySubresourceRegion(out.Get(), 0, 0, 0, 0, s.currentTex.Get(), 0, &box);
    return true;
}

bool Backdrop::readScreen(const RECT& screenRect, int maxSide, IconImage& out) const {
    auto& s = *impl_;
    if (s.wallpaper || !s.currentTex) return false;
    RECT r = screenRect;
    OffsetRect(&r, -s.monitorRect.left, -s.monitorRect.top);
    D3D11_BOX box{(UINT)std::clamp<LONG>(r.left, 0, s.size.Width), (UINT)std::clamp<LONG>(r.top, 0, s.size.Height), 0,
                  (UINT)std::clamp<LONG>(r.right, 0, s.size.Width), (UINT)std::clamp<LONG>(r.bottom, 0, s.size.Height), 1};
    if (box.right <= box.left + 8 || box.bottom <= box.top + 8) return false;
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = box.right - box.left;
    sd.Height = box.bottom - box.top;
    sd.MipLevels = sd.ArraySize = 1;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(s.dev->d3d->CreateTexture2D(&sd, nullptr, &staging))) return false;
    s.dev->ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, s.currentTex.Get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(s.dev->ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    downscaleBGRA(static_cast<const uint8_t*>(m.pData), m.RowPitch, (int)sd.Width, (int)sd.Height, maxSide, out, true);
    s.dev->ctx->Unmap(staging.Get(), 0);
    return out.valid();
}

Backdrop::Backdrop() : impl_(std::make_unique<Impl>()) {}

bool Backdrop::startWallpaper(Device& dev, HMONITOR monitor, const RECT& monitorRect) {
    auto& s = *impl_;
    monitor_ = monitor;
    s.dev = &dev;
    s.wallpaper = true;
    s.monitorRect = monitorRect;
    return s.buildWallpaper();
}

void Backdrop::reloadWallpaper() {
    if (impl_->wallpaper) impl_->buildWallpaper();
}

ID3D11Texture2D* Backdrop::wallpaperTexture() const {return impl_?impl_->wallTex.Get():nullptr;}
bool Backdrop::wallpaperMode() const { return impl_->wallpaper; }
Backdrop::~Backdrop() { stop(); }

bool Backdrop::start(Device& dev, HMONITOR monitor, HWND notifyWindow, WPARAM tag, int minIntervalMs) {
    auto& s = *impl_;
    monitor_ = monitor;
    s.dev = &dev;
    s.notify = notifyWindow;
    s.tag = tag;
    try {
        if (!wgc::GraphicsCaptureSession::IsSupported()) {
            TLOG("backdrop: WGC not supported");
            return false;
        }
        // Разрешение на захват без жёлтой рамки. Блокирующий вызов — в MTA-потоке.
        static std::once_flag borderless;
        std::call_once(borderless,[] {
            std::thread([] {
                const HRESULT hr=RoInitialize(RO_INIT_MULTITHREADED);
                if (FAILED(hr)) return;
                try {
                    const std::atomic<bool> stop{false};
                    auto status=readAsync(wgc::GraphicsCaptureAccess::RequestAccessAsync(wgc::GraphicsCaptureAccessKind::Borderless),stop,500);
                    TLOG("backdrop: borderless access status %d",(int)status);
                } catch (...) { TLOG("backdrop: borderless access unavailable"); }
                RoUninitialize();
            }).join();
        });

        winrt::com_ptr<::IInspectable> insp;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dev.dxgi.Get(), insp.put()));
        if (!insp) throw winrt::hresult_error(E_POINTER);
        s.winrtDevice = insp.as<wdx::Direct3D11::IDirect3DDevice>();

        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        winrt::check_hresult(interop->CreateForMonitor(monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(),
                                                       winrt::put_abi(s.item)));
        if (!s.item) throw winrt::hresult_error(E_POINTER);
        s.size = s.item.Size();
        if (s.size.Width<=0 || s.size.Height<=0 || s.size.Width>16384 || s.size.Height>16384) throw winrt::hresult_error(E_INVALIDARG);
        s.pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
            s.winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, s.size);
        if (!s.pool) throw winrt::hresult_error(E_POINTER);
        s.session = s.pool.CreateCaptureSession(s.item);
        if (!s.session) throw winrt::hresult_error(E_POINTER);
        try { s.session.IsCursorCaptureEnabled(false); } catch (...) {}
        if (minIntervalMs > 0) {
            // Не чаще, чем нужно потребителям этого монитора (Windows 11 24H2+)
            try { s.session.MinUpdateInterval(std::chrono::milliseconds(minIntervalMs)); } catch (...) {}
        }
        try { s.session.IsBorderRequired(false); } catch (...) { TLOG("backdrop: border cannot be disabled"); }
        try {
            s.session.DirtyRegionMode(wgc::GraphicsCaptureDirtyRegionMode::ReportOnly);
            s.dirtySupported = true;
        } catch (...) {
            s.dirtySupported = false;
        }
        s.pending=false;
        s.frameTarget=CallbackTarget<Impl>(&s);
        s.frameToken=s.pool.FrameArrived([gate=s.frameTarget](auto&&,auto&&) {
            gate.signal([](Impl& owner) {
                ++g_stats.captureFrames;
                if (!owner.pending.exchange(true) && !PostMessageW(owner.notify,WM_APP_BACKDROP,owner.tag,0))
                    owner.pending=false;
            });
        });
        s.session.StartCapture();
        s.initSignatures();
        TLOG("backdrop: capture started %dx%d dirty=%d", s.size.Width, s.size.Height, s.dirtySupported);
        return true;
    } catch (const winrt::hresult_error& e) {
        TLOG("backdrop: start failed 0x%08x %s", (unsigned)e.code(), narrow(e.message()).c_str());
        stop();
        return false;
    }
}

void Backdrop::stop() {
    auto& s = *impl_;
    s.frameTarget.disconnect();
    s.stopSignatures();
    s.currentTex.Reset();
    if (s.pool || s.item || s.session || s.current) {
        retireCapture([token=s.frameToken,pool=std::move(s.pool),session=std::move(s.session),
                       current=std::move(s.current),item=std::move(s.item),device=std::move(s.winrtDevice)] {
            try { if (pool && token.value) pool.FrameArrived(token); } catch (...) {}
            try { if (current) current.Close(); } catch (...) {}
            try { if (session) session.Close(); } catch (...) {}
            try { if (pool) pool.Close(); } catch (...) {}
        });
    }
}

bool Backdrop::active() const { return impl_->session != nullptr || (impl_->wallpaper && impl_->wallTex); }

int Backdrop::addRegion(std::function<void()> onChanged) {
    for (size_t i = 0; i < impl_->regions.size(); ++i) {
        auto& r = impl_->regions[i];
        if (!r.unused) continue;
        r.unused = false;
        r.onChanged = std::move(onChanged);
        return (int)i;
    }
    impl_->regions.emplace_back();
    impl_->regions.back().onChanged = std::move(onChanged);
    return (int)impl_->regions.size() - 1;
}

void Backdrop::removeRegion(int region) {
    if (region < 0 || region >= (int)impl_->regions.size()) return;
    auto& r = impl_->regions[region];
    if (impl_->captures && !IsRectEmpty(&r.rect)) impl_->captures->requestPrune();
    r = {};
    r.unused = true;
}

void Backdrop::setRegionRect(int region, const RECT& rc) {
    auto& r = impl_->regions[region];
    if (EqualRect(&r.rect, &rc)) return;
    // Всплывающее окно ушло. Пересчитать, какие захваты ещё нужны другим панелям.
    if (IsRectEmpty(&rc)) {
        if (impl_->captures) impl_->captures->requestPrune();
        // При закрытии отпускать и полноэкранные текстуры, и буфер чтения отпечатка.
        r.tex.Reset();
        r.rtv.Reset();
        r.srv.Reset();
        r.sigStaging.Reset();
        r.w = r.h = 0;
        r.hasContent = r.sigPending = r.notifyPending = false;
        r.signature.clear();
        r.composed.clear();
    }
    r.rect = rc;
    r.rectChanged = true;
}

ID3D11ShaderResourceView* Backdrop::regionSrv(int region) const {
    auto& r = impl_->regions[region];
    return r.hasContent ? r.srv.Get() : nullptr;
}

ID3D11Texture2D* Backdrop::regionTexture(int region) const {
    auto& r = impl_->regions[region];
    return r.hasContent ? r.tex.Get() : nullptr;
}

float Backdrop::regionLuminance(int region) const {
    auto& r = impl_->regions[region];
    if (!r.hasContent || !r.tex) return -1;
    D3D11_TEXTURE2D_DESC d{};
    r.tex->GetDesc(&d);
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = sd.Height = 1;
    sd.MipLevels = sd.ArraySize = 1;
    sd.Format = d.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    auto* dev = impl_->dev;
    if (FAILED(dev->d3d->CreateTexture2D(&sd, nullptr, &staging))) return -1;
    dev->ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, r.tex.Get(), d.MipLevels - 1, nullptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(dev->ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return -1;
    const uint8_t* px = static_cast<const uint8_t*>(m.pData);
    float l = (0.0722f * px[0] + 0.7152f * px[1] + 0.2126f * px[2]) / 255.0f;
    dev->ctx->Unmap(staging.Get(), 0);
    return l;
}

float Backdrop::regionLuminance(int region, const RECT& sub) const {
    float c[3];
    if (!regionAverage(region, sub, c)) return -1;
    return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

bool Backdrop::regionMip(int region, const RECT& sub, int detail, ID3D11Texture2D*& tex, UINT& level, D3D11_BOX& box) const {
    auto& r = impl_->regions[region];
    if (!r.hasContent || !r.tex) return false;
    RECT s{std::clamp<LONG>(sub.left, 0, (LONG)r.w), std::clamp<LONG>(sub.top, 0, (LONG)r.h),
           std::clamp<LONG>(sub.right, 0, (LONG)r.w), std::clamp<LONG>(sub.bottom, 0, (LONG)r.h)};
    if (s.right <= s.left || s.bottom <= s.top) return false;
    D3D11_TEXTURE2D_DESC d{};
    r.tex->GetDesc(&d);
    // Уровень mip, на котором участок — не больше detail px по большей стороне
    level = 0;
    while (level + 1 < d.MipLevels && (std::max(s.right - s.left, s.bottom - s.top) >> level) > std::max(1, detail)) ++level;
    box = D3D11_BOX{(UINT)s.left >> level, (UINT)s.top >> level, 0, std::max((UINT)s.left >> level, (UINT)s.right >> level),
                    std::max((UINT)s.top >> level, (UINT)s.bottom >> level), 1};
    if (box.right <= box.left) box.right = box.left + 1;
    if (box.bottom <= box.top) box.bottom = box.top + 1;
    box.right = std::min(box.right, std::max(1u, r.w >> level));
    box.bottom = std::min(box.bottom, std::max(1u, r.h >> level));
    tex = r.tex.Get();
    return true;
}

bool Backdrop::regionAverage(int region, const RECT& sub, float rgb[3], int detail, bool linear) const {
    ID3D11Texture2D* tex = nullptr;
    UINT level = 0;
    D3D11_BOX box{};
    if (!regionMip(region, sub, detail, tex, level, box)) return false;
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = box.right - box.left;
    sd.Height = box.bottom - box.top;
    sd.MipLevels = sd.ArraySize = 1;
    sd.Format = d.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    auto* dev = impl_->dev;
    if (FAILED(dev->d3d->CreateTexture2D(&sd, nullptr, &staging))) return false;
    dev->ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex, level, &box);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(dev->ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    averagePixels(static_cast<const uint8_t*>(m.pData), m.RowPitch, sd.Width, sd.Height, linear, rgb);
    dev->ctx->Unmap(staging.Get(), 0);
    return true;
}

void Backdrop::averagePixels(const uint8_t* data, UINT pitch, UINT w, UINT h, bool linear, float rgb[3]) {
    // Значение канала 0..255 → то, что суммируется: как есть или в линейном свете
    static const auto linTable = [] {
        std::array<double, 256> t{};
        for (int v = 0; v < 256; ++v) {
            const double c = v / 255.0;
            t[v] = c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
        }
        return t;
    }();
    double sum[3] = {};
    for (UINT y = 0; y < h; ++y) {
        const uint8_t* px = data + (size_t)y * pitch;
        for (UINT x = 0; x < w; ++x, px += 4) {
            for (int c = 0; c < 3; ++c) sum[c] += linear ? linTable[px[2 - c]] : px[2 - c] / 255.0; // BGRA
        }
    }
    for (int i = 0; i < 3; ++i) {
        const double v = sum[i] / std::max(1.0, (double)w * h);
        rgb[i] = (float)(!linear ? v : v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055);
    }
}

void Backdrop::setRegionWatch(int region, const RECT& watch) {
    impl_->regions[region].watch = watch;
}

void Backdrop::setRegionOwner(int region, HWND owner) {
    auto& r = impl_->regions[region];
    if (r.owner == owner) return;
    r.owner = owner;
    r.rectChanged = true; // видимые слои сменились — собрать заново
}

Backdrop::RegionStats Backdrop::regionStats(int region) const {
    if (region < 0 || region >= (int)impl_->regions.size()) return {};
    const auto& r = impl_->regions[region];
    return RegionStats{r.sigChecks, r.sigChanges};
}

SIZE Backdrop::regionSize(int region) const {
    auto& r = impl_->regions[region];
    return SIZE{(LONG)r.w, (LONG)r.h};
}

void Backdrop::update() {
    auto& s = *impl_;
    if (s.updating) {
        s.updateAgain = true; // повторим, когда закончится внешний вызов
        return;
    }
    s.updating = true;
    for (int pass = 0; pass < 4; ++pass) {
        s.updateAgain = false;
        updateOnce();
        if (!s.updateAgain) break;
    }
    s.updating = false;
}

void Backdrop::updateOnce() {
    auto& s = *impl_;
    if (s.composite) return s.updateComposite();
    if (s.wallpaper) {
        // Фон неподвижен: копируем, только когда область сдвинулась или сменились обои
        for (size_t i = 0; i < s.regions.size(); ++i) {
            auto& r = s.regions[i];
            if (IsRectEmpty(&r.rect)) continue;
            if (r.rectChanged || !r.hasContent || s.wallpaperChanged) {
                if (s.copyRegion(r) || r.rectChanged || s.wallpaperChanged) r.notifyPending = true;
                r.rectChanged = false;
            }
        }
        s.wallpaperChanged = false;
        s.notifyChanges();
        return;
    }
    if (!s.pool) return;
    s.pending = false;
    ++g_stats.backdropUpdates;
    s.resolveSignatures(false);
    try {
        wgc::Direct3D11CaptureFrame latest{nullptr};
        for (int i=0;i<3;++i) {
            auto f=s.pool.TryGetNextFrame();
            if (!f) break;
            if (latest) latest.Close();
            latest = f;
        }
        std::vector<RECT> dirty;
        bool allDirty = false;
        if (latest) {
            auto contentSize=latest.ContentSize();
            if (contentSize.Width<=0 || contentSize.Height<=0 || contentSize.Width>16384 || contentSize.Height>16384) {
                latest.Close();
                return;
            }
            auto surface=latest.Surface();
            if (!surface) throw winrt::hresult_error(E_POINTER);
            auto access=surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            if (!access) throw winrt::hresult_error(E_POINTER);
            ComPtr<ID3D11Texture2D> next;
            winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(next.GetAddressOf())));
            if (!next) throw winrt::hresult_error(E_POINTER);
            if (s.current) s.current.Close();
            s.current=latest;
            s.currentTex=std::move(next);
            if (contentSize.Width != s.size.Width || contentSize.Height != s.size.Height) {
                s.size = contentSize;
                s.pool.Recreate(s.winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, s.size);
                allDirty = true;
            }
            if (s.dirtySupported && !allDirty) {
                auto changed=latest.DirtyRegions();
                if (!changed) allDirty=true;
                if (changed) for (auto&& r : changed) {
                    if (dirty.size()>=256) {allDirty=true;break;}
                    RECT d{r.X, r.Y, r.X + r.Width, r.Y + r.Height};
                    // Наши окна исключены из картинки захвата, но DWM всё равно отмечает их прямоугольник
                    // «грязным», когда мы перерисовываемся. Иначе — петля: кадр → захват → кадр…
                    // Области совпадают с нашими окнами, поэтому такой прямоугольник — это мы сами.
                    bool self = false;
                    for (auto& reg : s.regions)
                        if (!IsRectEmpty(&reg.rect) && EqualRect(&reg.rect, &d)) { self = true; break; }
                    if (!self) dirty.push_back(d);
                }
            } else {
                allDirty = true;
            }
        }
        for (size_t i = 0; i < s.regions.size(); ++i) {
            auto& r = s.regions[i];
            if (IsRectEmpty(&r.rect)) continue; // область выключена (например, закрытое меню)
            bool need = r.rectChanged || !r.hasContent || allDirty;
            if (!need && latest) {
                for (auto& d : dirty) {
                    RECT tmp;
                    RECT interest = r.rect;
                    if (!IsRectEmpty(&r.watch)) {
                        interest = r.watch;
                        OffsetRect(&interest, r.rect.left, r.rect.top);
                    }
                    if (IntersectRect(&tmp, &d, &interest)) { need = true; break; }
                }
            }
            if (need && s.currentTex) {
                // Сдвинулась или впервые — будим сразу; новый кадр на том же месте — только если отпечаток стал другим
                const bool fresh = r.rectChanged || !r.hasContent;
                if (s.copyRegion(r)) {
                    if (!s.queueSignature(r, !fresh) || fresh) r.notifyPending = true;
                } else if (r.rectChanged) {
                    r.notifyPending = true;
                }
                ++g_stats.regionCopies;
                r.rectChanged = false;
            }
        }
    } catch (const winrt::hresult_error& e) {
        TLOG("backdrop: update failed 0x%08x", (unsigned)e.code());
    }
    if (s.sigQueued) s.armSignatures();
    s.notifyChanges();
}

} // namespace tahoe
