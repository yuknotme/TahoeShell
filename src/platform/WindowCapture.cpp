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

// Если интерфейс задержался, быстрее сравнить весь кадр, чем копить тысячи прямоугольников от WGC.
constexpr size_t kMaxDirty = 256;

// Запуск и закрытие захвата — в фоновых потоках (многопоточный COM; объекты захвата годятся в любом потоке).
// GraphicsCaptureSession::Close() — вызов в систему, и у окна, которое уже уничтожено, он может не вернуться вовсе (поймали
// самопроверкой: окно нашего процесса, сессия закрывалась после DestroyWindow). В потоке окон такой вызов крутит вложенную
// очередь сообщений COM: события ещё обрабатываются, а кадры не рисуются — и сторож этого не видит (окно отвечает).
// [M] Запуск (CreateForWindow … StartCapture) — 12–22 мс (журнал пользователя): в потоке окон это рывок любой анимации в
// тот миг — чаще всего конец обратного «Джинна» (развёрнутое окно стало активным, его захват запускается). В фоне зависает
// только фоновый поток; если все фоновые потоки очереди заняты дольше kStuckMs, для неё заводится ещё один
class CaptureWorker {
public:
    // Очереди отдельные: зависшее закрытие не задерживает запуск
    static CaptureWorker& closer() {
        static CaptureWorker* w = new CaptureWorker(L"TahoeShell.CaptureCloser"); // не удаляется: поток может так и не вернуться из Close()
        return *w;
    }
    static CaptureWorker& starter() {
        static CaptureWorker* w = new CaptureWorker(L"TahoeShell.CaptureStarter");
        return *w;
    }
    void run(std::function<void()> job) {
        std::lock_guard lock(m_);
        jobs_.push_back(std::move(job));
        wake();
    }
    bool congested() {
        std::lock_guard lock(m_);
        if (!jobs_.empty()) wake();
        return jobs_.size()>=12;
    }
private:
    static constexpr ULONGLONG kStuckMs = 2000, kRetired = ~0ull;
    explicit CaptureWorker(const wchar_t* name) : name_(name) {}
    void wake() {
        const auto now=GetTickCount64();
        bool available=false;
        for (auto busy : busy_) if (busy!=kRetired && (!busy || now-busy<kStuckMs)) available=true;
        if (!available) {
            size_t id=0;
            while (id<busy_.size() && busy_[id]!=kRetired) ++id;
            if (id<3) {
                if (id==busy_.size()) busy_.push_back(0);
                else busy_[id]=0;
                try { std::thread([this,id]{ loop(id); }).detach(); }
                catch (...) { busy_[id]=kRetired; }
            }
        }
        cv_.notify_one();
    }
    void loop(size_t id) {
        SetThreadDescription(GetCurrentThread(), name_);
        const auto hr=RoInitialize(RO_INIT_MULTITHREADED);
        for (;;) {
            std::function<void()> j;
            {
                std::unique_lock lock(m_);
                busy_[id]=0;
                if (!cv_.wait_for(lock,std::chrono::seconds(12),[&]{return !jobs_.empty();})) {
                    busy_[id]=kRetired;
                    break;
                }
                j = std::move(jobs_.front());
                jobs_.pop_front();
                busy_[id] = GetTickCount64();
            }
            try { j(); } catch (...) { TLOG("wincapture: background task failed"); }
            j=nullptr;
        }
        if (SUCCEEDED(hr)) RoUninitialize();
    }
    const wchar_t* name_;
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    std::vector<ULONGLONG> busy_; // по потокам: 0 — свободен, иначе — с какого момента занят (под m_)
};

} // namespace

// Буферов в пуле кадров. [M] Было два — и кадр терялся: один буфер держит текущий кадр (его видит стекло), второй —
// пришедший, но ещё не забранный; если окно перерисовалось ещё раз, пока поток окон был занят (разворачивал окно:
// ShowWindow ждёт поток программы), третьему кадру буфера нет, и Windows его выбрасывает. После разворачивания окно
// рисует сначала пустой фон, потом содержимое; потерялось содержимое, а окно больше не менялось — последним кадром так и
// оставался пустой фон, и «Джинн» сворачивал серый прямоугольник (видео пользователя, Discord). Теперь кадры из пула
// забирает сам поток кадров (FrameArrived), оставляя только самый свежий, — третий буфер всегда свободен для следующего
void retireCapture(std::function<void()> job) { CaptureWorker::closer().run(std::move(job)); }

constexpr int32_t kBuffers = 3;

