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
}

void WindowTransition::destroy() {
    for (auto& s : slots_) {
        if (s->thumb) DwmUnregisterThumbnail(s->thumb);
        s->surface.destroy();
        if (s->hwnd) DestroyWindow(s->hwnd);
    }
    slots_.clear();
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
    if (!IsWindow(w) || !windowMotionAllowed()) return false;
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
    s.window = window;
    s.above = nullptr;
    s.shown = false;
    s.uncloakedAt = 0;
    s.scale = 1;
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
    RECT vis{};
    if (FAILED(DwmGetWindowAttribute(s.window, DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis))) || IsRectEmpty(&vis)) return false;
    s.vis = vis;
    // С запасом на тень и перелёт предупреждения
    const auto& m = cfg_->motion().windowTransition;
    const float dpi = (float)std::max<UINT>(96, GetDpiForWindow(s.window)) / 96.0f;
    int mx = (int)std::ceil((m.shadow[1] * 3 + m.shadow[2]) * dpi), my = mx;
    if (s.alert) {
        mx += (int)std::ceil((vis.right - vis.left) * (m.alertPeak - 1) / 2);
        my += (int)std::ceil((vis.bottom - vis.top) * (m.alertPeak - 1) / 2);
    }
    RECT b = vis;
    InflateRect(&b, mx, my);
    const int w = b.right - b.left, h = b.bottom - b.top;
    s.bounds = b;
    SetWindowPos(s.hwnd, nullptr, b.left, b.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    if (!s.surface.hwnd()) {
        if (!s.surface.create(*dev_, s.hwnd, w, h)) return false;
    } else if (s.surface.width() != (UINT)w || s.surface.height() != (UINT)h) {
        s.surface.resize(w, h);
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

void WindowTransition::applyThumbnail(Slot& s) {
    const float cx = (s.vis.left + s.vis.right) / 2.0f - s.bounds.left, cy = (s.vis.top + s.vis.bottom) / 2.0f - s.bounds.top + s.offsetY;
    const float hw = (s.vis.right - s.vis.left) / 2.0f * s.scale, hh = (s.vis.bottom - s.vis.top) / 2.0f * s.scale;
    DWM_THUMBNAIL_PROPERTIES tp{};
    tp.dwFlags = DWM_TNP_VISIBLE | DWM_TNP_RECTDESTINATION | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
    tp.fVisible = TRUE;
    tp.fSourceClientAreaOnly = FALSE;
    tp.opacity = (BYTE)std::lround(layerOpacity(s) * 255);
    tp.rcDestination = RECT{(LONG)std::lround(cx - hw), (LONG)std::lround(cy - hh), (LONG)std::lround(cx + hw), (LONG)std::lround(cy + hh)};
    DwmUpdateThumbnailProperties(s.thumb, &tp);
}

// Эскиз и подложка — два слоя друг над другом: непрозрачность итога 1 − (1 − слой)². Чтобы непрозрачное окно гасло точно по кривой, каждому —
// такая, что итог равен s.opacity; материал окна, под которым только подложка, гаснет чуть раньше
float WindowTransition::layerOpacity(const Slot& s) const {
    const float a = std::clamp(s.opacity, 0.0f, 1.0f);
    return s.fill ? 1 - std::sqrt(1 - a) : a;
}

void WindowTransition::draw(Slot& s) {
    if (!s.surface.ready()) return;
    s.dirty = false;
    ID3D11RenderTargetView* rtv = s.surface.beginFrame();
    if (!rtv) return;
    const auto& m = cfg_->motion().windowTransition;
    const float dpi = (float)std::max<UINT>(96, GetDpiForWindow(s.hwnd)) / 96.0f;
    const float cx = (s.vis.left + s.vis.right) / 2.0f - s.bounds.left, cy = (s.vis.top + s.vis.bottom) / 2.0f - s.bounds.top + s.offsetY;
    const float hw = (s.vis.right - s.vis.left) / 2.0f * s.scale, hh = (s.vis.bottom - s.vis.top) / 2.0f * s.scale;
    const float radius = IsZoomed(s.window) ? 0.0f : 8.0f * dpi;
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
    s.surface.present();
}

void WindowTransition::show(Slot& s) {
    keepAbove(s);
    applyThumbnail(s);
    s.dirty = true;
    draw(s);
    dev_->flushCommit();
    if (!s.shown) ShowWindow(s.hwnd, SW_SHOWNOACTIVATE);
    s.shown = true;
}

void WindowTransition::finish(Slot& s) {
    if (s.thumb) DwmUnregisterThumbnail(s.thumb);
    s.thumb = nullptr;
    if (s.hwnd) ShowWindow(s.hwnd, SW_HIDE);
    // Большой буфер держать незачем, следующая анимация выделит свой
    if (s.surface.hwnd() && (s.surface.width() > 1 || s.surface.height() > 1)) s.surface.resize(1, 1);
    if (s.stage == Stage::Playing || s.stage == Stage::Holding) ++played_;
    s.window = nullptr;
    s.stage = Stage::Free;
}

LRESULT WindowTransition::opening(HWND window) {
    if (!dev_ || !cfg_->motion().windowTransition.enabled || !suitable(window)) return tahoehook::kTransitionLeave;
    const auto& m = cfg_->motion().windowTransition;
    Slot* s = takeSlot();
    if (!s || !attach(*s, window)) return tahoehook::kTransitionNone;
    s->closing = false;
    s->stage = Stage::Waiting;
    s->started = now();
    if (requestFrame_) requestFrame_();
    // Срок — на случай, если оболочка не сможет вернуть окно раньше (Reveal); обычно окно возвращается сразу после анимации
    const double total = (s->alert ? m.hold + m.alertGrow + m.alertSettle : m.holdMax + m.openDuration) + m.unhideMargin;
    return (LRESULT)std::lround(total * 1000);
}

LRESULT WindowTransition::closing(HWND window) {
    if (!dev_ || !cfg_->motion().windowTransition.enabled || !suitable(window)) return tahoehook::kTransitionLeave;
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
            if (o->shown && style != CloseStyle::Classic) initial = {o->scale, o->opacity, o->offsetY};
            finish(*o);
        }
    if (style == CloseStyle::None || m.closeDuration <= 0) return tahoehook::kTransitionNone;
    // Несколько окон одной программы подряд: у Mac выход из программы убирает окна разом, без анимации (E4)
    for (auto& o : slots_) {
        DWORD other = 0;
        if (o->closing && o->stage == Stage::Playing && o->window && GetWindowThreadProcessId(o->window, &other) && other == pid) {
            quitting(pid, 300);
            return tahoehook::kTransitionNone;
        }
    }
    Slot* s = takeSlot();
    if (!s || !attach(*s, window)) return tahoehook::kTransitionNone;
    s->closing = true;
    s->stage = Stage::Playing;
    if (!place(*s)) {
        DwmUnregisterThumbnail(s->thumb);
        s->thumb = nullptr;
        s->stage = Stage::Free;
        return tahoehook::kTransitionNone;
    }
    s->close = CloseMotion::make(style, m.closeDuration, m.scale, (float)(s->vis.right - s->vis.left), (float)(s->vis.bottom - s->vis.top),
                                 (float)GetDpiForWindow(s->hwnd) / 96.f, initial, m.closeTuning);
    s->scale = initial.scale;
    s->opacity = initial.opacity;
    s->offsetY = initial.offsetY;
    show(*s);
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
        if (!IsWindow(s.window)) {
            finish(s);
            continue;
        }
        running = true;
        switch (s.stage) {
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
            if (shown < m.hold || (!s.alert && !settled && shown < m.holdMax)) break;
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
            s.scale = s.alert ? 0.01f : (float)(m.scale + (1 - m.scale) * s.progress.value());
            show(s);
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
                s.opacity = pose.opacity;
                s.offsetY = pose.offsetY;
            } else {
                s.scale = (float)m.scale * (1 - k) + k;
                if (s.alert) {
                    const double settle = (age - m.alertGrow) / m.alertSettle;
                    const double x = std::clamp(settle, 0.0, 1.0);
                    s.scale = (float)(age < m.alertGrow ? std::max(0.01, m.alertPeak * std::pow(age / m.alertGrow, m.alertPower))
                                                        : m.alertPeak + (1 - m.alertPeak) * x * x * (3 - 2 * x));
                }
                if (age >= (s.alert ? m.alertGrow + m.alertSettle : m.openDuration)) {
                    s.scale = 1;
                    s.stage = Stage::Holding;
                    s.started = t;
                    SetPropW(s.window, tahoehook::kRevealProp, reinterpret_cast<HANDLE>(1));
                }
            }
            keepAbove(s);
            applyThumbnail(s);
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
