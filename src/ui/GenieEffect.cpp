#include "ui/GenieEffect.h"
#include "platform/WindowCapture.h"
#include "platform/WindowAnimations.h"
#include "core/Log.h"
#include "platform/CaptureVisibility.h"

#include <d3dcompiler.h>

namespace tahoe {

namespace {
constexpr wchar_t kGenieClass[] = L"TahoeShell.Genie";
// Сетка: столбцов × строк квадов. [M] 64 строки на высоту окна давали заметные изломы на изгибе воронки (пользователь:
// «края не плавные») — 160 строк: изгиб гладкий, вершин ~4 тыс. — пустяк для CPU
constexpr int kCols = 24, kRows = 160;
// Край сетки раздвигается наружу на столько px, а шейдер гасит его по расстоянию до края — сглаживание без MSAA
constexpr float kEdgePx = 1.5f;
constexpr int kVertexFloats = 6; // позиция, координаты в кадре окна, доля по ширине и высоте сетки
// Обратный «Джинн» доиграл, окно разворачивается под последним кадром: картинка держится, пока окно не пробудет на
// экране kRevealS (его поток мог быть занят) и не нарисует своё содержимое (setRevealReady), но не дольше kReverseHoldS.
// [M] Steam после разворачивания ~70 мс показывает чёрное вместо содержимого — по одним 50 мс картинка уходила раньше,
// и на кадр было видно чёрное окно (видео пользователя)
// [M] Держать — пока окно не нарисует то же, что на картинке, или хотя бы столько же содержимого (Dock::checkReveal):
// Проводник после разворачивания 75–105 мс показывает почти пустое окно — по «не сплошному цвету» (заголовок уже есть)
// картинка уходила раньше, и пустое окно мигало (лаборатория, ext-explorer); не дольше 0.6 с
constexpr double kRevealS = 0.05, kReverseHoldS = 0.6;
constexpr UINT WM_WATCH_WINDOW = WM_APP + 1; // потоку сторожа: следить за сдвигами окна lParam

// [M] Окно эффекта готово заранее (видимое и пустое) и с полями накрывало монитор целиком — Windows принимала его за
// полноэкранную программу (SHQueryUserNotificationState → QUNS_BUSY, пока работает оболочка): гасила свои баннеры
// уведомлений, включала «Не беспокоить в полноэкранном режиме». Верхний ряд пикселей монитора не накрываем — он под
// строкой меню, «Джинна» там не видно (опыт 02.11.2026: окно с top+1 — сразу QUNS_ACCEPTS_NOTIFICATIONS)
void avoidFullscreen(RECT& r) {
    // Каждый монитор, который окно накрыло бы целиком, — без верхнего ряда
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
            RECT& b = *reinterpret_cast<RECT*>(lp);
            MONITORINFO mi{sizeof(mi)};
            if (GetMonitorInfoW(m, &mi) && b.left <= mi.rcMonitor.left && b.top <= mi.rcMonitor.top && b.right >= mi.rcMonitor.right &&
                b.bottom >= mi.rcMonitor.bottom)
                b.top = mi.rcMonitor.top + 1;
            return TRUE;
        },
        (LPARAM)&r);
}

// alpha: x — прозрачность картинки, yz — размер кадра окна в px, w — скругление его углов в px (0 — прямые); shape.x —
// показатель угла (2 — дуга, у окон оболочки — суперэллипс |x|ⁿ + |y|ⁿ = rⁿ, как render/Draw2D makeContinuousRect)
constexpr char kGenieHlsl[] = R"(
cbuffer CB : register(b0) { float4 alpha; float4 shape; };
struct VSIn { float2 pos : POSITION; float2 uv : TEXCOORD0; float2 local : TEXCOORD1; };
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float2 local : TEXCOORD1; };
VSOut VSMain(VSIn i) { VSOut o; o.pos = float4(i.pos, 0, 1); o.uv = i.uv; o.local = i.local; return o; }
Texture2D tex : register(t0);
SamplerState smp : register(s0);
// Кадр окна премультиплицирован; у окон с Mica/акрилом фон в кадре полупрозрачный (материал рисует DWM) —
// показываем его непрозрачным цветом самого окна; почти прозрачное (скруглённые углы окна) — прозрачным, с мягким
// переходом. Край сетки сглажен: local — доля по ширине и высоте сетки (0…1 внутри, за краем — меньше 0 и больше 1),
// покрытие пикселя — по расстоянию до края в пикселях
float4 PSMain(VSOut i) : SV_Target {
    float4 c = tex.Sample(smp, i.uv);
    float2 gx = ddx(i.local), gy = ddy(i.local);
    float2 perPx = max(sqrt(gx * gx + gy * gy), 1e-6);
    float2 d = min(i.local, 1 - i.local) / perPx;
    float cover = saturate(min(d.x, d.y) + 0.5);
    // Углы — по форме окна на экране: в кадре захвата их нет (у окна с рамкой там полупрозрачный чёрный, у окна со своим
    // заголовком — непрозрачный цвет окна), и из-под скруглённых углов окна был виден квадрат. Расстояние — в px кадра
    float2 px = i.local * alpha.yz;
    float2 inCorner = max(alpha.w - min(px, alpha.yz - px), 0);
    float n = max(shape.x, 1);
    float dist = n == 2 ? length(inCorner) : pow(pow(inCorner.x, n) + pow(inCorner.y, n), 1 / n);
    cover *= alpha.w > 0 ? saturate(alpha.w - dist + 0.5) : 1;
    float a = saturate((c.a - 0.02) / 0.08) * cover * alpha.x;
    return float4(c.rgb / max(c.a, 1e-4) * a, a);
}
)";

float smoothstep01(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3 - 2 * x);
}

// Анимации DWM окна (открытие, сворачивание, разворачивание): выключить или вернуть. Чужому окну — можно (в отличие
// от DWMWA_CLOAK); окну администратора — общим переключателем Windows (platform/WindowAnimations)
void setTransitions(HWND w, bool on) { winanim::setForWindow(w, on); }