namespace {

// Ящик между потоком кадров (FrameArrived свободнопоточного пула) и потоком окон
struct Inbox {
    std::mutex m;
    wgc::Direct3D11CaptureFrame latest{nullptr};      // самый свежий кадр, ещё не забранный потоком окон
    winrt::Windows::Graphics::SizeInt32 latestSize{}; // его ContentSize
    winrt::Windows::Graphics::SizeInt32 poolSize{};   // под какой размер сейчас буферы пула
    std::vector<RECT> dirty;                          // что изменилось с прошлого забора (экранные координаты)
    bool allDirty = false, resized = false;
    std::shared_ptr<std::atomic<bool>> retired;
    bool closed = false; // захват остановлен — кадры больше не брать
    // Не меняются после запуска
    HWND hwnd = nullptr, notify = nullptr;
    WPARAM tag = 0;
    bool dirtySupported = false;
    wdx::Direct3D11::IDirect3DDevice device{nullptr};
    std::atomic<bool> posted{false};
    // Где кадр от левого верхнего угла окна (GetWindowRect): по нему — экранные координаты DirtyRegions (WindowCapture::shift)
    std::atomic<LONG> originX{0}, originY{0};
};

void onFrameArrived(Inbox& in, const wgc::Direct3D11CaptureFramePool& pool) {
    if (*in.retired || !pool) return;
    ++g_stats.captureFrames;
    {
        std::lock_guard lock(in.m);
        if (in.closed || *in.retired) return;
        RECT origin{};
        GetWindowRect(in.hwnd, &origin);
        OffsetRect(&origin, in.originX.load(), in.originY.load());
        try {
            for (int n=0;n<kBuffers && !*in.retired;++n) {
                auto f=pool.TryGetNextFrame();
                if (!f) break;
                auto size=f.ContentSize();
                if (size.Width<1 || size.Height<1 || size.Width>16384 || size.Height>16384 ||
                    uint64_t(size.Width)*size.Height>48'000'000) { f.Close(); continue; }
                if (in.dirtySupported && !in.allDirty) {
                    try {
                        const auto changed = f.DirtyRegions();
                        if (!changed) throw winrt::hresult_error(E_POINTER);
                        for (auto&& d : changed) {
                            if (in.dirty.size() == kMaxDirty) {
                                in.allDirty = true;
                                in.dirty.clear();
                                break;
                            }
                            in.dirty.push_back(RECT{origin.left + d.X, origin.top + d.Y, origin.left + d.X + d.Width, origin.top + d.Y + d.Height});
                        }
                    } catch (...) {
                        in.allDirty = true;
                    }
                } else {
                    in.allDirty = true;
                }
                if (in.latest) in.latest.Close(); // буфер — следующему кадру
                in.latest = f;
                in.latestSize = size;
            }
            // Окно изменило размер: буферы — под новый (этот кадр ещё в буфере старого размера)
            if (!*in.retired && in.latest && (in.latestSize.Width != in.poolSize.Width || in.latestSize.Height != in.poolSize.Height)) {
                pool.Recreate(in.device, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, kBuffers, in.latestSize);
                in.poolSize = in.latestSize;
                in.allDirty = true;
                in.resized = true;
            }
        } catch (const winrt::hresult_error& e) {
            TLOG("wincapture: frame of %p failed 0x%08x", (void*)in.hwnd, (unsigned)e.code());
        }
    }
    if (!*in.retired && !in.posted.exchange(true) && !PostMessageW(in.notify,WM_APP_WINCAPTURE,in.tag,0)) in.posted=false;
}

} // namespace

struct WindowCapture::Impl {
    wdx::Direct3D11::IDirect3DDevice winrtDevice{nullptr};
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::event_token frameToken{};
    std::shared_ptr<Inbox> inbox; // он же — у обработчика FrameArrived: тот может ещё идти, когда захват уже остановлен
    wgc::Direct3D11CaptureFrame current{nullptr};
    ComPtr<ID3D11Texture2D> currentTex;
    winrt::Windows::Graphics::SizeInt32 size{}; // ContentSize текущего кадра
};

namespace {
// [M] Где на экране левый верхний угол кадра захвата окна (опыт 26.10.2026: окна пяти видов рамки, Проводник, Zen; место
// кадра сверено по координатам, нарисованным в самом окне, и со снимком экрана). У обычного окна — у видимой части
// (DWMWA_EXTENDED_FRAME_BOUNDS) при любой рамке. У развёрнутого — по-разному: Windows выносит его рамки за край рабочей
// области, а видимая часть — сама рабочая область, и кадр
//  • у окна с рамкой Windows (WM_NCCALCSIZE по умолчанию: Проводник, Reaper, Krita) начинается там, где начался бы у
//    обычного окна, — на невидимой рамке слева (толщина рамки минус видимая 1 px) и у самого верха окна: на 1 px левее
//    и на 8 px выше видимой части. Верхние 8 строк кадра прозрачные, нижних 8 строк окна в кадре нет;
//  • у окна со своей рамкой (свой WM_NCCALCSIZE: Chromium, Electron, CEF — Zen, Discord, Steam) — у его содержимого
POINT captureOrigin(HWND hwnd, const RECT& windowRect, const RECT& visible) {
    const POINT atVisible{visible.left, visible.top};
    if (!IsZoomed(hwnd)) return atVisible;
    POINT client{0, 0};
    if (!ClientToScreen(hwnd, &client)) return atVisible;
    const UINT dpi = GetDpiForWindow(hwnd);
    RECT adj{0, 0, 0, 0};
    if (!AdjustWindowRectExForDpi(&adj, (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE), GetMenu(hwnd) != nullptr,
                                  (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE), dpi ? dpi : USER_DEFAULT_SCREEN_DPI))
        return atVisible;
    // Своя рамка: содержимое начинается выше, чем кончился бы заголовок Windows (у развёрнутого Chromium — сразу под рамкой,
    // у окна без рамки — у самого верха). Строка меню окна (Reaper) содержимое только опускает
    if (client.y - windowRect.top < -adj.top - 1) return client;
    UINT border = 1;
    DwmGetWindowAttribute(hwnd, DWMWA_VISIBLE_FRAME_BORDER_THICKNESS, &border, sizeof(border)); // Windows 11; иначе 1
    return POINT{windowRect.left - adj.left - (LONG)border, windowRect.top};
}
} // namespace

WindowCapture::WindowCapture(HWND hwnd) : impl_(std::make_unique<Impl>()), hwnd_(hwnd) {}
WindowCapture::~WindowCapture() { stop(); }

