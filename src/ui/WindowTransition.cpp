#include "ui/WindowTransition.h"
#include "core/Log.h"
#include "platform/CaptureVisibility.h"
#include "HookProtocol.h"

#include <d3dcompiler.h>

namespace tahoe {

namespace {
constexpr wchar_t kClass[] = L"TahoeShell.WindowTransition";
constexpr size_t kMaxSlots = 3;      // одновременных анимаций; больше — окна просто появляются и исчезают сразу
constexpr int kMinSide = 120;        // окно меньше не анимируем: заставки, служебные окошки
constexpr double kWaitShowS = 0.15;  // окно не показалось за столько после вопроса крючка — передумали
constexpr double kHoldMaxS = 0.2;    // открытие: окно не вернулось на экран за столько после конца анимации — картинку всё равно прочь

// box: середина и половины размера окна на экране; shadow: сигма, непрозрачность, сдвиг вниз, радиус углов окна (всё в px окна-накладки);
// fill: серый подложки, её непрозрачность, на сколько px она меньше окна
constexpr char kHlsl[] = R"(
cbuffer CB : register(b0) { float4 box; float4 shadow; float4 fill; };
float4 VSMain(uint id : SV_VertexID) : SV_Position {
    float2 p = float2((id << 1) & 2, id & 2);
    return float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
}
float erfApprox(float x) {
    float s = sign(x), a = abs(x);
    float y = 1 + (0.278393 + (0.230389 + 0.078108 * (a * a)) * a) * a;
    y *= y;
    return s - s / (y * y);
}
float4 PSMain(float4 pos : SV_Position) : SV_Target {
    float2 p = pos.xy, c = box.xy, h = box.zw;
    float2 q = p - float2(c.x, c.y + shadow.z);
    float k = 1 / (1.41421 * shadow.x);
    float2 e = 0.5 * (float2(erfApprox((q.x + h.x) * k), erfApprox((q.y + h.y) * k)) - float2(erfApprox((q.x - h.x) * k), erfApprox((q.y - h.y) * k)));
    float a = e.x * e.y * shadow.y;
    // Под самим окном тени нет: иначе окно темнело бы, пока гаснет
    float2 d = abs(p - c) - h + shadow.w;
    float sd = length(max(d, 0)) + min(max(d.x, d.y), 0) - shadow.w;
    a *= saturate(sd + 0.5);
    // Подложка — чуть меньше окна: край картинки округлён до пикселя и не должен открывать её
    float inside = saturate(0.5 - sd - fill.z) * fill.y;
    float rest = a * (1 - inside);
    return float4(fill.x * inside, fill.x * inside, fill.x * inside, rest + inside);
}
)";
} // namespace

LRESULT CALLBACK WindowTransition::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void WindowTransition::init(Device& dev, Config& cfg, std::function<void()> requestFrame) {
    dev_ = &dev;
    cfg_ = &cfg;
    requestFrame_ = std::move(requestFrame);
    if (cfg.motion().windowTransition.enabled) ensurePipeline(); // без компиляции HLSL внутри ответа на закрытие
}

void WindowTransition::cancel() {
    clearHistory();
    for (auto& s: slots_) if (s->stage!=Stage::Free) finish(*s);
}

void WindowTransition::destroy() {
    cancel();
    for (auto& s : slots_) {
        if (s->thumb) DwmUnregisterThumbnail(s->thumb);
        s->surface.destroy();
        if (s->hwnd) DestroyWindow(s->hwnd);
    }
    slots_.clear();
    clearHistory();
    stillContext_.Reset();
    frame_={};
    report_={};
    quitting_.clear();
    vs_.Reset(); ps_.Reset(); cb_.Reset(); raster_.Reset(); blend_.Reset();
    dev_=nullptr;
    cfg_=nullptr;
}

double WindowTransition::now() const {
    LARGE_INTEGER c{}, f{};
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (double)c.QuadPart / (double)f.QuadPart;
}

bool WindowTransition::active() const {
    return std::any_of(slots_.begin(), slots_.end(), [](const auto& s) { return s->stage != Stage::Free; });
}

HWND WindowTransition::overlayOf(HWND window) const {
    for (auto& s : slots_)
        if (s->stage != Stage::Free && s->window == window) return s->hwnd;
    return nullptr;
}

void WindowTransition::quitting(DWORD pid, DWORD ms) {
    const auto tick = GetTickCount64();
    std::erase_if(quitting_, [tick](const auto& x) { return x.second <= tick; });
    quitting_[pid] = tick + ms;
}