// Скругление углов окна на экране, px: Windows 11 — 8 при 100 % (4 — «маленькое», если программа его попросила); у
// развёрнутого окна (и у того, что развернётся из Dock развёрнутым) углы прямые. [M] Пользователь, 30.10.2026: перед
// сворачиванием из-под углов окна виден квадрат — в кадре захвата скругления нет (--genie-lab «corners»: у окна с рамкой
// за углом полупрозрачный чёрный, a15–47; у окна со своим заголовком — непрозрачный цвет окна).
// TAHOE_LAB_SQUARE_PICTURE — без скругления, как раньше (--genie-lab: сравнение «corner leak»)
float cornerRadius(HWND w, float* exponent = nullptr) {
    static const bool square = GetEnvironmentVariableW(L"TAHOE_LAB_SQUARE_PICTURE", nullptr, 0) > 0;
    if (exponent) *exponent = 2;
    if (!w || square || IsZoomed(w)) return 0;
    // Окно оболочки (TahoeWindow): свой «непрерывный» угол — из свойств окна
    if (const INT_PTR r = (INT_PTR)GetPropW(w, kCornerRadiusProp); r > 0) {
        if (exponent) *exponent = std::max(1.0f, (float)(INT_PTR)GetPropW(w, kCornerExponentProp) / 100.0f);
        return (float)r / 100.0f;
    }
    WINDOWPLACEMENT wp{sizeof(wp)};
    if (IsIconic(w) && GetWindowPlacement(w, &wp) && (wp.flags & WPF_RESTORETOMAXIMIZED)) return 0;
    DWM_WINDOW_CORNER_PREFERENCE pref = DWMWCP_DEFAULT;
    DwmGetWindowAttribute(w, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof(pref));
    if (pref == DWMWCP_DONOTROUND) return 0;
    return (pref == DWMWCP_ROUNDSMALL ? 4.0f : 8.0f) * (float)std::max<UINT>(96, GetDpiForWindow(w)) / 96.0f;
}
} // namespace

LRESULT CALLBACK GenieEffect::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void GenieEffect::init(Device& dev, Config& cfg, std::function<void()> requestFrame) {
    dev_ = &dev;
    cfg_ = &cfg;
    requestFrame_ = std::move(requestFrame);
}

void GenieEffect::destroy() {
    stopWatch();
    arm(nullptr);
    cancelPrepared();
    if (atEnd_) { // выходим посреди обратного «Джинна» — окно всё равно развернуть
        auto f = std::move(atEnd_);
        atEnd_ = nullptr;
        f();
    }
    restoreTransitions();
    active_ = false;
    surface_.destroy();
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    if (underlay_) DestroyWindow(underlay_);
    underlay_ = nullptr;
    underlayFor_ = nullptr;
}

bool GenieEffect::ensureWindow(const RECT& bounds) {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!hwnd_) {
        static bool registered = false;
        if (!registered) {
            WNDCLASSEXW wc{sizeof(wc)};
            wc.lpfnWndProc = wndProc;
            wc.hInstance = inst;
            wc.lpszClassName = kGenieClass;
            RegisterClassExW(&wc);
            registered = true;
        }
        hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW |
                                    WS_EX_NOACTIVATE,
                                kGenieClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, nullptr);
        if (!hwnd_) return false;
        SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
        capture::protect(hwnd_);
        BOOL noTransitions = TRUE;
        DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
    }
    const int w = std::max<LONG>(1, bounds.right - bounds.left), h = std::max<LONG>(1, bounds.bottom - bounds.top);
    // Окно уже там (stage) — каждая миллисекунда на счету: SetWindowPos — около миллисекунды (--genie-lab)
    if (staged_ && surface_.hwnd() && EqualRect(&bounds, &bounds_)) return true;
    // Картинка на новом месте показала бы прежний кадр — убираем, вызывающий нарисует и покажет (showWithFrame)
    if (!EqualRect(&bounds, &bounds_) && surface_.hwnd()) surface_.setContentVisible(false);
    // [M] Сразу под Dock (rec24: у Mac окно уходит под стекло Dock, миниатюра в Dock — поверх него); над Dock воронка
    // ложилась на плашку и значки — «выглядит странно» (пользователь)
    HWND after = under_ && IsWindow(under_) ? under_ : HWND_TOPMOST;
    SetWindowPos(hwnd_, after, bounds.left, bounds.top, w, h, SWP_NOACTIVATE);
    if (!surface_.hwnd()) {
        if (!surface_.create(*dev_, hwnd_, w, h, true)) return false; // показ и прятанье — сразу: показывает и сторож
        surface_.setContentVisible(false);
    } else if (surface_.width() != (UINT)w || surface_.height() != (UINT)h) {
        surface_.resize(w, h);
    }
    bounds_ = bounds;
    return true;
}