bool WindowCapture::startOn(IDXGIDevice* dev, HWND hwnd, HWND notify, WPARAM tag, int minIntervalMs) {
    bool ok=false;
    try { if (dev && !*retired_) ok=begin(dev,hwnd,notify,tag,minIntervalMs); }
    catch (...) { ok=false; }
    startResult_ = ok ? 1 : -1;
    return ok;
}

RECT visibleFrame(HWND hwnd, const RECT& windowRect) {
    RECT vis = windowRect;
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis)))) vis = windowRect;
    if (GetPropW(hwnd, kVisualWindowProp)) {
        const int m = (int)(INT_PTR)GetPropW(hwnd, kVisualMarginProp);
        if (m > 0 && vis.right - vis.left > 2 * m && vis.bottom - vis.top > 2 * m) InflateRect(&vis, -m, -m);
    }
    return vis;
}

bool WindowCapture::begin(IDXGIDevice* dev, HWND hwnd, HWND notify, WPARAM tag, int minIntervalMs) {
    auto& s = *impl_;
    if (hwnd_ != hwnd) hwnd_ = hwnd; // поток окон читает window(), пока захват запускается в фоне — заранее задан тем же
    auto in = std::make_shared<Inbox>();
    interval_=minIntervalMs;
    in->retired=retired_;
    in->hwnd = hwnd;
    in->notify = notify;
    in->tag = tag;
    try {
        winrt::com_ptr<::IInspectable> insp;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dev, insp.put()));
        if (!insp || *retired_) return false;
        s.winrtDevice = insp.as<wdx::Direct3D11::IDirect3DDevice>();
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        // Окно ввода оболочки пустое — снимаем его визуальное окно (тот же прямоугольник; GlassPopup)
        HWND source = hwnd;
        if (HWND v = (HWND)GetPropW(hwnd, kVisualWindowProp); v && IsWindow(v)) source = v;
        if (source != hwnd && !IsWindowVisible(source)) {
            // Визуальное окно выходит на экран только со своим первым кадром — скрытое WGC не снимет (E_INVALIDARG)
            sourceHidden_ = true;
            TLOG("wincapture: %p waits for its picture window to show", (void*)hwnd);
            return false;
        }
        winrt::check_hresult(interop->CreateForWindow(source, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(s.item)));
        if (!s.item || *retired_) return false;
        s.size = s.item.Size();
        if (s.size.Width<=0 || s.size.Height<=0 || s.size.Width>16384 || s.size.Height>16384 ||
            uint64_t(s.size.Width)*s.size.Height>48'000'000) return false;
        in->device = s.winrtDevice;
        in->poolSize = s.size;
        s.pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(s.winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, kBuffers,
                                                                       s.size);
        if (!s.pool || *retired_) return false;
        s.session = s.pool.CreateCaptureSession(s.item);
        if (!s.session || *retired_) return false;
        try { s.session.IsCursorCaptureEnabled(false); } catch (...) {}
        try { s.session.IsBorderRequired(false); } catch (...) {}
        if (minIntervalMs > 0) {
            try { s.session.MinUpdateInterval(std::chrono::milliseconds(minIntervalMs)); } catch (...) {}
        }
        try {
            // Windows 11 24H2+: кадр сообщает, что именно в окне изменилось — перерисовываем стекло, только
            // если изменение попало под панель
            s.session.DirtyRegionMode(wgc::GraphicsCaptureDirtyRegionMode::ReportOnly);
            in->dirtySupported = true;
        } catch (...) {
            in->dirtySupported = false;
        }
        s.inbox = in;
        s.frameToken = s.pool.FrameArrived([in](const wgc::Direct3D11CaptureFramePool& pool, auto&&) { onFrameArrived(*in, pool); });
        if (*retired_) return false;
        s.session.StartCapture();
        return true;
    } catch (const winrt::hresult_error& e) {
        TLOG("wincapture: start %p failed 0x%08x", (void*)hwnd, (unsigned)e.code());
        stop();
        return false;
    }
}

void WindowCapture::stop() {
    retire();
    auto& s = *impl_;
    // The callback can be waiting for a driver in Recreate(). Never join it
    // while processing a window message. Retirement prevents new callbacks.
    s.currentTex.Reset();
    if (s.current || s.session || s.pool || s.item || s.inbox)
        CaptureWorker::closer().run([frame=std::move(s.current), in=std::move(s.inbox), token=s.frameToken,
                                    session=std::move(s.session), pool=std::move(s.pool), item=std::move(s.item)] {
            try { if (pool && token.value) pool.FrameArrived(token); } catch (...) {}
            wgc::Direct3D11CaptureFrame waiting{nullptr};
            if (in) {
                std::lock_guard lock(in->m);
                in->closed=true;
                waiting=std::move(in->latest);
            }
            try { if (frame) frame.Close(); } catch (...) {}
            try { if (waiting) waiting.Close(); } catch (...) {}
            try { if (session) session.Close(); } catch (...) {}
            try { if (pool) pool.Close(); } catch (...) {}
        });
    s.current = nullptr;
    s.session = nullptr;
    s.pool = nullptr;
    s.item = nullptr;
    s.inbox.reset();
}

