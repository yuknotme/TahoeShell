#include "platform/WindowCapture.h"
#include "core/Log.h"
#include "core/Stats.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <thread>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

namespace tahoe {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;

namespace {

// Закрытие захвата — в фоновых потоках. GraphicsCaptureSession::Close() — вызов в систему, и у окна, которое уже
// уничтожено, он может не вернуться вовсе (поймали самопроверкой: окно нашего процесса, сессия закрывалась после
// DestroyWindow). В потоке окон такой вызов крутит вложенную очередь сообщений COM: события ещё обрабатываются,
// а кадры не рисуются — и сторож этого не видит (окно отвечает). В фоне зависает только фоновый поток; если все
// фоновые потоки заняты дольше kStuckMs, для очереди заводится ещё один
class CaptureCloser {
public:
    struct Job {
        wgc::Direct3D11CaptureFrame frame{nullptr};
        wgc::GraphicsCaptureSession session{nullptr};
        wgc::Direct3D11CaptureFramePool pool{nullptr};
        wgc::GraphicsCaptureItem item{nullptr};
    };
    static CaptureCloser& get() {
        static CaptureCloser* closer = new CaptureCloser; // не удаляется: поток может так и не вернуться из Close()
        return *closer;
    }
    void close(Job job) {
        std::lock_guard lock(m_);
        jobs_.push_back(std::move(job));
        const ULONGLONG now = GetTickCount64();
        bool available = false;
        for (ULONGLONG since : busy_) available |= since == 0 || now - since < kStuckMs;
        if (!available) {
            const size_t id = busy_.size();
            busy_.push_back(0);
            std::thread([this, id] { run(id); }).detach();
        }
        cv_.notify_one();
    }

private:
    static constexpr ULONGLONG kStuckMs = 2000;
    void run(size_t id) {
        SetThreadDescription(GetCurrentThread(), L"TahoeShell.CaptureCloser");
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        for (;;) {
            Job j;
            {
                std::unique_lock lock(m_);
                busy_[id] = 0;
                cv_.wait(lock, [&] { return !jobs_.empty(); });
                j = std::move(jobs_.front());
                jobs_.pop_front();
                busy_[id] = GetTickCount64();
            }
            try { if (j.frame) j.frame.Close(); } catch (...) {}
            try { if (j.session) j.session.Close(); } catch (...) {}
            try { if (j.pool) j.pool.Close(); } catch (...) {}
            j = Job{}; // последние ссылки (и их освобождение) — тоже здесь
        }
    }
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    std::vector<ULONGLONG> busy_; // по потокам: 0 — свободен, иначе — с какого момента занят (под m_)
};

} // namespace

struct WindowCapture::Impl {
    Device* dev = nullptr;
    wdx::Direct3D11::IDirect3DDevice winrtDevice{nullptr};
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::event_token frameToken{};
    wgc::Direct3D11CaptureFrame current{nullptr};
    ComPtr<ID3D11Texture2D> currentTex;
    winrt::Windows::Graphics::SizeInt32 size{};
    std::atomic<bool> pending{false};
    HWND notify = nullptr;
    WPARAM tag = 0;
    bool dirtySupported = false;
};

WindowCapture::WindowCapture() : impl_(std::make_unique<Impl>()) {}
WindowCapture::~WindowCapture() { stop(); }

bool WindowCapture::start(Device& dev, HWND hwnd, HWND notify, WPARAM tag, int minIntervalMs) {
    auto& s = *impl_;
    hwnd_ = hwnd;
    s.dev = &dev;
    s.notify = notify;
    s.tag = tag;
    try {
        winrt::com_ptr<::IInspectable> insp;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dev.dxgi.Get(), insp.put()));
        s.winrtDevice = insp.as<wdx::Direct3D11::IDirect3DDevice>();
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        winrt::check_hresult(interop->CreateForWindow(hwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(s.item)));
        s.size = s.item.Size();
        if (s.size.Width <= 0 || s.size.Height <= 0) return false;
        s.pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(s.winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2,
                                                                       s.size);
        s.session = s.pool.CreateCaptureSession(s.item);
        try { s.session.IsCursorCaptureEnabled(false); } catch (...) {}
        try { s.session.IsBorderRequired(false); } catch (...) {}
        if (minIntervalMs > 0) {
            try { s.session.MinUpdateInterval(std::chrono::milliseconds(minIntervalMs)); } catch (...) {}
        }
        try {
            // Windows 11 24H2+: кадр сообщает, что именно в окне изменилось — перерисовываем стекло, только
            // если изменение попало под панель
            s.session.DirtyRegionMode(wgc::GraphicsCaptureDirtyRegionMode::ReportOnly);
            s.dirtySupported = true;
        } catch (...) {
            s.dirtySupported = false;
        }
        Impl* raw = impl_.get();
        s.frameToken = s.pool.FrameArrived([raw](auto&&, auto&&) {
            ++g_stats.captureFrames;
            if (!raw->pending.exchange(true)) PostMessageW(raw->notify, WM_APP_WINCAPTURE, raw->tag, 0);
        });
        s.session.StartCapture();
        return true;
    } catch (const winrt::hresult_error& e) {
        TLOG("wincapture: start %p failed 0x%08x", (void*)hwnd, (unsigned)e.code());
        stop();
        return false;
    }
}