bool GenieEffect::ensurePipeline() {
    if (vs_) return true;
    auto build = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& out) {
        ComPtr<ID3DBlob> err;
        HRESULT hr = D3DCompile(kGenieHlsl, sizeof(kGenieHlsl) - 1, "genie.hlsl", nullptr, nullptr, entry, target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &err);
        if (FAILED(hr)) TLOG("genie: %s failed: %s", entry, err ? (const char*)err->GetBufferPointer() : "?");
        return SUCCEEDED(hr);
    };
    ComPtr<ID3DBlob> vsb, psb;
    if (!build("VSMain", "vs_5_0", vsb) || !build("PSMain", "ps_5_0", psb)) return false;
    auto* d3d = dev_->d3d.Get();
    if (FAILED(d3d->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_))) return false;
    if (FAILED(d3d->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_))) return false;
    D3D11_INPUT_ELEMENT_DESC il[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(d3d->CreateInputLayout(il, 3, vsb->GetBufferPointer(), vsb->GetBufferSize(), &layout_))) return false;
    D3D11_BUFFER_DESC vd{};
    vd.ByteWidth = (UINT)((kCols + 1) * (kRows + 1) * kVertexFloats * sizeof(float));
    vd.Usage = D3D11_USAGE_DYNAMIC;
    vd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(d3d->CreateBuffer(&vd, nullptr, &vb_))) return false;
    std::vector<uint32_t> idx;
    idx.reserve((size_t)kCols * kRows * 6);
    for (int r = 0; r < kRows; ++r)
        for (int c = 0; c < kCols; ++c) {
            uint32_t a = (uint32_t)(r * (kCols + 1) + c), b = a + 1, d2 = a + (kCols + 1), e = d2 + 1;
            idx.insert(idx.end(), {a, b, d2, b, e, d2});
        }
    indexCount_ = (UINT)idx.size();
    D3D11_BUFFER_DESC id{};
    id.ByteWidth = (UINT)(idx.size() * sizeof(uint32_t));
    id.Usage = D3D11_USAGE_IMMUTABLE;
    id.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA init{idx.data(), 0, 0};
    if (FAILED(d3d->CreateBuffer(&id, &init, &ib_))) return false;
    D3D11_BUFFER_DESC cd{};
    cd.ByteWidth = 32;
    cd.Usage = D3D11_USAGE_DYNAMIC;
    cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(d3d->CreateBuffer(&cd, nullptr, &cb_))) return false;
    // Анизотропная: окно в воронке сжато в основном поперёк (строки узкие, а высота почти та же) — обычная выборка по
    // mip размыла бы его и вдоль
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_ANISOTROPIC;
    sd.MaxAnisotropy = 8;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    d3d->CreateSamplerState(&sd, &sampler_);
    D3D11_BLEND_DESC bd{};
    auto& rt = bd.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = D3D11_BLEND_ONE;
    rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D11_BLEND_ONE;
    rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    d3d->CreateBlendState(&bd, &blend_);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    d3d->CreateRasterizerState(&rd, &raster_);
    return sampler_ && blend_ && raster_;
}

// Анимации DWM окна — снова как были (выключали на время «Джинна»); у активного окна они выключены и так (arm)
void GenieEffect::restoreTransitions() {
    if (transitionsOff_ != armed_) setTransitions(transitionsOff_, true);
    transitionsOff_ = nullptr;
}

void GenieEffect::arm(HWND window) {
    if (window == armed_) return;
    const HWND old = armed_;
    armed_ = window;
    armSuspended_ = false;
    dropUnderlay(); // подкладка — под прежним активным окном
    // Прежнее активное окно — как было; если его сейчас держит «Джинн», вернёт он сам, когда доиграет
    if (old && old != prepared_ && old != transitionsOff_) setTransitions(old, true);
    if (window) setTransitions(window, false);
}

void GenieEffect::suspendArm(HWND window) {
    if (!window || window != armed_ || window == prepared_ || window == transitionsOff_) return;
    armSuspended_ = true;
    dropStandBy();
    dropUnderlay();
    setTransitions(window, true);
}

void GenieEffect::resumeArm() {
    if (!armSuspended_) return;
    armSuspended_ = false;
    setTransitions(armed_, false);
}

void GenieEffect::stage(const RECT& from, const RECT& area) {
    // Сторож уже показал картинку свернувшегося окна, а поток окон о сворачивании ещё не слышал — окно эффекта не трогать
    if (!dev_ || active_ || prepared_ || fastShown_.load() || !ensurePipeline()) return;
    // [M] Окно сдвинула сама программа (не перетаскиванием — тогда suspendArm): окно эффекта прежнее (весь монитор), а
    // картинка наготове и подкладка — на прежнем месте окна, до его следующей перерисовки (--genie-lab: окно вернули на
    // место — подкладка не легла)
    if (standBy_ && !EqualRect(&from, &from_)) {
        dropStandBy();
        dropUnderlay();
    }
    RECT bounds;
    UnionRect(&bounds, &from, &area);
    InflateRect(&bounds, 4, 4);
    avoidFullscreen(bounds);
    if (hwnd_ && staged_ && EqualRect(&bounds, &bounds_)) return;
    dropStandBy(); // картинка нарисована для прежнего места
    dropUnderlay();
    const bool resized = !hwnd_ || bounds.right - bounds.left != bounds_.right - bounds_.left || bounds.bottom - bounds.top != bounds_.bottom - bounds_.top;
    if (!ensureWindow(bounds)) return;
    // Новый размер — сразу и пустой кадр: цепочка кадров «разогрета», и при показе в ней нет старой картинки
    if (resized && surface_.ready()) {
        surface_.beginFrame();
        surface_.present();
    }
    // [M] Окно — показанное и пустое (визуал обрезан в ноль — Surface::setContentVisible): картинке останется Present и
    // Commit. ShowWindow окна эффекта — ~2 мс (--genie-lab), а у свёрнутого без предупреждения окна в запасе 3–5 мс
    if (!IsWindowVisible(hwnd_)) ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    staged_ = true;
}

void GenieEffect::trimIdle() {
    if (active_ || prepared_ || fastShown_.load()) return;
    unstage();
    frame_.Reset();
    frameSrv_.Reset();
    if (surface_.hwnd()) {
        surface_.setContentVisible(false);
        surface_.resize(1,1);
        bounds_={};
    }
}

void GenieEffect::unstage() {
    staged_ = false;
    dropStandBy();
    dropUnderlay();
    // [M] Сторож уже показал картинку свернувшегося окна: о смене активного окна поток окон бывает слышит раньше, чем о
    // сворачивании (--genie-lab, поток окон занят 25 мс) — и прятал окно эффекта вместе с картинкой: три кадра без окна.
    // Спрячет hideWindow, когда «Джинн» доиграет (или settleFastShow)
    if (hwnd_ && !active_ && !prepared_ && !fastShown_.load()) {
        ShowWindow(hwnd_,SW_HIDE);
        frame_.Reset();
        frameSrv_.Reset();
    }
}