bool WindowCapture::fetch() {
    auto& s = *impl_;
    if (!s.inbox) return false;
    Inbox& in = *s.inbox;
    in.posted = false;
    winrt::Windows::Graphics::SizeInt32 content{};
    wgc::Direct3D11CaptureFrame latest{nullptr};
    {
        // If a new frame is still being delivered the writer will post again.
        std::unique_lock lock(in.m,std::try_to_lock);
        if (!lock || !in.latest) return false;
        latest = std::move(in.latest);
        in.latest = nullptr;
        content = in.latestSize;
        allDirty_ |= in.allDirty || dirty_.size() + in.dirty.size() > kMaxDirty;
        if (allDirty_) dirty_.clear();
        else dirty_.insert(dirty_.end(), in.dirty.begin(), in.dirty.end());
        in.dirty.clear();
        resized_ |= in.resized;
        in.allDirty = in.resized = false;
    }
    try {
        ComPtr<ID3D11Texture2D> tex;
        auto surface=latest.Surface();
        if (!surface) throw winrt::hresult_error(E_POINTER);
        auto access = surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        if (!access) throw winrt::hresult_error(E_POINTER);
        winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(tex.GetAddressOf())));
        if (!tex) throw winrt::hresult_error(E_POINTER);
        D3D11_TEXTURE2D_DESC desc{};
        tex->GetDesc(&desc);
        if ((UINT)content.Width>desc.Width || (UINT)content.Height>desc.Height) {
            // Do not describe a clipped texture as if it had the new size.
            // A static window may never invalidate itself after Recreate.
            clippedAt_=GetTickCount64();
            latest.Close();
            return false;
        }
        if (clippedAt_) allDirty_=resized_=true;
        clippedAt_=0;
        s.size=content;
        if (s.size.Width!=shiftFor_.cx || s.size.Height!=shiftFor_.cy) updateShift();
        if (s.current) s.current.Close();
        s.current = latest;
        s.currentTex = std::move(tex);
        ++frames_;
        lastFrameAt_ = GetTickCount64();
        return true;
    } catch (const winrt::hresult_error& e) {
        TLOG("wincapture: fetch %p failed 0x%08x", (void*)hwnd_, (unsigned)e.code());
        try { latest.Close(); } catch (...) {}
        return false;
    }
}

void WindowCapture::updateShift() {
    auto& s = *impl_;
    if (IsIconic(hwnd_)) return; // кадр — ещё до сворачивания, а окна на том месте уже нет: сдвиг прежний
    RECT wr{}, vis{};
    if (!GetWindowRect(hwnd_, &wr)) return;
    if (FAILED(DwmGetWindowAttribute(hwnd_, DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis)))) vis = wr;
    const POINT o = captureOrigin(hwnd_, wr, vis);
    const POINT sh{o.x - vis.left, o.y - vis.top};
    if (sh.x != shift_.x || sh.y != shift_.y)
        TLOG("wincapture: %p frame %dx%d starts at %ld,%ld from the visible window", (void*)hwnd_, s.size.Width, s.size.Height, sh.x, sh.y);
    shift_ = sh;
    shiftFor_ = SIZE{s.size.Width, s.size.Height};
    if (s.inbox) {
        s.inbox->originX = o.x - wr.left;
        s.inbox->originY = o.y - wr.top;
    }
}

ID3D11Texture2D* WindowCapture::texture() const { return impl_->currentTex.Get(); }
SIZE WindowCapture::size() const { return SIZE{impl_->size.Width, impl_->size.Height}; }

// ───────────────────────────── набор ─────────────────────────────

uint64_t WindowCaptures::estimatedBytes() const {
    uint64_t total=0;
    for (auto& capture: captures_) {
        const auto s=capture->size();
        if (s.cx>0 && s.cy>0) total+=uint64_t(s.cx)*s.cy*4*kBuffers;
    }
    return total;
}

void WindowCaptures::suspend(bool on) {
    if (on==suspended_) return;
    suspended_=on;
    if (!on) return;
    if (pruneTimer_ && pruneDue_) KillTimer(notify_,pruneTimer_);
    pruneDue_=0;
    for (auto& job:starting_) job->retire();
    for (auto& live:captures_) live->retire();
    starting_.clear();
    pending_.clear();
    captures_.clear();
    graveyard_.clear();
    lastWanted_.clear();
    kept_.clear();
    failedAt_.clear();
    servicePosted_=false;
}

void WindowCaptures::init(Device& dev, HWND notify, UINT_PTR pruneTimer) {
    suspended_=false;
    dev_ = &dev;
    notify_ = notify;
    pruneTimer_ = pruneTimer;
}

void WindowCaptures::requestPrune(UINT delayMs) {
    if (!pruneTimer_ || !notify_) return;
    const auto due = GetTickCount64() + delayMs;
    if (pruneDue_ && pruneDue_ <= due) return; // более позднее событие не откладывает освобождение
    if (SetTimer(notify_, pruneTimer_, delayMs, nullptr)) pruneDue_ = due;
}

bool WindowCaptures::takePruneTimer(UINT_PTR id) {
    if (!pruneTimer_ || id != pruneTimer_) return false;
    KillTimer(notify_, pruneTimer_);
    pruneDue_ = 0;
    if (!starting_.empty() || !graveyard_.empty() || !pending_.empty() ||
        std::any_of(captures_.begin(),captures_.end(),[](auto& c){return c->clippedAt_!=0;})) postService();
    return true;
}

WindowCapture* WindowCaptures::get(HWND hwnd) const {
    for (auto& c : captures_)
        if (c->window() == hwnd) return c.get();
    return nullptr;
}