void WindowCapture::stop() {
    auto& s = *impl_;
    try {
        if (s.pool) s.pool.FrameArrived(s.frameToken); // кадры больше не приходят — сразу, здесь
    } catch (...) {}
    s.currentTex.Reset();
    // Сами Close() — в фоне (см. CaptureCloser): поток окон не ждёт системы
    if (s.current || s.session || s.pool || s.item)
        CaptureCloser::get().close({std::move(s.current), std::move(s.session), std::move(s.pool), std::move(s.item)});
    s.current = nullptr;
    s.session = nullptr;
    s.pool = nullptr;
    s.item = nullptr;
}

bool WindowCapture::fetch() {
    auto& s = *impl_;
    if (!s.pool) return false;
    s.pending = false;
    try {
        wgc::Direct3D11CaptureFrame latest{nullptr};
        RECT origin{};
        GetWindowRect(hwnd_, &origin);
        while (auto f = s.pool.TryGetNextFrame()) {
            if (latest) latest.Close();
            latest = f;
            if (s.dirtySupported) {
                try {
                    for (auto&& d : f.DirtyRegions())
                        dirty_.push_back(RECT{origin.left + d.X, origin.top + d.Y, origin.left + d.X + d.Width, origin.top + d.Y + d.Height});
                } catch (...) {
                    allDirty_ = true;
                }
            } else {
                allDirty_ = true;
            }
        }
        if (!latest) return false;
        if (s.current) s.current.Close();
        s.current = latest;
        s.currentTex.Reset();
        auto access = latest.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(s.currentTex.GetAddressOf())));
        auto contentSize = latest.ContentSize();
        if (contentSize.Width != s.size.Width || contentSize.Height != s.size.Height) {
            // Окно изменило размер: пул под новый размер (текущий кадр ещё старого)
            s.size = contentSize;
            s.pool.Recreate(s.winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, s.size);
            allDirty_ = true;
            resized_ = true;
        }
        ++frames_;
        return true;
    } catch (const winrt::hresult_error& e) {
        TLOG("wincapture: fetch %p failed 0x%08x", (void*)hwnd_, (unsigned)e.code());
        return false;
    }
}

ID3D11Texture2D* WindowCapture::texture() const { return impl_->currentTex.Get(); }
SIZE WindowCapture::size() const { return SIZE{impl_->size.Width, impl_->size.Height}; }

// ───────────────────────────── набор ─────────────────────────────

void WindowCaptures::init(Device& dev, HWND notify) {
    dev_ = &dev;
    notify_ = notify;
}

WindowCapture* WindowCaptures::get(HWND hwnd) const {
    for (auto& c : captures_)
        if (c->window() == hwnd) return c.get();
    return nullptr;
}

bool WindowCaptures::pendingFor(HWND hwnd) const {
    return std::any_of(pending_.begin(), pending_.end(), [hwnd](const Pending& p) { return p.hwnd == hwnd; });
}

void WindowCaptures::postService() {
    if (servicePosted_ || !notify_) return;
    servicePosted_ = true;
    PostMessageW(notify_, WM_APP_WINCAPTURE, kService, 0);
}

void WindowCaptures::want(HWND hwnd, int minIntervalMs) {
    if (!dev_ || !hwnd) return;
    lastWanted_[hwnd] = GetTickCount64();
    if (get(hwnd) || pendingFor(hwnd)) return;
    if (auto it = failedAt_.find(hwnd); it != failedAt_.end() && GetTickCount64() - it->second < 1000) return;
    pending_.push_back(Pending{hwnd, minIntervalMs});
    postService();
}