ComPtr<ID3D11Texture2D> GenieEffect::standbyTarget(HWND window,const RECT& shown) const {
    if (!window || window!=armed() || window!=standBy_ || !staged_ || visible() || fastShown_.load() ||
        window!=fastWindow_.load() || underlaid() || surface_.contentVisible() || !frameSrv_ ||
        !EqualRect(&shown,&from_)) return {};
    return frame_;
}

bool GenieEffect::standBy(HWND window, ComPtr<ID3D11Texture2D> frame, const RECT& crop, const RECT& from, const RECT& area) {
    standByWhy_ = !dev_ || !frame || !window ? "nothing to draw" : active_ || prepared_ ? "genie busy" : !ensurePipeline() ? "no pipeline" : nullptr;
    if (standByWhy_) return false;
    stage(from, area);
    standByWhy_ = !staged_ ? "not staged" : surface_.contentVisible() ? "picture shown" : !surface_.ready() ? "surface not ready" : nullptr;
    if (standByWhy_) return false; // цепочка кадров занята — в следующий раз
    if (frame.Get()!=frame_.Get() || !frameSrv_) {
        ComPtr<ID3D11ShaderResourceView> srv;
        if (FAILED(dev_->d3d->CreateShaderResourceView(frame.Get(), nullptr, &srv))) return false;
        frame_ = std::move(frame);
        frameSrv_ = std::move(srv);
    }
    crop_ = crop;
    radius_ = cornerRadius(window, &exponent_);
    from_ = to_ = from;
    edge_ = DockEdge::Bottom;
    reverse_ = false;
    time_ = 0;
    ID3D11RenderTargetView* rtv = surface_.beginFrame();
    draw(rtv, surface_.width(), surface_.height(), bounds_); // не идёт — progress() 0: окно на своём месте
    surface_.present();
    standBy_ = window;
    // The watcher may show a window only when a Dock can receive the paired cleanup.
    if (watchNotify_ && IsWindow(watchNotify_)) {
        startWatch();
        if (window != watchPosted_ && PostThreadMessageW(watchThread_, WM_WATCH_WINDOW, 0, reinterpret_cast<LPARAM>(window))) watchPosted_ = window;
    }
    fastWindow_ = window; // свернут — сторож покажет её сам, не дожидаясь потока окон
    return true;
}

void GenieEffect::dropStandBy() {
    standBy_ = nullptr;
    fastWindow_ = nullptr;
}

// [M] Сторож сворачиваний — свой поток с крючком на EVENT_SYSTEM_MINIMIZESTART. Поток окон бывает занят (стекло под живыми
// обоями перерисовывается с каждым их кадром, приходят кадры окон), и событие он разбирает позже: --genie-lab — 6.6 мс
// вместо 3.5, окно уже исчезло, а картинки ещё нет. Сторож только показывает картинку наготове (одна команда своему
// устройству DComp); всё остальное — как раньше, в потоке окон (Dock::onMinimizeStart → showStandBy)
// [M] Сдвиг окна в свёрнутое место (EVENT_OBJECT_LOCATIONCHANGE, окно уже IsIconic) сторож слышит на ~0.6 мс раньше
// EVENT_SYSTEM_MINIMIZESTART (--genie-lab, за окном рабочий стол): окно исчезает с экрана тогда же, и чем позже команда
// композитору, тем чаще выходит кадр без окна и без картинки (без подкладки — 1 из 10 против 3 из 10). Крючки на сдвиги,
// скрытие и закрытие — только на поток окна с картинкой наготове: на все окна сразу сдвигов слишком много (курсор — тоже)
// [M] У каждого Dock (монитора) свой «Джинн» и свой сторож. Крючки вне процесса зовут обработчик в потоке, который их
// поставил, — так что чей сторож, тот и получает: указатель — у потока. Был общим на всех: события обоих сторожей
// доставались тому «Джинну», чей сторож запустился последним (Dock второго монитора), — у основного картинка свернувшегося
// окна не показывалась сразу (кадр без окна, видео пользователя: Проводник) и подкладка не уходила из-под закрытого окна
// (Discord прячется по × — его картинка висела ещё ~270 мс)
namespace {
thread_local GenieEffect* t_watched = nullptr;
void CALLBACK watchProc(HWINEVENTHOOK, DWORD, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) return;
    if (GenieEffect* g = t_watched) g->onWatchedMinimize(hwnd);
}
void CALLBACK watchMoveProc(HWINEVENTHOOK, DWORD, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) return;
    GenieEffect* g = t_watched;
    if (!g) return;
    if (IsIconic(hwnd)) g->onWatchedMinimize(hwnd);
    else g->onWatchedChange(hwnd);
}
void CALLBACK watchGoneProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (event == EVENT_OBJECT_SHOW || idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) return;
    if (GenieEffect* g = t_watched) g->onWatchedChange(hwnd);
}
} // namespace

void GenieEffect::startWatch() {
    if (watch_.joinable()) return;
    std::atomic<bool> ready{false};
    watch_ = std::thread([this, &ready] {
        SetThreadDescription(GetCurrentThread(), L"TahoeShell.GenieWatch");
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        t_watched = this;
        watchThread_ = GetCurrentThreadId();
        MSG m;
        PeekMessageW(&m, nullptr, WM_USER, WM_USER, PM_NOREMOVE); // очередь сообщений — до того, как поток ждут
        HWINEVENTHOOK hook =
            SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZESTART, nullptr, watchProc, 0, 0, WINEVENT_OUTOFCONTEXT);
        HWINEVENTHOOK moves = nullptr, gone = nullptr;
        DWORD movesThread = 0;
        ready = true;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) {
            if (m.message == WM_WATCH_WINDOW && !m.hwnd) {
                DWORD pid = 0;
                const DWORD tid = GetWindowThreadProcessId(reinterpret_cast<HWND>(m.lParam), &pid);
                if (tid && tid != movesThread) {
                    if (moves) UnhookWinEvent(moves);
                    if (gone) UnhookWinEvent(gone);
                    moves = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, watchMoveProc, pid, tid,
                                            WINEVENT_OUTOFCONTEXT);
                    gone = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE, nullptr, watchGoneProc, pid, tid, WINEVENT_OUTOFCONTEXT);
                    movesThread = moves ? tid : 0;
                }
                continue;
            }
            DispatchMessageW(&m);
        }
        if (moves) UnhookWinEvent(moves);
        if (gone) UnhookWinEvent(gone);
        if (hook) UnhookWinEvent(hook);
    });
    while (!ready) Sleep(1);
}