bool WindowCaptures::pendingFor(HWND hwnd) const {
    return std::any_of(pending_.begin(), pending_.end(), [hwnd](const Pending& p) { return p.hwnd == hwnd; }) ||
           std::any_of(starting_.begin(), starting_.end(), [hwnd](const auto& c) { return c->window() == hwnd; });
}

void WindowCaptures::postService() {
    if (servicePosted_ || !notify_) return;
    servicePosted_=!!PostMessageW(notify_,WM_APP_WINCAPTURE,kService,0);
    if (!servicePosted_) requestPrune(50);
}

void WindowCaptures::want(HWND hwnd, int minIntervalMs) {
    if (!dev_ || !hwnd || suspended_) return;
    if (pending_.size()>=48 && !get(hwnd)) return;
    lastWanted_[hwnd] = GetTickCount64();
    if (get(hwnd) || pendingFor(hwnd)) return;
    if (auto it = failedAt_.find(hwnd); it != failedAt_.end() && GetTickCount64() - it->second < 1000) return;
    pending_.push_back(Pending{hwnd, minIntervalMs});
    requestPrune((UINT)kGraceMs); // одноразовый захват для открытия окна или предварительного просмотра
    postService();
}

void WindowCaptures::retry(HWND hwnd) {
    failedAt_.erase(hwnd);
    if (!dev_ || !hwnd || suspended_ || pending_.size()>=48 || !lastWanted_.count(hwnd) || get(hwnd) || pendingFor(hwnd)) return; // не нужен, идёт или запускается
    pending_.push_back(Pending{hwnd, 0});
    postService();
}

void WindowCaptures::release(HWND hwnd) {
    kept_.erase(std::remove(kept_.begin(), kept_.end(), hwnd), kept_.end());
    lastWanted_.erase(hwnd);
    failedAt_.erase(hwnd);
    for (auto& c:starting_) if (c->window()==hwnd) c->retire();
    starting_.erase(std::remove_if(starting_.begin(),starting_.end(),
        [&](const auto& c){return c->window()==hwnd;}),starting_.end());
    pending_.erase(std::remove_if(pending_.begin(), pending_.end(), [&](const Pending& p) { return p.hwnd == hwnd; }), pending_.end());
    for (size_t i = 0; i < captures_.size(); ++i)
        if (captures_[i]->window() == hwnd) {
            graveyard_.push_back(std::move(captures_[i]));
            captures_.erase(captures_.begin() + i);
            postService();
            break;
        }
}