bool WindowTransition::suitable(HWND w) const {
    if (!IsWindow(w) || !windowMotionAllowed(cfg_->motion().windowTransition.respectWindows)) return false;
    wchar_t cls[64] = L"";
    GetClassNameW(w, cls, (int)std::size(cls));
    static const wchar_t* const kSkip[] = {L"#32768", L"tooltips_class32", L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd",
                                           L"Windows.UI.Core.CoreWindow"};
    for (const wchar_t* s : kSkip)
        if (wcscmp(cls, s) == 0) return false;
    RECT r{};
    if (!GetWindowRect(w, &r) || r.right - r.left < kMinSide || r.bottom - r.top < kMinSide) return false;
    // Во весь экран без рамки (видео, презентация): анимировать нечего
    MONITORINFO mi{sizeof(mi)};
    const LONG_PTR style = GetWindowLongPtrW(w, GWL_STYLE);
    if ((style & WS_CAPTION) != WS_CAPTION && GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi) && r.left <= mi.rcMonitor.left &&
        r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom)
        return false;
    return true;
}

WindowTransition::Slot* WindowTransition::takeSlot() {
    for (auto& s : slots_)
        if (s->stage == Stage::Free) return s.get();
    if (slots_.size() >= kMaxSlots) return nullptr;
    slots_.push_back(std::make_unique<Slot>());
    return slots_.back().get();
}

bool WindowTransition::ensureWindow(Slot& s) {
    if (s.hwnd) return true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = wndProc;
        wc.hInstance = inst;
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
        registered = true;
    }
    s.hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClass, L"", WS_POPUP,
                             0, 0, 1, 1, nullptr, nullptr, inst, nullptr);
    if (!s.hwnd) return false;
    SetLayeredWindowAttributes(s.hwnd, 0, 255, LWA_ALPHA);
    capture::protect(s.hwnd);
    BOOL off = TRUE;
    DwmSetWindowAttribute(s.hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof(off));
    return true;
}

bool WindowTransition::ensurePipeline() {
    if (vs_) return true;
    auto build = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& out) {
        ComPtr<ID3DBlob> err;
        HRESULT hr = D3DCompile(kHlsl, sizeof(kHlsl) - 1, "window-transition.hlsl", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &err);
        if (FAILED(hr)) TLOG("window transition: %s failed: %s", entry, err ? (const char*)err->GetBufferPointer() : "?");
        return SUCCEEDED(hr);
    };
    ComPtr<ID3DBlob> vsb, psb;
    if (!build("VSMain", "vs_5_0", vsb) || !build("PSMain", "ps_5_0", psb)) return false;
    auto* d3d = dev_->d3d.Get();
    if (FAILED(d3d->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_))) return false;
    D3D11_BUFFER_DESC cd{};
    cd.ByteWidth = 48;
    cd.Usage = D3D11_USAGE_DYNAMIC;
    cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(d3d->CreateBuffer(&cd, nullptr, &cb_))) return false;
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    if (FAILED(d3d->CreateRasterizerState(&rd, &raster_))) return false;
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(d3d->CreateBlendState(&bd, &blend_))) return false;
    return SUCCEEDED(d3d->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_));
}

bool WindowTransition::attach(Slot& s, HWND window) {
    if (!ensureWindow(s) || !ensurePipeline()) return false;
    HRESULT hr = DwmRegisterThumbnail(s.hwnd, window, &s.thumb);
    if (FAILED(hr)) {
        TLOG("window transition: no thumbnail of %p (0x%08x)", (void*)window, (unsigned)hr);
        s.thumb = nullptr;
        return false;
    }
    s.frozen = s.resizing = false;
    s.cloak=nullptr;
    s.window = window;
    s.above = nullptr;
    s.shown = false;
    s.uncloakedAt = 0;
    s.scale = s.scaleY = 1;
    s.opacity = 1;
    s.offsetY = 0;
    wchar_t cls[64] = L"";
    GetClassNameW(window, cls, (int)std::size(cls));
    // Окно-предупреждение Windows: диалог, у которого нельзя ни сменить размер, ни свернуть (Таблица символов — не оно)
    s.alert = wcscmp(cls, L"#32770") == 0 && !(GetWindowLongPtrW(window, GWL_STYLE) & (WS_THICKFRAME | WS_MINIMIZEBOX));
    // [M] Материала окна (Mica, акрил) на эскизе нет — там прозрачно, и сквозь окно виден текст окон под ним (запись Проводника).
    // Окно своей формы (WS_EX_LAYERED: Claude) прозрачно на самом деле: ему подложки нет
    s.fill = !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_LAYERED);
    s.shownAt = s.lastFrame = 0;
    s.frames = 0;
    return true;
}