void GenieEffect::stopWatch() {
    fastWindow_ = nullptr;
    watchPosted_ = nullptr;
    if (!watch_.joinable()) return;
    PostThreadMessageW(watchThread_, WM_QUIT, 0, 0);
    watch_.join();
}

void GenieEffect::onWatchedMinimize(HWND hwnd) {
    HWND expected = hwnd;
    if (!fastWindow_.compare_exchange_strong(expected, nullptr)) return;
    surface_.setContentVisible(true);
    LARGE_INTEGER q{};
    QueryPerformanceCounter(&q);
    fastShownAt_ = q.QuadPart;
    fastShown_ = hwnd;
    if (watchNotify_) PostMessageW(watchNotify_, WM_APP_GENIE_WATCHED, 0, (LPARAM)hwnd);
}

void GenieEffect::onWatchedChange(HWND hwnd) {
    if (!hwnd || hwnd != underlayFor_.load()) return;
    if (IsIconic(hwnd)) {
        onWatchedMinimize(hwnd);
        return;
    }
    surface_.setMirror(false); // окно ушло само (закрыли, сдвинули) — его старая картинка не должна остаться на виду
}

bool GenieEffect::underlay(HWND window) {
    RECT box{};
    DWM_SYSTEMBACKDROP_TYPE backdrop = DWMSBT_AUTO;
    // Сквозь окно видно то, что под ним, — была бы видна и подкладка
    underlayWhy_ = !dev_ || !window || window != standBy_ || !frameSrv_ || !surface_.hwnd() ? "no picture drawn beforehand"
                   : !staged_ || active_ || prepared_ || fastShown_.load() || surface_.contentVisible() ? "genie busy"
                   : (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_LAYERED) ? "window is see-through (layered)"
                   : GetWindowRgnBox(window, &box) != ERROR ? "window has its own shape"
                   : SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop))) &&
                             backdrop == DWMSBT_TRANSIENTWINDOW
                       ? "window is see-through (acrylic)"
                       : nullptr;
    if (underlayWhy_) return false;
    underlayWhy_ = "no underlay window";
    if (!underlay_) {
        underlay_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kGenieClass,
                                    L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!underlay_) return false;
        SetLayeredWindowAttributes(underlay_, 0, 255, LWA_ALPHA);
        capture::protect(underlay_);
        BOOL noTransitions = TRUE;
        DwmSetWindowAttribute(underlay_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
        if (!surface_.addMirror(underlay_)) {
            DestroyWindow(underlay_);
            underlay_ = nullptr;
            return false;
        }
    }
    // Ровно там, где картинка наготове (видимая часть окна), — сразу под окном по порядку окон. Скруглённые углы окна в
    // кадре захвата прозрачны (--genie-lab, «corners»): подкладка из-под них не выглядывает
    const RECT& r = from_;
    const int w = std::max<LONG>(1, r.right - r.left), h = std::max<LONG>(1, r.bottom - r.top);
    underlayWhy_ = "could not place it under the window";
    if (!SetWindowPos(underlay_, window, r.left, r.top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
        // [M] Окно администратора точкой отсчёта порядка окон Windows не принимает (UIPI: SetWindowPos отказывает). Тогда —
        // под окно, что сразу под ним, а то окно — под подкладку: окно администратора, подкладка, остальные в прежнем
        // порядке (--genie-lab, ext-taskmgr: без этого кадр-два без окна и без картинки в каждом сворачивании)
        HWND below = GetWindow(window, GW_HWNDNEXT);
        if (below == underlay_) {
            if (!SetWindowPos(underlay_, nullptr, r.left, r.top, w, h, SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW)) return false;
        } else {
            if (!below || !SetWindowPos(underlay_, below, r.left, r.top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW)) return false;
            // Асинхронно: зависшая программа не задержит поток окон; пока окно не опустилось, подкладка просто ниже него
            if (!SetWindowPos(below, underlay_, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS)) {
                underlayWhy_ = "the window under it is an administrator's too";
                ShowWindow(underlay_, SW_HIDE);
                return false;
            }
        }
    }
    underlayWhy_ = nullptr;
    underlayFor_ = window;
    surface_.setMirror(true, (float)(bounds_.left - r.left), (float)(bounds_.top - r.top));
    return true;
}

void GenieEffect::dropUnderlay() {
    const HWND u = underlayFor_.load();
    if (u && surface_.mirrorVisible() && IsIconic(u) && !surface_.contentVisible()) return;
    settleUnderlay(u);
}

void GenieEffect::settleUnderlay(HWND hwnd) {
    if (!underlay_ || hwnd != underlayFor_.load()) return;
    underlayFor_ = nullptr;
    surface_.setMirror(false);
    if (IsWindowVisible(underlay_)) ShowWindow(underlay_, SW_HIDE);
}

void GenieEffect::settleFastShow(HWND hwnd) {
    HWND expected = hwnd;
    // Сторож показал картинку, а «Джинн» из неё так и не пошёл — убрать, чтобы не осталась на экране
    if (!hwnd || !fastShown_.compare_exchange_strong(expected, nullptr) || active_ || prepared_) return;
    surface_.setContentVisible(false);
    if (!staged_ && hwnd_) ShowWindow(hwnd_, SW_HIDE);
}