void WindowCaptures::prune(const std::vector<HWND>& keep) {
    if (suspended_) return;
    const ULONGLONG now = GetTickCount64();
    // [M] Срок — с того мига, как окно стало не нужно, а не с последнего вызова: prune() зовут по событиям, и у активного
    // окна, которое долго ничего не меняло, «последний раз нужен» — давно. Его сворачивают — активным становится другое,
    // и захват останавливался тут же, раньше, чем Dock брал из него кадр: ни «Джинна», ни миниатюры (--genie-lab)
    for (HWND h : kept_)
        if (std::find(keep.begin(), keep.end(), h) == keep.end()) lastWanted_[h] = now;
    kept_ = keep;
    // При быстром переключении не держим десятки полных окон ещё 1,5 с.
    // Короткий запас нужен «Джинну» и скрытию в трей, живые потребители сохраняются.
    const auto grace = captures_.size()>6 || estimatedBytes()>(192ull<<20) ? 320ull : kGraceMs; // normally keep a warm frame
    for (HWND h : keep) lastWanted_[h] = now;
    // Ненужные захваты не закрываем сразу: у свернувшегося окна последний кадр ещё понадобится
    // (миниатюра и «Джинн»), а HSHELL_GETMINRECT может прийти и после смены активного окна
    for (size_t i = 0; i < captures_.size();) {
        HWND h = captures_[i]->window();
        auto lw = lastWanted_.find(h);
        const bool gone = !IsWindow(h);
        const bool expired=lw==lastWanted_.end() || now-lw->second>=grace ||
            (conserve_ && std::find(keep.begin(),keep.end(),h)==keep.end());
        if (gone || expired) {
            graveyard_.push_back(std::move(captures_[i]));
            captures_.erase(captures_.begin() + i);
            postService();
        } else {
            // Даже если новые события окон не придут, по окончании запаса ещё раз спросим,
            // нужен ли кадр. Запуск и остановка WGC по-прежнему только через service().
            if (std::find(keep.begin(), keep.end(), h) == keep.end())
                requestPrune((UINT)(grace - (now - lw->second)));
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
        it = IsWindow(it->first) && now-it->second<kGraceMs ? std::next(it) : lastWanted_.erase(it);
    for (auto it = failedAt_.begin(); it != failedAt_.end();)
        it = IsWindow(it->first) && now-it->second<1000 ? std::next(it) : failedAt_.erase(it);
}

void WindowCaptures::service() {
    servicePosted_ = false;
    if (suspended_ || !dev_) return;
    if (servicing_) {
        // Мы уже внутри service() ниже по стеку (сообщение пришло, пока система отвечала) — повторим потом
        postService();
        return;
    }
    servicing_ = true;
    bool started = false;
    const auto now=GetTickCount64();
    // Avoid restarting continuously during an interactive resize. Only a
    // clipped frame that stayed unchanged for 140 ms may need a second pool.
    for (auto& live:captures_) {
        const HWND h=live->window();
        if (!live->clippedAt_ || !IsWindowVisible(h) || IsIconic(h) ||
            !lastWanted_.count(h) || pendingFor(h)) continue;
        const auto due=std::max(live->clippedAt_+140,live->retryAt_);
        if (now<due) {requestPrune(UINT(due-now));continue;}
        if (starting_.size()>=4 || CaptureWorker::closer().congested() || CaptureWorker::starter().congested()) {
            requestPrune(250);break;
        }
        live->retryAt_=now+2000;
        auto c=std::make_shared<WindowCapture>(h);
        c->replacementDeadline_=now+1200;
        starting_.push_back(c);
        CaptureWorker::starter().run([c,device=dev_->dxgi,h,notify=notify_,interval=live->interval_] {
            c->startOn(device.Get(),h,notify,kFrames,interval);
            if (!*c->retired_) PostMessageW(notify,WM_APP_WINCAPTURE,kService,0);
        });
    }
    // Запущенные в фоне — в работу; ставшие ненужными, пока запускались (release, окно закрыли), — на остановку
    for (size_t i = 0; i < starting_.size();) {
        const int result = starting_[i]->startResult();
        if (result == 0) {
            ++i;
            continue;
        }
        auto& job=starting_[i];
        if (job->replacementDeadline_) {
            auto old=std::find_if(captures_.begin(),captures_.end(),
                [&](auto& live){return live->window()==job->window();});
            if (result>0 && old!=captures_.end() && (*old)->clippedAt_ && lastWanted_.count(job->window())) {
                if (job->fetch()) {
                    job->resized_=job->allDirty_=true;
                    job->frames_+=(*old)->frames_;
                    graveyard_.push_back(std::move(*old));
                    *old=std::move(job);
                    started=true;
                    PostMessageW(notify_,WM_APP_WINCAPTURE,kFrames,0);
                } else if (now<job->replacementDeadline_) {
                    ++i;
                    requestPrune(40);
                    continue;
                } else requestPrune(1200);
            } else if (result<0) requestPrune(2000);
            starting_.erase(starting_.begin()+i);
            continue;
        }
        auto c = std::move(starting_[i]);
        starting_.erase(starting_.begin() + i);
        const HWND h = c->window();
        if (result < 0) {
            // закрывать нечего — start() убрал за собой
            if (!lastWanted_.count(h)) continue;
            if (!c->sourceHidden()) {
                failedAt_[h] = GetTickCount64();
                continue;
            }
            // Окно оболочки ждало первый кадр — не ошибка: снимать, когда выйдет на экран (retry). Уже вышло, пока
            // запускались, — сразу ещё раз
            const HWND v = (HWND)GetPropW(h, kVisualWindowProp);
            if (v && IsWindowVisible(v) && lastWanted_.count(h) && pending_.size()<48) pending_.push_back(Pending{h, 0});
            continue;
        }
        failedAt_.erase(h);
        if (!IsWindow(h) || !lastWanted_.count(h)) {
            graveyard_.push_back(std::move(c));
            continue;
        }
        // The first FrameArrived can precede StartCapture's return.
        captures_.push_back(std::move(c));
        PostMessageW(notify_,WM_APP_WINCAPTURE,kFrames,0);
        TLOG("wincapture: started %p (%zu active)", (void*)h, captures_.size());
        started = true;
    }
    for (int step = 0; step < 32; ++step) {
        if (!graveyard_.empty()) {
            // Сначала вынимаем из списка, потом закрываем: Close() может прокачать сообщения
            auto dead = std::move(graveyard_.back());
            graveyard_.pop_back();
            const HWND h = dead->window();
            dead.reset();
            TLOG("wincapture: stopped %p (%zu active)", (void*)h, captures_.size());
            continue;
        }
        if (!pending_.empty()) {
            if (starting_.size()>=4 || CaptureWorker::closer().congested() || CaptureWorker::starter().congested()) break;
            const Pending p = pending_.front();
            pending_.erase(pending_.begin());
            if (!IsWindow(p.hwnd) || get(p.hwnd) || pendingFor(p.hwnd)) continue;
            // Запуск — в фоне; запущенный вернётся сюда (service по kService из фонового потока)
            auto c = std::make_shared<WindowCapture>(p.hwnd);
            starting_.push_back(c);
            CaptureWorker::starter().run([c, device=dev_->dxgi, hwnd=p.hwnd, notify=notify_, interval=p.minIntervalMs] {
                c->startOn(device.Get(),hwnd,notify,kFrames,interval);
                if (!*c->retired_) PostMessageW(notify,WM_APP_WINCAPTURE,kService,0);
            });
            continue;
        }
        break;
    }
    servicing_ = false;
    if (!graveyard_.empty()) postService();
    if (!starting_.empty() || !pending_.empty()) {
        CaptureWorker::starter().congested();
        CaptureWorker::closer().congested();
        requestPrune(pending_.empty() ? 1500 : 320);
    }
    if (started) {
        // В том числе если запуск задержался и предыдущий будильник уже прошёл.
        requestPrune((UINT)kGraceMs);
        if (onStarted) onStarted();
    }
}

bool WindowCaptures::fetchAll() {
    bool any = false;
    for (auto& c:captures_) {
        any |= c->fetch();
        if (c->clippedAt_) requestPrune(140);
    }
    for (auto& c:starting_) if (c->replacementDeadline_ && c->startResult()!=0) { postService(); break; }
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
    // Запускающий поток сам владеет захватом и COM-ссылкой DXGI. Он может
    // закончить после разрушения окна без утечки и без обращения к Device.
    suspend(true);
    pruneTimer_=0;
    dev_=nullptr;
    notify_=nullptr;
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
    RECT frame = whole ? windowRect : visible; // где кадр лежал на экране
    // Развёрнутое окно: кадр начинается не у видимой части (WindowCapture::shift) и он своего размера
    if (const POINT sh = c.shift(); !whole && (sh.x || sh.y))
        frame = RECT{visible.left + sh.x, visible.top + sh.y, visible.left + sh.x + s.cx, visible.top + sh.y + s.cy};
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

ComPtr<ID3D11Texture2D> WindowCaptures::stillFrame(HWND hwnd,const RECT& window,const RECT& visible) const {
    // Последний кадр, который уже принял UI. Без нового захвата, ожидания GPU, чтения на ЦП или mip-цепочки.
    auto c=get(hwnd);
    if (!dev_ || !c || !c->texture() || !c->frameCount()) return {};
    auto tex=c->texture();
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    if (!d.Width || !d.Height || d.Format!=DXGI_FORMAT_B8G8R8A8_UNORM || d.SampleDesc.Count!=1) return {};
    const RECT crop=frameCrop(*c,d,window,visible,visible);
    d.Width=crop.right-crop.left;
    d.Height=crop.bottom-crop.top;
    if (std::abs((LONG)d.Width-(visible.right-visible.left))>3 ||
        std::abs((LONG)d.Height-(visible.bottom-visible.top))>3 || uint64_t(d.Width)*d.Height>12'000'000) return {};
    d.Usage=D3D11_USAGE_DEFAULT;
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    d.CPUAccessFlags=d.MiscFlags=0;
    d.MipLevels=d.ArraySize=1;
    ComPtr<ID3D11Texture2D> out;
    if (FAILED(dev_->d3d->CreateTexture2D(&d,nullptr,&out))) return {};
    const D3D11_BOX box{(UINT)crop.left,(UINT)crop.top,0,(UINT)crop.right,(UINT)crop.bottom,1};
    dev_->ctx->CopySubresourceRegion(out.Get(),0,0,0,0,tex,0,&box);
    return out;
}

static bool reusableFrame(ID3D11Texture2D* texture,ID3D11Device* device,const D3D11_TEXTURE2D_DESC& want) {
    if (!texture) return false;
    D3D11_TEXTURE2D_DESC have{};
    texture->GetDesc(&have);
    UINT levels=1;
    for (auto n=std::max(want.Width,want.Height);n>1;n>>=1) ++levels;
    if (have.Width!=want.Width || have.Height!=want.Height || have.MipLevels!=levels ||
        have.Format!=want.Format || have.SampleDesc.Count!=want.SampleDesc.Count ||
        have.SampleDesc.Quality!=want.SampleDesc.Quality || have.ArraySize!=want.ArraySize ||
        have.Usage!=want.Usage || have.BindFlags!=want.BindFlags || have.MiscFlags!=want.MiscFlags ||
        have.CPUAccessFlags!=want.CPUAccessFlags) return false;
    ComPtr<ID3D11Device> owner;
    texture->GetDevice(&owner);
    return owner.Get()==device;
}

bool WindowCaptures::copyFrame(HWND hwnd, const RECT& windowRect, const RECT& visible, const RECT& part, ComPtr<ID3D11Texture2D>& out,
                               RECT& crop) {
    WindowCapture* c = get(hwnd);
    if (!c || !c->texture()) return false;
    c->fetch();
    ID3D11Texture2D* tex = c->texture();
    if (!tex) return false;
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
    if (out.Get()==tex || !reusableFrame(out.Get(),dev_->d3d.Get(),d)) {
        out.Reset();
        if (FAILED(dev_->d3d->CreateTexture2D(&d,nullptr,&out))) return false;
    }
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(dev_->d3d->CreateShaderResourceView(out.Get(),nullptr,&srv))) return false;
    dev_->ctx->CopySubresourceRegion(out.Get(), 0, 0, 0, 0, tex, 0, nullptr);
    dev_->ctx->GenerateMips(srv.Get());
    crop = frameCrop(*c, src, windowRect, visible, part);
    return true;
}

bool textureGrid(Device& dev, ID3D11Texture2D* tex, const RECT& crop, int cols, int rows, std::vector<uint8_t>& out) {
    if (!tex || cols <= 0 || rows <= 0) return false;
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    const LONG cw = crop.right - crop.left, ch = crop.bottom - crop.top;
    if (cw <= 0 || ch <= 0 || crop.left < 0 || crop.top < 0) return false;
    // Самая мелкая копия, где на клетку ещё хотя бы 2×2 точки: средние по клеткам — почти даром
    UINT level = 0;
    while (level + 1 < d.MipLevels && (cw >> (level + 1)) >= cols * 2 && (ch >> (level + 1)) >= rows * 2) ++level;
    const UINT lw = std::max<UINT>(1, d.Width >> level), lh = std::max<UINT>(1, d.Height >> level);
    D3D11_BOX box{};
    box.left = std::min<UINT>((UINT)crop.left >> level, lw - 1);
    box.top = std::min<UINT>((UINT)crop.top >> level, lh - 1);
    box.right = std::clamp<UINT>((UINT)crop.right >> level, box.left + 1, lw);
    box.bottom = std::clamp<UINT>((UINT)crop.bottom >> level, box.top + 1, lh);
    box.back = 1;
    const UINT bw = box.right - box.left, bh = box.bottom - box.top;
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = bw;
    sd.Height = bh;
    sd.MipLevels = sd.ArraySize = 1;
    sd.Format = d.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev.d3d->CreateTexture2D(&sd, nullptr, &staging))) return false;
    dev.ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex, level, &box);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(dev.ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    out.assign((size_t)cols * rows * 3, 0);
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c) {
            const UINT x0 = bw * (UINT)c / (UINT)cols, x1 = std::max(x0 + 1, bw * (UINT)(c + 1) / (UINT)cols);
            const UINT y0 = bh * (UINT)r / (UINT)rows, y1 = std::max(y0 + 1, bh * (UINT)(r + 1) / (UINT)rows);
            uint32_t s[3] = {}, n = 0;
            for (UINT y = y0; y < y1 && y < bh; ++y) {
                const uint8_t* row = static_cast<const uint8_t*>(m.pData) + (size_t)y * m.RowPitch;
                for (UINT x = x0; x < x1 && x < bw; ++x, ++n)
                    for (int k = 0; k < 3; ++k) s[k] += row[x * 4 + k];
            }
            uint8_t* o = &out[((size_t)r * cols + c) * 3];
            for (int k = 0; k < 3; ++k) o[k] = (uint8_t)(n ? s[k] / n : 0);
        }
    dev.ctx->Unmap(staging.Get(), 0);
    return true;
}