bool WindowTransition::place(Slot& s) {
    RECT vis=s.vis;
    if ((!s.frozen && FAILED(DwmGetWindowAttribute(s.window, DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis)))) || IsRectEmpty(&vis)) return false;
    s.vis = vis;
    // С запасом на тень и перелёт предупреждения
    const auto& m = cfg_->motion().windowTransition;
    const float dpi = (float)std::max<UINT>(96, GetDpiForWindow(s.window)) / 96.0f; // исходный монитор
    int mx = (int)std::ceil((m.shadow[1] * 3 + std::abs(m.shadow[2])) * dpi), my = mx;
    if (s.alert) {
        mx += (int)std::ceil((vis.right - vis.left) * (m.alertPeak - 1) / 2);
        my += (int)std::ceil((vis.bottom - vis.top) * (m.alertPeak - 1) / 2);
    }
    RECT b = s.resizing ? s.cover : vis;
    InflateRect(&b, mx, my);
    const int w = b.right - b.left, h = b.bottom - b.top;
    if (w<1 || h<1 || w>16384 || h>16384 || uint64_t(w)*h>24'000'000) return false;
    s.bounds = b;
    if (!SetWindowPos(s.hwnd, nullptr, b.left, b.top, w, h, SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER)) return false;
    if (!s.surface.hwnd()) {
        if (!s.surface.create(*dev_, s.hwnd, w, h)) return false;
    } else if (s.surface.width() != (UINT)w || s.surface.height() != (UINT)h) {
        if (!s.surface.resize(w, h)) return false;
    }
    return true;
}