bool GenieEffect::showStandBy(HWND window, DWORD timeoutMs) {
    // Сторож уже показал её (fastShown_) — подхватываем; иначе показываем сами
    HWND shown = window;
    const bool early = window && fastShown_.compare_exchange_strong(shown, nullptr);
    if (!window || active_ || prepared_ || !frameSrv_ || (!early && (window != standBy_ || !staged_))) {
        // Сторож показал картинку, а «Джинну» из неё не идти — убрать, если окно эффекта ничем другим не занято
        if (early && !active_ && !prepared_) surface_.setContentVisible(false);
        return false;
    }
    surface_.setContentVisible(true); // и подкладку прочь — той же командой композитору
    dropUnderlay();
    dropStandBy();
    shownByWatch_ = early;
    // Как после prepare(): «Джинн» продолжится из этой картинки (launch), даже если свежего кадра окна взять не выйдет, —
    // показанная картинка не останется на экране сама по себе
    prepared_ = window;
    preparedUntil_ = GetTickCount64() + timeoutMs;
    tookPrepared_ = false;
    setTransitions(window, false);
    return true;
}

bool GenieEffect::prepare(HWND window, ComPtr<ID3D11Texture2D> frame, const RECT& crop, const RECT& from, const RECT& area, DWORD timeoutMs,
                          bool waitShown) {
    if (!dev_ || !frame || !window || !IsWindow(window) || active_) return false;
    if (!ensurePipeline()) return false;
    if (prepared_ && prepared_ != window) cancelPrepared();
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(dev_->d3d->CreateShaderResourceView(frame.Get(), nullptr, &srv))) return false;
    RECT bounds;
    UnionRect(&bounds, &from, &area);
    InflateRect(&bounds, 4, 4);
    avoidFullscreen(bounds);
    mark(-1);
    if (!ensureWindow(bounds)) return false;
    mark(0);
    frame_ = std::move(frame);
    frameSrv_ = std::move(srv);
    crop_ = crop;
    radius_ = cornerRadius(window, &exponent_);
    from_ = to_ = from;
    edge_ = DockEdge::Bottom;
    time_ = 0;
    setTransitions(window, false);
    prepared_ = window;
    preparedUntil_ = GetTickCount64() + timeoutMs;
    tookPrepared_ = false;
    showWithFrame();
    if (waitShown) DwmFlush(); // картинка уже на экране, когда окно начнут сворачивать (своё «Скрыть» сворачивает сразу следом)
    return true;
}

bool GenieEffect::launch(HWND window, const RECT& to, DockEdge edge) {
    if (!window || window != prepared_ || !frameSrv_) return false;
    // Окно эффекта — уже до Dock; если Dock с тех пор сдвинулся — шире
    RECT need, bounds;
    UnionRect(&need, &from_, &to);
    InflateRect(&need, 4, 4);
    avoidFullscreen(need);
    UnionRect(&bounds, &bounds_, &need);
    avoidFullscreen(bounds);
    if (!EqualRect(&bounds, &bounds_) && !ensureWindow(bounds)) return false;
    to_ = to;
    edge_ = edge;
    transitionsOff_ = window; // вернём, когда «Джинн» доиграет
    prepared_ = nullptr;
    tookPrepared_ = true;
    reverse_ = false;
    atEnd_ = nullptr;
    time_ = 0;
    active_ = true;
    showWithFrame();
    if (requestFrame_) requestFrame_();
    return true;
}

void GenieEffect::extendPrepared(DWORD timeoutMs) {
    if (prepared_) preparedUntil_ = std::min(preparedUntil_, GetTickCount64() + timeoutMs);
}

void GenieEffect::cancelPrepared() {
    if (!prepared_) return;
    if (prepared_ != armed_) setTransitions(prepared_, true);
    prepared_ = nullptr;
    if (active_) return;
    frame_.Reset();
    frameSrv_.Reset();
    hideWindow();
}

bool GenieEffect::expirePrepared() {
    if (!prepared_) return false;
    if (GetTickCount64() < preparedUntil_) return true;
    cancelPrepared(); // так и не свернули (отпустили мимо кнопки, окно ушло в трей)
    return false;
}

bool GenieEffect::startReverse(ComPtr<ID3D11Texture2D> frame, const RECT& crop, const RECT& to, const RECT& from, DockEdge edge,
                               HWND window, std::function<void()> atEnd, std::function<void()> atGone) {
    if (!dev_ || !frame || !window || active_ || !ensurePipeline()) return false;
    cancelPrepared();
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(dev_->d3d->CreateShaderResourceView(frame.Get(), nullptr, &srv))) return false;
    RECT bounds;
    UnionRect(&bounds, &from, &to);
    InflateRect(&bounds, 4, 4);
    avoidFullscreen(bounds);
    if (!ensureWindow(bounds)) return false;
    // Сетка — та же, что у сворачивания (from_ — окно, to_ — место в Dock); время идёт от конца к началу
    frame_ = std::move(frame);
    frameSrv_ = std::move(srv);
    crop_ = crop;
    radius_ = cornerRadius(window, &exponent_);
    from_ = to;
    to_ = from;
    edge_ = edge;
    setTransitions(window, false); // развернётся под последним кадром сразу, без масштабирования Windows
    transitionsOff_ = window;
    reverse_ = true;
    atEnd_ = std::move(atEnd);
    atGone_ = std::move(atGone);
    reverseWindow_ = window;
    shownFor_ = 0;
    revealReady_ = false;
    tookPrepared_ = false;
    time_ = 0;
    active_ = true;
    showWithFrame();
    if (requestFrame_) requestFrame_();
    return true;
}