bool WindowCaptures::frameGrid(HWND hwnd, const RECT& windowRect, const RECT& visible, const RECT& part, int cols, int rows,
                               std::vector<uint8_t>& out) {
    ComPtr<ID3D11Texture2D> copy;
    RECT crop{};
    return copyFrame(hwnd, windowRect, visible, part, copy, crop) && textureGrid(*dev_, copy.Get(), crop, cols, rows, out);
}

bool WindowCaptures::frameLooksBlank(HWND hwnd) {
    WindowCapture* c = get(hwnd);
    if (!c || !c->texture()) return true;
    ID3D11Texture2D* tex = c->texture();
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    const SIZE s = c->size();
    const LONG w = std::min<LONG>(s.cx > 0 ? s.cx : (LONG)d.Width, (LONG)d.Width), h = std::min<LONG>(s.cy > 0 ? s.cy : (LONG)d.Height, (LONG)d.Height);
    constexpr int kCols = 10, kRows = 8; // реже — у тёмной программы с редкими элементами все точки попадали в фон
    if (w < kCols * 2 || h < kRows * 2) return true;
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = kCols;
    sd.Height = kRows;
    sd.MipLevels = sd.ArraySize = 1;
    sd.Format = d.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev_->d3d->CreateTexture2D(&sd, nullptr, &staging))) return false;
    // Точки — не у краёв (рамка и тень окна одного цвета у любой программы)
    for (int j = 0; j < kRows; ++j)
        for (int i = 0; i < kCols; ++i) {
            const UINT x = (UINT)(w * (2 * i + 1) / (2 * kCols)), y = (UINT)(h * (2 * j + 1) / (2 * kRows));
            const D3D11_BOX box{x, y, 0, x + 1, y + 1, 1};
            dev_->ctx->CopySubresourceRegion(staging.Get(), 0, (UINT)i, (UINT)j, 0, tex, 0, &box);
        }
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(dev_->ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    const uint8_t* first = static_cast<const uint8_t*>(m.pData);
    bool blank = true;
    for (int j = 0; j < kRows && blank; ++j) {
        const uint8_t* row = static_cast<const uint8_t*>(m.pData) + (size_t)j * m.RowPitch;
        for (int i = 0; i < kCols && blank; ++i)
            for (int k = 0; k < 3; ++k)
                if (std::abs((int)row[i * 4 + k] - (int)first[k]) > 6) blank = false;
    }
    dev_->ctx->Unmap(staging.Get(), 0);
    return blank;
}