void WindowCaptures::prune(const std::vector<HWND>& keep) {
    const ULONGLONG now = GetTickCount64();
    for (HWND h : keep) lastWanted_[h] = now;
    // Ненужные захваты не закрываем сразу: у свернувшегося окна последний кадр ещё понадобится
    // (миниатюра и «Джинн»), а HSHELL_GETMINRECT может прийти и после смены активного окна
    for (size_t i = 0; i < captures_.size();) {
        HWND h = captures_[i]->window();
        auto lw = lastWanted_.find(h);
        const bool gone = !IsWindow(h);
        const bool expired = lw == lastWanted_.end() || now - lw->second >= kGraceMs;
        if (gone || expired) {
            graveyard_.push_back(std::move(captures_[i]));
            captures_.erase(captures_.begin() + i);
            postService();
        } else {
            ++i;
        }
    }
    pending_.erase(std::remove_if(pending_.begin(), pending_.end(),
                                  [&](const Pending& p) {
                                      auto lw = lastWanted_.find(p.hwnd);
                                      return !IsWindow(p.hwnd) || lw == lastWanted_.end() || now - lw->second >= kGraceMs;
                                  }),
                   pending_.end());
    for (auto it = lastWanted_.begin(); it != lastWanted_.end();)
        it = IsWindow(it->first) ? std::next(it) : lastWanted_.erase(it);
    for (auto it = failedAt_.begin(); it != failedAt_.end();)
        it = IsWindow(it->first) ? std::next(it) : failedAt_.erase(it);
}

void WindowCaptures::service() {
    servicePosted_ = false;
    if (servicing_) {
        // Мы уже внутри service() ниже по стеку (сообщение пришло, пока система отвечала) — повторим потом
        postService();
        return;
    }
    servicing_ = true;
    bool started = false;
    for (int step = 0; step < 32; ++step) {
        if (!graveyard_.empty()) {
            // Сначала вынимаем из списка, потом закрываем: Close() может прокачать сообщения
            std::unique_ptr<WindowCapture> dead = std::move(graveyard_.back());
            graveyard_.pop_back();
            const HWND h = dead->window();
            dead.reset();
            TLOG("wincapture: stopped %p (%zu active)", (void*)h, captures_.size());
            continue;
        }
        if (!pending_.empty()) {
            const Pending p = pending_.front();
            pending_.erase(pending_.begin());
            if (!IsWindow(p.hwnd) || get(p.hwnd)) continue;
            auto c = std::make_unique<WindowCapture>();
            if (!c->start(*dev_, p.hwnd, notify_, kFrames, p.minIntervalMs)) {
                failedAt_[p.hwnd] = GetTickCount64();
                continue;
            }
            failedAt_.erase(p.hwnd);
            captures_.push_back(std::move(c));
            TLOG("wincapture: started %p (%zu active)", (void*)p.hwnd, captures_.size());
            started = true;
            continue;
        }
        break;
    }
    servicing_ = false;
    if (!pending_.empty() || !graveyard_.empty()) postService();
    if (started && onStarted) onStarted();
}

bool WindowCaptures::fetchAll() {
    bool any = false;
    for (size_t i = 0; i < captures_.size(); ++i) any |= captures_[i]->fetch();
    return any;
}

bool WindowCaptures::takeResized() {
    bool any = false;
    for (auto& c : captures_) any |= c->takeResized();
    return any;
}

void WindowCaptures::clearDirty() {
    for (auto& c : captures_) c->clearDirty();
}

void WindowCaptures::stopAll() {
    // Сначала из списков, потом закрываем (см. service)
    auto live = std::move(captures_);
    auto dead = std::move(graveyard_);
    captures_.clear();
    graveyard_.clear();
    pending_.clear();
    live.clear();
    dead.clear();
}

void downscaleBGRA(const uint8_t* src, size_t pitch, int w, int h, int maxSide, IconImage& out, bool opaque) {
    const int f = std::max(1, (std::max(w, h) + maxSide - 1) / maxSide);
    out.width = std::max(1, w / f);
    out.height = std::max(1, h / f);
    out.pixels.assign((size_t)out.width * out.height * 4, 255);
    out.fromPack = false;
    const unsigned n = (unsigned)(f * f);
    for (int y = 0; y < out.height; ++y)
        for (int x = 0; x < out.width; ++x) {
            unsigned b = 0, g = 0, r = 0, a = 0;
            for (int yy = 0; yy < f; ++yy) {
                const uint8_t* row = src + (size_t)(y * f + yy) * pitch + (size_t)x * f * 4;
                for (int xx = 0; xx < f; ++xx) {
                    b += row[xx * 4];
                    g += row[xx * 4 + 1];
                    r += row[xx * 4 + 2];
                    a += row[xx * 4 + 3];
                }
            }
            uint8_t* d = &out.pixels[((size_t)y * out.width + x) * 4];
            d[0] = (uint8_t)(b / n);
            d[1] = (uint8_t)(g / n);
            d[2] = (uint8_t)(r / n);
            d[3] = opaque ? 255 : (uint8_t)(a / n);
        }
}