void GenieEffect::start(ComPtr<ID3D11Texture2D> frame, const RECT& crop, const RECT& from, const RECT& to, DockEdge edge, HWND window) {
    if (!dev_ || !frame) return;
    if (!ensurePipeline()) return;
    if (prepared_ && prepared_ != window) cancelPrepared();
    restoreTransitions(); // прошлый «Джинн» не доиграл — то окно вернуть как было
    reverse_ = false;
    atEnd_ = nullptr;
    if (auto gone = std::move(atGone_)) { // развёрнутое под картинкой окно — всё-таки активным
        atGone_ = nullptr;
        gone();
    }
    frame_ = std::move(frame);
    frameSrv_.Reset();
    if (FAILED(dev_->d3d->CreateShaderResourceView(frame_.Get(), nullptr, &frameSrv_))) return;
    crop_ = crop;
    radius_ = cornerRadius(window, &exponent_);
    from_ = from;
    to_ = to;
    edge_ = edge;
    RECT bounds;
    UnionRect(&bounds, &from, &to);
    InflateRect(&bounds, 4, 4);
    avoidFullscreen(bounds);
    if (!ensureWindow(bounds)) return;
    // Окно не готовили заранее (программа свернула себя сама): Windows ещё ~0.2 с растворяет его на месте, под картинкой
    tookPrepared_ = false;
    time_ = 0;
    active_ = true;
    showWithFrame(); // первый кадр — сразу, пока окно ещё не исчезло с экрана
    if (requestFrame_) requestFrame_();
}

float GenieEffect::progress() const {
    if (!active_) return 0;
    const float t = (float)std::clamp(time_ / std::max(0.05, cfg_->motion().dock.genie.duration), 0.0, 1.0);
    return reverse_ ? 1.0f - t : t;
}

// Вершины сетки для момента t ∈ [0,1]: позиция (NDC цели target — её место на экране), координаты в кадре окна и
// доля по ширине и высоте сетки (для сглаживания края)
void GenieEffect::buildMesh(float t, const RECT& target, std::vector<float>& v) const {
    const auto& g = cfg_->motion().dock.genie;
    // [M] rec24 (Mac пользователя, три сворачивания): две перекрывающиеся фазы. «Вытягивание» — низ окна уходит к месту в
    // Dock, бока изгибаются к нему S-образно, верх окна стоит. «Втягивание» — воронка больше не меняется, а картинка окна
    // стекает по ней: верх едет к Dock, строки сжимаются в оставшуюся высоту (заголовок окна виден до конца), и ширина
    // строки — та, что у воронки там, где строка сейчас на экране
    const float pull = smoothstep01(t / (float)g.pullFraction);
    const float slide = smoothstep01((t - (float)g.slideStart) / (1 - (float)g.slideStart));
    // Воронка течёт к краю Dock. Считаем, будто Dock внизу (ось «к Dock» — вниз), и поворачиваем обратно: у Dock слева
    // «вниз» — это влево (x' = y, y' = −x), у Dock справа — вправо (x' = y, y' = x)
    auto canon = [this](const RECT& r) {
        switch (edge_) {
        case DockEdge::Left: return RECT{r.top, -r.right, r.bottom, -r.left};
        case DockEdge::Right: return RECT{r.top, r.left, r.bottom, r.right};
        default: return r;
        }
    };
    const RECT from = canon(from_), to = canon(to_);
    const float sw = (float)(from.right - from.left), sh = (float)(from.bottom - from.top);
    const float tw = (float)(to.right - to.left);
    const float scx = from.left + sw * 0.5f, tcx = to.left + tw * 0.5f;
    const float tEnd = to.top + (float)(to.bottom - to.top) * 0.5f; // конец воронки — середина места в Dock
    const float yTop = from.top + (tEnd - from.top) * slide;
    const float yBottom = (from.top + sh) + (tEnd - (from.top + sh)) * pull;
    const float span = std::max(1.0f, tEnd - (float)from.top); // путь по воронке: от верха окна до места в Dock
    const float hgt = std::max(1.0f, yBottom - yTop);
    const float bw = (float)std::max<LONG>(1, target.right - target.left), bh = (float)std::max<LONG>(1, target.bottom - target.top);
    const float cw = (float)(crop_.right - crop_.left), ch = (float)(crop_.bottom - crop_.top);
    D3D11_TEXTURE2D_DESC td{};
    frame_->GetDesc(&td);
    v.resize((size_t)(kCols + 1) * (kRows + 1) * kVertexFloats);
    size_t k = 0;
    for (int r = 0; r <= kRows; ++r) {
        const float q = (float)r / kRows; // 0 — верх окна, 1 — низ (конец воронки)
        float y = yTop + (yBottom - yTop) * q;
        // [M] Середина и ширина строки — по smoothstep от того, насколько строка на экране продвинулась к Dock (у Mac
        // так с точностью 2–3 % на пяти высотах); пока воронка вытягивается, изгиб растёт вместе с ней
        const float narrow = pull * smoothstep01((y - (float)from.top) / span);
        const float w = std::max(1.0f, sw + (tw - sw) * narrow);
        const float cx = scx + (tcx - scx) * narrow;
        // Край сетки — на kEdgePx наружу: верх и низ — по высоте, бока — по ширине; доля по сетке там выходит за 0…1
        float lq = q;
        if (r == 0) {
            y -= kEdgePx;
            lq = -kEdgePx / hgt;
        } else if (r == kRows) {
            y += kEdgePx;
            lq = 1 + kEdgePx / hgt;
        }
        for (int c = 0; c <= kCols; ++c) {
            const float u = (float)c / kCols;
            float x = cx + (u - 0.5f) * w, lu = u;
            if (c == 0) {
                x -= kEdgePx;
                lu = -kEdgePx / w;
            } else if (c == kCols) {
                x += kEdgePx;
                lu = 1 + kEdgePx / w;
            }
            // Обратно на экран; в кадре окна u идёт поперёк потока, q — от дальнего от Dock края окна к ближнему
            float sx = x, sy = y, tu = u, tq = q;
            if (edge_ == DockEdge::Left) {
                sx = -y;
                sy = x;
                tu = 1.0f - q;
                tq = u;
            } else if (edge_ == DockEdge::Right) {
                sx = y;
                sy = x;
                tu = q;
                tq = u;
            }
            v[k++] = (sx - target.left) * 2.0f / bw - 1.0f;
            v[k++] = 1.0f - (sy - target.top) * 2.0f / bh;
            v[k++] = (crop_.left + tu * cw) / (float)td.Width;
            v[k++] = (crop_.top + tq * ch) / (float)td.Height;
            v[k++] = lu;
            v[k++] = lq;
        }
    }
}