void WindowTransition::keepAbove(Slot& s) {
    // Над окном могли встать другие накладки — смотрим сквозь них
    HWND prev = GetWindow(s.window, GW_HWNDPREV);
    for (bool own = true; own && prev;) {
        own = false;
        for (auto& o : slots_)
            if (o->hwnd == prev) own = true;
        if (own) prev = GetWindow(prev, GW_HWNDPREV);
    }
    if (s.shown && prev == s.above) return;
    s.above = prev;
    const bool top = (GetWindowLongPtrW(s.window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    const bool mine = (GetWindowLongPtrW(s.hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    constexpr UINT kFlags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    if (top != mine) SetWindowPos(s.hwnd, top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, kFlags);
    SetWindowPos(s.hwnd, prev ? prev : top ? HWND_TOPMOST : HWND_TOP, 0, 0, 0, 0, kFlags);
}

bool WindowTransition::applyThumbnail(Slot& s) {
    const float cx = (s.vis.left + s.vis.right) / 2.0f - s.bounds.left, cy = (s.vis.top + s.vis.bottom) / 2.0f - s.bounds.top + s.offsetY;
    const float hw = (s.vis.right - s.vis.left) / 2.0f * s.scale, hh = (s.vis.bottom - s.vis.top) / 2.0f * (s.closing ? s.scaleY : s.scale);
    DWM_THUMBNAIL_PROPERTIES tp{};
    tp.dwFlags = DWM_TNP_VISIBLE | DWM_TNP_RECTDESTINATION | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
    tp.fVisible = TRUE;
    tp.fSourceClientAreaOnly = FALSE;
    tp.opacity = (BYTE)std::lround(layerOpacity(s) * 255);
    tp.rcDestination = RECT{(LONG)std::lround(cx - hw), (LONG)std::lround(cy - hh), (LONG)std::lround(cx + hw), (LONG)std::lround(cy + hh)};
    if (IsRectEmpty(&tp.rcDestination)) tp.fVisible=FALSE;
    return SUCCEEDED(DwmUpdateThumbnailProperties(s.thumb,&tp));
}

// Эскиз и подложка — два слоя друг над другом: непрозрачность итога 1 − (1 − слой)². Чтобы непрозрачное окно гасло точно по кривой, каждому —
// такая, что итог равен s.opacity; материал окна, под которым только подложка, гаснет чуть раньше
float WindowTransition::layerOpacity(const Slot& s) const {
    const float a = std::clamp(s.opacity, 0.0f, 1.0f);
    return s.fill ? 1 - std::sqrt(1 - a) : a;
}

void WindowTransition::draw(Slot& s) {
    if (s.first ? !s.surface.waitReady(0) : !s.surface.ready()) return;
    s.dirty = false;
    ID3D11RenderTargetView* rtv = s.surface.beginFrame();
    if (!rtv) { s.dirty=true; return; }
    const auto& m = cfg_->motion().windowTransition;
    const float dpi = (float)std::max<UINT>(96, GetDpiForWindow(s.hwnd)) / 96.0f;
    const auto& canvas=s.resizing?s.cover:s.vis;
    const float cx = (canvas.left + canvas.right) / 2.0f - s.bounds.left, cy = (canvas.top + canvas.bottom) / 2.0f - s.bounds.top + s.offsetY;
    const float hw = (canvas.right - canvas.left) / 2.0f * s.scale, hh = (canvas.bottom - canvas.top) / 2.0f * (s.closing ? s.scaleY : s.scale);
    const float radius = IsZoomed(s.window) ? 0.0f : std::min({hw,hh,8.0f*dpi});
    const float gray = (float)(cfg_->isDark() ? m.fillDark : m.fillLight) / 255.0f;
    const float cb[12] = {cx, cy, hw, hh, (float)m.shadow[1] * dpi * s.scale, (float)m.shadow[0] * s.opacity, (float)m.shadow[2] * dpi * s.scale, radius,
                          gray, s.fill ? layerOpacity(s) : 0.0f, 1.0f, 0.0f};
    auto* ctx = dev_->ctx.Get();
    D3D11_MAPPED_SUBRESOURCE mp{};
    if (SUCCEEDED(ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) {
        memcpy(mp.pData, cb, sizeof(cb));
        ctx->Unmap(cb_.Get(), 0);
    }
    D3D11_VIEWPORT vp{0, 0, (float)s.surface.width(), (float)s.surface.height(), 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(raster_.Get());
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    const float blendFactor[4] = {0, 0, 0, 0};
    ctx->OMSetBlendState(blend_.Get(), blendFactor, 0xFFFFFFFF);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->PSSetShader(ps_.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    ctx->Draw(3, 0);
    ID3D11RenderTargetView* noRtv = nullptr;
    ctx->OMSetRenderTargets(1, &noRtv, nullptr);
    if (s.first) {
        // Снимок участвует только в первом кадре. Команду изменения размера дальше
        // получает композитор, повторных проходов шейдера по всему экрану нет.
        auto* d=stillContext_.Get();
        ComPtr<ID2D1Image> previous;
        d->GetTarget(&previous);
        D2D1_MATRIX_3X2_F transform;
        d->GetTransform(&transform);
        d->SetTarget(s.surface.d2dTarget());
        d->SetTransform(D2D1::Matrix3x2F::Identity());
        d->BeginDraw();
        d->DrawBitmap(s.first.Get(),D2D1::RectF(cx-hw,cy-hh,cx+hw,cy+hh),1,D2D1_INTERPOLATION_MODE_LINEAR);
        const HRESULT hr=d->EndDraw();
        d->SetTarget(previous.Get());
        d->SetTransform(transform);
        s.first.Reset();
        if (FAILED(hr)) { s.frozen=false; return; }
    }
    s.surface.present();
}

bool WindowTransition::show(Slot& s) {
    keepAbove(s);
    if (!applyThumbnail(s)) { finish(s); return false; }
    s.dirty = true;
    draw(s);
    dev_->flushCommit();
    if (!s.shown) ShowWindow(s.hwnd, SW_SHOWNOACTIVATE);
    s.shown = true;
    return true;
}

void WindowTransition::finish(Slot& s) {
    if (!s.closing && s.window) {
        const auto token=GetPropW(s.window,tahoehook::kOwnedCloak);
        if (token && (!s.cloak || token==s.cloak)) SetPropW(s.window,tahoehook::kRevealProp,token);
    }
    if (s.frozen || s.resizing) s.surface.setAppearance(1,1);
    s.resizing=false;
    s.first.Reset();
    s.frozen=false;
    if (s.thumb) DwmUnregisterThumbnail(s.thumb);
    s.thumb = nullptr;
    if (s.hwnd) ShowWindow(s.hwnd, SW_HIDE);
    // Большой буфер держать незачем, следующая анимация выделит свой
    if (s.surface.hwnd() && (s.surface.width() > 1 || s.surface.height() > 1)) s.surface.resize(1, 1);
    if (s.shown && (s.stage == Stage::Playing || s.stage == Stage::Holding)) ++played_;
    s.shown=s.seenHidden=s.dirty=false;
    s.window = nullptr;
    s.stage = Stage::Free;
}

void WindowTransition::remember(HWND window, RECT rect, RECT vis) {
    if (!frame_ || !cfg_ || !cfg_->motion().windowTransition.enabled ||
        closeStyle(cfg_->motion().windowTransition.closeStyle)==CloseStyle::None) { clearHistory(); return; }
    DWORD pid=0;
    if (window && (!GetWindowThreadProcessId(window,&pid) || !pid || IsIconic(window) || IsRectEmpty(&vis))) window=nullptr;
    if (window && (window!=front_.window || !EqualRect(&vis,&front_.visible)) && !suitable(window)) window=nullptr;
    if (front_.window && (front_.window!=window || front_.pid!=pid)) {
        previous_=front_;
        previous_.expires=GetTickCount64()+300;
    }
    if (window && previous_.window==window) previous_={};
    front_=window ? Saved{window,pid,rect,vis,0} : Saved{};
}

bool WindowTransition::hidden(HWND w) {
    // Нет перехвата, либо приложение обошло WM_WINDOWPOSCHANGING. Берём только
    // последнее активное окно и уже имеющийся кадр. Смена рабочих столов сюда не попадает.
    if (!dev_ || !cfg_ || !w || IsWindowVisible(w) || IsIconic(w) || overlayOf(w) ||
        !cfg_->motion().windowTransition.enabled || !windowMotionAllowed(cfg_->motion().windowTransition.respectWindows)) return false;
    const auto nowMs=GetTickCount64();
    Saved hit{};
    if (front_.window==w) hit=front_;
    else if (previous_.window==w && previous_.expires>=nowMs) hit=previous_;
    if (hit.window!=w || !hit.pid || (handled_==w && nowMs<handledUntil_)) return false;
    DWORD live=0;
    if (GetWindowThreadProcessId(w,&live) && live!=hit.pid) return false;
    if (auto q=quitting_.find(hit.pid); q!=quitting_.end() && q->second>nowMs) return false;
    const auto& m=cfg_->motion().windowTransition;
    if (closeStyle(m.closeStyle)==CloseStyle::None || m.closeDuration<=0) return false;
    if (front_.window==w) front_={};
    if (previous_.window==w) previous_={};
    const bool ok=still(hit,{});
    report(ok ? CloseResult::Hidden : CloseResult::Missing);
    return ok;
}

bool WindowTransition::still(const Saved& source, WindowPose initial) {
    const RECT vis=source.visible;
    const LONG w=vis.right-vis.left,h=vis.bottom-vis.top;
    if (!frame_ || w<kMinSide || h<kMinSide || w>8192 || h>8192 || uint64_t(w)*h>12'000'000) return false;
    auto s=takeSlot();
    if (!s || !ensureWindow(*s) || !ensurePipeline()) return false;
    if (!stillContext_ && FAILED(dev_->d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,&stillContext_))) return false;
    auto tex=frame_(source.window,source.rect,vis);
    if (!tex) return false;
    ComPtr<IDXGISurface> surface;
    if (FAILED(tex.As(&surface))) return false;
    const auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap1> bitmap;
    if (FAILED(stillContext_->CreateBitmapFromDxgiSurface(surface.Get(),&props,&bitmap))) return false;
    const auto& m=cfg_->motion().windowTransition;
    s->window=source.window;
    s->above=nullptr;
    s->closing=true;
    s->shown=s->alert=false;
    s->resizing=false;
    s->frozen=true;
    s->seenHidden=!IsWindowVisible(source.window);
    s->fill=false;
    s->stage=Stage::Playing;
    s->vis=vis;
    s->scale=s->scaleY=s->opacity=1;
    s->offsetY=0;
    if (!place(*s) || !s->surface.waitReady(0)) { finish(*s); return false; }
    s->close=CloseMotion::make(closeStyle(m.closeStyle),m.closeDuration,m.scale,(float)w,(float)h,
                               (float)GetDpiForWindow(s->hwnd)/96.f,initial,m.closeTuning);
    s->first=std::move(bitmap);
    s->dirty=true;
    draw(*s);
    if (s->dirty || !s->frozen) { finish(*s); return false; }
    s->surface.setAppearance(initial.scale,initial.opacity,initial.offsetY,initial.scaleY);
    dev_->flushCommit();
    if (IsWindow(s->window) && IsWindowVisible(s->window)) keepAbove(*s);
    else SetWindowPos(s->hwnd,HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOOWNERZORDER);
    ShowWindow(s->hwnd,SW_SHOWNOACTIVATE);
    s->shown=true;
    s->progress.setEpsilon(0.0005);
    s->progress.snap(0);
    s->progress.setTarget(1,m.spring);
    s->started=s->last=now();
    handled_=source.window;
    handledUntil_=GetTickCount64()+480;
    if (requestFrame_) requestFrame_();
    return true;
}

LRESULT WindowTransition::opening(HWND window) {
    for (auto& o:slots_) if (o->window==window && o->stage!=Stage::Free) finish(*o);
    if (handled_==window) handled_=nullptr;
    if (!dev_ || !cfg_->motion().windowTransition.enabled || !suitable(window)) return tahoehook::kTransitionLeave;
    const auto& m = cfg_->motion().windowTransition;
    const auto style=motion::opening(m.openStyle);
    if (style==motion::Open::None) return tahoehook::kTransitionNone;
    Slot* s = takeSlot();
    if (!s || !attach(*s, window)) return tahoehook::kTransitionNone;
    s->alert &= style==motion::Open::Classic;
    s->open=motion::OpenPath::make(style,m.openDuration,m.scale,1,1,1,cfg_->motion().effects);
    s->closing = false;
    s->stage = Stage::Waiting;
    s->started = now();
    s->deadline=s->started+kWaitShowS;
    if (requestFrame_) requestFrame_();
    // Срок — на случай, если оболочка не сможет вернуть окно раньше (Reveal); обычно окно возвращается сразу после анимации
    const double total = (s->alert ? m.hold + m.alertGrow + m.alertSettle : m.holdMax + s->open.duration) + m.unhideMargin + kWaitShowS;
    return std::min(tahoehook::kTransitionMaxMs,(LRESULT)std::lround(total * 1000));
}

// Windows решает, где именно окно окажется после разворота, включая ограничения
// WM_GETMINMAXINFO и панель задач. После ответа ждём его фактическую рамку, без Sleep.
LRESULT WindowTransition::resizing(HWND window,bool maximize) {
    constexpr auto skip=tahoehook::kTransitionLeave;
    if (!dev_ || !cfg_ || !cfg_->motion().windowTransition.enabled || overlayOf(window)) return skip;
    const auto kind=motion::sizing(cfg_->motion().windowTransition.resizeStyle);
    if (kind==motion::Resize::System || !suitable(window) || !IsWindowVisible(window) || IsIconic(window) ||
        (IsZoomed(window)!=FALSE)==maximize || !(GetWindowLongPtrW(window,GWL_STYLE)&WS_MAXIMIZEBOX)) return skip;
    RECT vis{};
    const auto monitor=MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(monitor,&mi) || FAILED(DwmGetWindowAttribute(window,DWMWA_EXTENDED_FRAME_BOUNDS,&vis,sizeof(vis))) ||
        IsRectEmpty(&vis) || IsRectEmpty(&mi.rcWork)) return skip;
    RECT cover{},overlap{};
    if (IntersectRect(&overlap,&vis,&mi.rcMonitor)) UnionRect(&cover,&vis,&mi.rcWork);
    else cover=vis;
    // Нельзя растягивать временную поверхность между удалёнными друг от друга мониторами.
    if (int64_t(cover.right)-cover.left>8192 || int64_t(cover.bottom)-cover.top>8192 ||
        (int64_t(cover.right)-cover.left)*(int64_t(cover.bottom)-cover.top)>12'000'000) return skip;
    auto* s=takeSlot();
    if (!s || !attach(*s,window)) return skip;
    s->closing=s->alert=false;
    s->stage=Stage::Resizing;
    s->resizing=true;
    s->maximizing=maximize;
    s->monitor=monitor;
    s->cover=cover;
    s->started=0;
    if (!place(*s)) { finish(*s); return skip; }
    s->layout=motion::ResizePath::make(kind,s->vis,s->vis,cfg_->motion().effects);
    transformShadow(*s);
    if (!show(*s)) return skip;
    constexpr double wait=.10;
    s->deadline=now()+wait;
    if (requestFrame_) requestFrame_();
    return std::min(tahoehook::kTransitionMaxMs,LRESULT(std::ceil((wait+s->layout.duration+.048)*1000)));
}

void WindowTransition::transformShadow(Slot& s) {
    const auto& a=s.cover;
    const auto& b=s.vis;
    const float x=float(b.right-b.left)/float(a.right-a.left), y=float(b.bottom-b.top)/float(a.bottom-a.top);
    s.surface.setAppearance(x,1,float((b.top-a.top)+(b.bottom-a.bottom))*.5f,y,float((b.left-a.left)+(b.right-a.right))*.5f);
}

bool WindowTransition::resizeFrame(Slot& s,double t) {
    if (MonitorFromWindow(s.window,MONITOR_DEFAULTTONEAREST)!=s.monitor)
        return false;
    RECT actual{};
    if (FAILED(DwmGetWindowAttribute(s.window,DWMWA_EXTENDED_FRAME_BOUNDS,&actual,sizeof(actual))) || IsRectEmpty(&actual))
        return false;
    const bool changed=(IsZoomed(s.window)!=FALSE)==s.maximizing;
    if (!s.started) {
        if (t>s.deadline) return false;
        if (!changed || EqualRect(&actual,&s.layout.from)) return true;
        if (actual.left<s.bounds.left || actual.right>s.bounds.right || actual.top<s.bounds.top || actual.bottom>s.bounds.bottom)
            return false;
        s.layout.to=actual;
        s.started=t;
    } else if (!changed || !EqualRect(&actual,&s.layout.to)) {
        return false; // повторный разворот, перетаскивание или другая фактическая рамка
    }
    s.vis=s.layout.at(t-s.started);
    transformShadow(s);
    keepAbove(s);
    if (!applyThumbnail(s)) return false;
    if (t-s.started>=s.layout.duration) {
        s.stage=Stage::Holding;
        s.started=t;
        SetPropW(s.window,tahoehook::kRevealProp,s.cloak);
    }
    return true;
}

LRESULT WindowTransition::closing(HWND window) {
    if (!dev_ || !cfg_ || !cfg_->motion().windowTransition.enabled) { report(CloseResult::Disabled); return tahoehook::kTransitionLeave; }
    if (!suitable(window)) {
        report(windowMotionAllowed(cfg_->motion().windowTransition.respectWindows) ? CloseResult::Excluded : CloseResult::Reduced);
        return tahoehook::kTransitionLeave;
    }
    if (usesStill(window)) return tahoehook::kTransitionNone;
    const auto& m = cfg_->motion().windowTransition;
    const auto style = closeStyle(m.closeStyle);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (auto it = quitting_.find(pid); it != quitting_.end()) {
        if (GetTickCount64() < it->second) return tahoehook::kTransitionNone;
        quitting_.erase(it);
    }
    // Окно уже открывается: закрыли, не дождавшись, — та же накладка
    WindowPose initial;
    for (auto& o : slots_)
        if (o->stage != Stage::Free && o->window == window) {
            if (o->shown && style != CloseStyle::Classic) initial = {o->scale, o->opacity, o->offsetY, o->closing ? o->scaleY : o->scale};
            finish(*o);
        }
    handled_=window;
    handledUntil_=GetTickCount64()+480;
    if (style == CloseStyle::None || m.closeDuration <= 0) { report(CloseResult::Instant); return tahoehook::kTransitionNone; }
    // Несколько окон одной программы подряд: у Mac выход из программы убирает окна разом, без анимации (E4)
    for (auto& o : slots_) {
        DWORD other = 0;
        if (o->closing && o->stage == Stage::Playing && o->window && GetWindowThreadProcessId(o->window, &other) && other == pid) {
            quitting(pid, 300);
            report(CloseResult::Busy);
            return tahoehook::kTransitionNone;
        }
    }
    // Окно с готовым кадром может закрыться сразу. Эффект больше не блокирует
    // интерфейс программы и не зависит от срока жизни исходного HWND.
    if (frame_) {
        Saved current{window,pid};
        if (GetWindowRect(window,&current.rect) &&
            SUCCEEDED(DwmGetWindowAttribute(window,DWMWA_EXTENDED_FRAME_BOUNDS,&current.visible,sizeof(RECT))) &&
            still(current,initial)) { report(CloseResult::Frame); return tahoehook::kTransitionNone; }
    }
    Slot* s = takeSlot();
    if (!s || !attach(*s, window)) { report(s ? CloseResult::Missing : CloseResult::Busy); return tahoehook::kTransitionLeave; }
    s->closing = true;
    s->stage = Stage::Playing;
    if (!place(*s)) {
        finish(*s);
        report(CloseResult::Missing);
        return tahoehook::kTransitionLeave;
    }
    s->close = CloseMotion::make(style, m.closeDuration, m.scale, (float)(s->vis.right - s->vis.left), (float)(s->vis.bottom - s->vis.top),
                                 (float)GetDpiForWindow(s->hwnd) / 96.f, initial, m.closeTuning);
    s->scale = initial.scale;
    s->scaleY = initial.scaleY;
    s->opacity = initial.opacity;
    s->offsetY = initial.offsetY;
    if (!show(*s)) { report(CloseResult::Missing); return tahoehook::kTransitionLeave; }
    report(CloseResult::Thumbnail);
    DwmFlush(); // картинка уже на экране, когда окно спрячут
    s->progress.setEpsilon(0.0005);
    s->progress.snap(0);
    s->progress.setTarget(1, m.spring);
    s->started = s->last = now();
    if (requestFrame_) requestFrame_();
    return (LRESULT)std::lround((s->close.duration + std::clamp(m.unhideMargin, 0.0, 0.05)) * 1000);
}

bool WindowTransition::tick() {
    const auto& m = cfg_->motion().windowTransition;
    const double t = now();
    bool running = false;
    for (auto& ps : slots_) {
        Slot& s = *ps;
        if (s.stage == Stage::Free) continue;
        if (s.frozen) {
            const bool visible=IsWindowVisible(s.window);
            if (!visible) s.seenHidden=true;
            if (visible && (s.seenHidden || t-s.started>0.090)) {
                // Быстрый повторный показ, отмена закрытия или новый HWND.
                finish(s);
                report(CloseResult::Interrupted);
                continue;
            }
        }
        if (!s.frozen && (!IsWindow(s.window) || (!s.closing && s.stage!=Stage::Waiting &&
            (!IsWindowVisible(s.window) || IsIconic(s.window))))) {
            finish(s);
            continue;
        }
        running = true;
        // Показ/разворот запускает UI-поток, а окно скрывается после возврата ответа.
        // Первый tick может успеть раньше. Пока заявка жива, ждём подтверждения
        // без блокировки. При истечении таймера или смене владельца копия не нужна.
        if (!s.closing && s.stage!=Stage::Holding) {
            const auto token=GetPropW(s.window,tahoehook::kOwnedCloak);
            if (!token && !s.cloak && t<s.deadline) continue;
            if (!token || (s.cloak && s.cloak!=token)) { finish(s);continue; }
            s.cloak=token;
        }
        switch (s.stage) {
        case Stage::Resizing:
            if (!resizeFrame(s,t)) finish(s);
            break;
        case Stage::Waiting: {
            const double age = t - s.started;
            if (!IsWindowVisible(s.window)) {
                if (age > kWaitShowS) finish(s);
                break;
            }
            if (!s.shownAt) {
                s.shownAt = s.lastFrame = t;
                if (wantCapture_ && !s.alert) wantCapture_(s.window);
            }
            // Окно появляется готовым: [M] Проводник рисует содержимое ещё ~190 мс после показа, частями
            const double shown = t - s.shownAt;
            if (const uint64_t n = captureFrames_ ? captureFrames_(s.window) : 0; n != s.frames) {
                s.frames = n;
                s.lastFrame = t;
            }
            const bool settled = s.frames > 0 && t - s.lastFrame >= m.settleQuiet;
            const double spare=.43-(s.alert ? m.alertGrow+m.alertSettle : s.open.duration);
            if (age<spare && (shown < m.hold || (!s.alert && !settled && shown < m.holdMax))) break;
            if (age>=.43) { finish(s);break; }
            TLOG("window transition: %p drawn after %.0f ms, %llu frames", (void*)s.window, shown * 1000, (unsigned long long)s.frames);
            if (!place(s)) {
                finish(s);
                break;
            }
            s.stage = Stage::Playing;
            s.progress.setEpsilon(0.0005);
            s.progress.snap(0);
            s.progress.setTarget(1, m.spring);
            s.progress.step(m.openSkip);
            s.started = s.last = t;
            s.open=motion::OpenPath::make(s.open.style,m.openDuration,m.scale,float(s.vis.right-s.vis.left),
                float(s.vis.bottom-s.vis.top),float(GetDpiForWindow(s.hwnd))/96.f,cfg_->motion().effects);
            const auto pose=s.open.at(0,float(s.progress.value()));
            s.scale=s.alert?.01f:pose.scale;
            s.opacity=pose.opacity;
            s.offsetY=pose.offsetY;
            if (!show(s)) break;
            break;
        }
        case Stage::Playing: {
            s.progress.step(std::clamp(t - s.last, 0.0, 0.05));
            s.last = t;
            const float k = (float)s.progress.value();
            const double age = t - s.started;
            if (s.closing) {
                if (age >= s.close.duration) {
                    finish(s);
                    break;
                }
                const auto pose = s.close.at(age, k);
                s.scale = pose.scale;
                s.scaleY = pose.scaleY;
                s.opacity = pose.opacity;
                s.offsetY = pose.offsetY;
            } else {
                const auto pose=s.open.at(age,k);
                s.scale=pose.scale;
                s.opacity=pose.opacity;
                s.offsetY=pose.offsetY;
                if (s.alert) {
                    const double settle = (age - m.alertGrow) / m.alertSettle;
                    const double x = std::clamp(settle, 0.0, 1.0);
                    s.scale = (float)(age < m.alertGrow ? std::max(0.01, m.alertPeak * std::pow(age / m.alertGrow, m.alertPower))
                                                        : m.alertPeak + (1 - m.alertPeak) * x * x * (3 - 2 * x));
                }
                if (age >= (s.alert ? m.alertGrow + m.alertSettle : s.open.duration)) {
                    s.scale = s.opacity = 1;
                    s.offsetY = 0;
                    s.stage = Stage::Holding;
                    s.started = t;
                    SetPropW(s.window,tahoehook::kRevealProp,s.cloak);
                }
            }
            if (s.frozen) {
                s.surface.setAppearance(s.scale,s.opacity,s.offsetY,s.scaleY);
                break;
            }
            keepAbove(s);
            if (!applyThumbnail(s)) { finish(s); break; }
            s.dirty = true;
            break;
        }
        case Stage::Holding: {
            // Картинка стоит на 100 %, пока настоящее окно не вернётся на экран; и ещё пару кадров — окно успело появиться
            DWORD cloaked = 0;
            DwmGetWindowAttribute(s.window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
            if (!cloaked && !s.uncloakedAt) s.uncloakedAt = t;
            DWM_TIMING_INFO ti{sizeof(ti)};
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            const double period = SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &ti)) && ti.qpcRefreshPeriod ? (double)ti.qpcRefreshPeriod / (double)f.QuadPart : 1.0 / 60;
            if ((s.uncloakedAt && t - s.uncloakedAt >= period * 2) || t - s.started > kHoldMaxS) finish(s);
            break;
        }
        default: break;
        }
    }
    return running;
}

void WindowTransition::render() {
    for (auto& s : slots_)
        if (s->stage != Stage::Free && s->dirty && s->surface.hwnd()) draw(*s);
}

} // namespace tahoe