// Где в текстуре кадра часть окна part (экранные координаты). Кадр — всё окно с невидимыми рамками (размером с
// windowRect) или только видимая часть (visible: у окна 820×560 кадр 806×553). [M] После изменения размера окна первый
// кадр приходит в буфер старого размера: окно — в левом верхнем углу (ContentSize), остальное — старое содержимое; пока
// окно не перерисуется ещё раз, другого кадра нет. Раньше «Джинн» и миниатюра брали всю текстуру — новое окно сжималось
// в полосу слева, справа тянулась его старая картинка (самопроверка: окно 2000 → 640 px)
static RECT frameCrop(const WindowCapture& c, const D3D11_TEXTURE2D_DESC& d, const RECT& windowRect, const RECT& visible, const RECT& part) {
    SIZE s = c.size();
    if (s.cx <= 0 || s.cy <= 0) s = SIZE{(LONG)d.Width, (LONG)d.Height};
    const bool whole = s.cx == windowRect.right - windowRect.left && s.cy == windowRect.bottom - windowRect.top;
    const RECT& frame = whole ? windowRect : visible; // где кадр лежал на экране
    const float sx = (float)s.cx / (float)std::max<LONG>(1, frame.right - frame.left);
    const float sy = (float)s.cy / (float)std::max<LONG>(1, frame.bottom - frame.top);
    // Окно больше буфера — в буфере только его левый верхний угол
    const LONG cw = std::min<LONG>(s.cx, (LONG)d.Width), ch = std::min<LONG>(s.cy, (LONG)d.Height);
    RECT r{std::lround((part.left - frame.left) * sx), std::lround((part.top - frame.top) * sy), std::lround((part.right - frame.left) * sx),
           std::lround((part.bottom - frame.top) * sy)};
    r.left = std::clamp<LONG>(r.left, 0, cw - 1);
    r.top = std::clamp<LONG>(r.top, 0, ch - 1);
    r.right = std::clamp<LONG>(r.right, r.left + 1, cw);
    r.bottom = std::clamp<LONG>(r.bottom, r.top + 1, ch);
    return r;
}

bool WindowCaptures::copyFrame(HWND hwnd, const RECT& windowRect, const RECT& visible, const RECT& part, ComPtr<ID3D11Texture2D>& out,
                               RECT& crop) {
    WindowCapture* c = get(hwnd);
    if (!c || !c->texture()) return false;
    c->fetch();
    ID3D11Texture2D* tex = c->texture();
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    const D3D11_TEXTURE2D_DESC src = d;
    // [M] С уменьшенными копиями (mip): в узкой воронке «Джинна» окно сжато в разы, и без них рисунок окна шёл лесенкой
    // (граница рамки и содержимого на самопроверке)
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    d.CPUAccessFlags = 0;
    d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    d.MipLevels = 0;
    out.Reset();
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(dev_->d3d->CreateTexture2D(&d, nullptr, &out)) || FAILED(dev_->d3d->CreateShaderResourceView(out.Get(), nullptr, &srv))) return false;
    dev_->ctx->CopySubresourceRegion(out.Get(), 0, 0, 0, 0, tex, 0, nullptr);
    dev_->ctx->GenerateMips(srv.Get());
    crop = frameCrop(*c, src, windowRect, visible, part);
    return true;
}

bool WindowCaptures::readback(HWND hwnd, const RECT& windowRect, const RECT& visible, const RECT& part, int maxSide, IconImage& out) {
    WindowCapture* c = get(hwnd);
    if (!c || !c->texture()) return false;
    c->fetch(); // самый свежий кадр, если он уже в пуле
    ID3D11Texture2D* tex = c->texture();
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    const RECT b = frameCrop(*c, d, windowRect, visible, part);
    const D3D11_BOX box{(UINT)b.left, (UINT)b.top, 0, (UINT)b.right, (UINT)b.bottom, 1};
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = box.right - box.left;
    sd.Height = box.bottom - box.top;
    sd.MipLevels = sd.ArraySize = 1;
    sd.Format = d.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev_->d3d->CreateTexture2D(&sd, nullptr, &staging))) return false;
    dev_->ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex, 0, &box);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(dev_->ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    downscaleBGRA(static_cast<const uint8_t*>(m.pData), m.RowPitch, (int)sd.Width, (int)sd.Height, maxSide, out, true);
    dev_->ctx->Unmap(staging.Get(), 0);
    TLOG("wincapture: readback %p frame %ux%u → %dx%d", (void*)hwnd, d.Width, d.Height, out.width, out.height);
    return out.valid();
}

} // namespace tahoe