bool GenieEffect::tick(double dt) {
    if (!active_) return false;
    time_ += dt;
    dirty_ = true;
    const double duration = cfg_->motion().dock.genie.duration;
    if (time_ < duration) return true;
    if (reverse_) {
        // Картинка уже целиком на месте окна: окно разворачивается под ней и показывается само, тогда картинка уходит
        if (atEnd_) {
            auto f = std::move(atEnd_);
            atEnd_ = nullptr;
            LARGE_INTEGER q{};
            QueryPerformanceCounter(&q);
            reverseRevealAt_ = q.QuadPart;
            f();
        }
        if (IsWindow(reverseWindow_) && IsIconic(reverseWindow_)) shownFor_ = 0;
        else shownFor_ += dt;
        if ((shownFor_ < kRevealS || !revealReady_) && time_ < duration + kReverseHoldS) return true;
        LARGE_INTEGER q{};
        QueryPerformanceCounter(&q);
        reverseHiddenAt_ = q.QuadPart;
        TLOG("genie: picture of %p goes %.0f ms after the end%s", (void*)reverseWindow_, (time_ - duration) * 1000.0,
             revealReady_ ? "" : " (the window did not show its content in time)");
        if (atGone_) {
            auto f = std::move(atGone_);
            atGone_ = nullptr;
            f();
        }
    }
    active_ = false;
    reverse_ = false;
    reverseWindow_ = nullptr;
    restoreTransitions();
    frame_.Reset();
    frameSrv_.Reset();
    hideWindow();
    return false;
}

bool GenieEffect::draw(ID3D11RenderTargetView* rtv, UINT w, UINT h, const RECT& target) {
    if (!rtv || !frameSrv_ || !vb_) return false;
    const auto& g = cfg_->motion().dock.genie;
    const float t = progress();
    std::vector<float> verts;
    buildMesh(t, target, verts);
    auto* ctx = dev_->ctx.Get();
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(vb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
    memcpy(m.pData, verts.data(), verts.size() * sizeof(float));
    ctx->Unmap(vb_.Get(), 0);
    // В самом конце картинка тает — её место уже заняла миниатюра в Dock
    float alpha[8] = {t > (float)g.fadeStart ? 1.0f - (t - (float)g.fadeStart) / (1.0f - (float)g.fadeStart) : 1.0f,
                      (float)std::max<LONG>(1, crop_.right - crop_.left), (float)std::max<LONG>(1, crop_.bottom - crop_.top), radius_, exponent_, 0, 0, 0};
    if (FAILED(ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
    memcpy(m.pData, alpha, sizeof(alpha));
    ctx->Unmap(cb_.Get(), 0);

    D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(raster_.Get());
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    const float blendFactor[4] = {0, 0, 0, 0};
    ctx->OMSetBlendState(blend_.Get(), blendFactor, 0xFFFFFFFF);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(layout_.Get());
    const UINT stride = kVertexFloats * sizeof(float), offset = 0;
    ctx->IASetVertexBuffers(0, 1, vb_.GetAddressOf(), &stride, &offset);
    ctx->IASetIndexBuffer(ib_.Get(), DXGI_FORMAT_R32_UINT, 0);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->PSSetShader(ps_.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    ID3D11ShaderResourceView* srv = frameSrv_.Get();
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    ctx->DrawIndexed(indexCount_, 0, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);
    ID3D11RenderTargetView* noRtv = nullptr;
    ctx->OMSetRenderTargets(1, &noRtv, nullptr);
    return true;
}

bool GenieEffect::drawInto(ID3D11RenderTargetView* rtv, UINT w, UINT h, const RECT& target) {
    return active_ && draw(rtv, w, h, target);
}

void GenieEffect::render() { renderFrame(false); }

void GenieEffect::mark(int slot) {
    LARGE_INTEGER q{}, f{};
    QueryPerformanceCounter(&q);
    QueryPerformanceFrequency(&f);
    if (slot >= 0 && slot < 5) timing_[slot] = (double)(q.QuadPart - timingMark_) * 1000.0 / (double)f.QuadPart;
    timingMark_ = q.QuadPart;
}

bool GenieEffect::renderFrame(bool wait) {
    if (!visible() || !dirty_ || !surface_.hwnd() || !frameSrv_) return false;
    if (!(wait ? surface_.waitReady(50) : surface_.ready())) return false;
    mark(1);
    dirty_ = false;
    dropStandBy(); // в цепочке — уже другой кадр
    ID3D11RenderTargetView* rtv = surface_.beginFrame();
    draw(rtv, surface_.width(), surface_.height(), bounds_);
    mark(2);
    surface_.present();
    mark(3);
    return true;
}

// [M] Картинка эффекта показывается только с уже нарисованным кадром, а убирается с пустым: в цепочке DComp остаётся
// последний показанный кадр, и при показе на новом месте и другого размера Windows на кадр-другой выводила его —
// смещённую копию окна перед сворачиванием (замедленная съёмка пользователя, ~17 мс). Нечем нарисовать — не показываем.
// Показ — снять обрезку визуала (окно уже показано пустым — stage) или ShowWindow, если окно спрятано
void GenieEffect::showWithFrame() {
    dirty_ = true;
    if (renderFrame(true)) {
        surface_.setContentVisible(true);
        dropUnderlay();
        if (!IsWindowVisible(hwnd_)) ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    }
    mark(4);
}

void GenieEffect::hideWindow() {
    if (!hwnd_) return;
    dropStandBy();
    surface_.setContentVisible(false);
    if (surface_.hwnd() && surface_.ready()) {
        surface_.beginFrame();
        surface_.present();
    }
    if (!staged_) ShowWindow(hwnd_, SW_HIDE);
}

} // namespace tahoe