bool WindowCaptures::readback(HWND hwnd, const RECT& windowRect, const RECT& visible, const RECT& part, int maxSide, IconImage& out) {
    // [M] Кадр окна целиком (~4 МБ) — копия в память и уменьшение на процессоре стоили 5–20 мс на окно в потоке окон; Win+D
    // сворачивает сразу несколько окон — «Джинн» вставал на 52 мс (журнал пользователя). Берём уменьшенную копию (mip, как у
    // «Джинна»), самую мелкую, где окно ещё не меньше maxSide
    ComPtr<ID3D11Texture2D> mips;
    RECT b{};
    if (!copyFrame(hwnd, windowRect, visible, part, mips, b)) return false;
    D3D11_TEXTURE2D_DESC d{};
    mips->GetDesc(&d);
    UINT level = 0;
    while (level + 1 < d.MipLevels && std::max(b.right - b.left, b.bottom - b.top) >> (level + 1) >= maxSide) ++level;
    const UINT mw = std::max(1u, d.Width >> level), mh = std::max(1u, d.Height >> level);
    D3D11_BOX box{std::min((UINT)b.left >> level, mw - 1), std::min((UINT)b.top >> level, mh - 1), 0, 0, 0, 1};
    box.right = std::clamp((UINT)b.right >> level, box.left + 1, mw);
    box.bottom = std::clamp((UINT)b.bottom >> level, box.top + 1, mh);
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
    dev_->ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, mips.Get(), level, &box);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(dev_->ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    downscaleBGRA(static_cast<const uint8_t*>(m.pData), m.RowPitch, (int)sd.Width, (int)sd.Height, maxSide, out, true);
    dev_->ctx->Unmap(staging.Get(), 0);
    TLOG("wincapture: readback %p frame %ux%u → %dx%d", (void*)hwnd, d.Width, d.Height, out.width, out.height);
    return out.valid();
}

} // namespace tahoe
