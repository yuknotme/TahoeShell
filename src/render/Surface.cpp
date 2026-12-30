#include "render/Surface.h"
#include "core/Log.h"

namespace tahoe {

namespace {
// Больше текстуры D3D11 не бывает: поверхность такого размера не создаётся (E_INVALIDARG)
UINT fitSide(UINT v) { return std::clamp<UINT>(v, 1u, D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION); }
constexpr ULONGLONG kRetryMs = 1000;
constexpr int kRetries = 5;
} // namespace

bool Surface::failCreate(HWND hwnd, bool urgentVisibility) {
    {
        std::lock_guard lock(compLock());
        visual_.Reset();
        target_.Reset();
        comp_.Reset();
        dcomp_.Reset();
    }
    releaseTargets();
    hwnd_ = nullptr;
    retryHwnd_ = ++retries_ <= kRetries && IsWindow(hwnd) ? hwnd : nullptr;
    retryOwn_ = urgentVisibility;
    retryAt_ = GetTickCount64() + kRetryMs;
    return false;
}

void Surface::retryCreate() {
    if (comp_ || !retryHwnd_ || !dev_ || GetTickCount64() < retryAt_) return;
    const HWND h = retryHwnd_;
    retryHwnd_ = nullptr;
    if (!IsWindow(h)) return;
    TLOG("surface: creating again (try %d)", retries_ + 1);
    create(*dev_, h, wantW_, wantH_, retryOwn_);
}

bool Surface::create(Device& dev, HWND hwnd, UINT width, UINT height, bool urgentVisibility) {
    dev_ = &dev;
    width_ = wantW_ = fitSide(width);
    height_ = wantH_ = fitSide(height);
    if (!createTargets()) {
        // [M] Журнал пользователя 27.10.2026: отказ при создании — и через 9 с падение: окно уже «было», и следующее
        // изменение размера трогало несозданное. Теперь поверхность остаётся несозданной (hwnd() пуст — её создадут заново
        // при следующем показе), а рисование и размеры без неё ничего не делают
        TLOG("surface: frame texture %ux%u failed", width_, height_);
        return failCreate(hwnd, urgentVisibility);
    }
    dcomp_ = dev.dcomp;
    own_ = urgentVisibility;
    HRESULT th = E_POINTER;
    {
        std::lock_guard lock(compLock());
        if (dcomp_) th = dcomp_->CreateTargetForHwnd(hwnd, TRUE, &target_);
        if (SUCCEEDED(th)) th = dcomp_->CreateVisual(&visual_);
        if (SUCCEEDED(th)) th = dcomp_->CreateSurface(width_, height_, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED, &comp_);
        if (SUCCEEDED(th)) {
            // Поверхность визуалу — с первым кадром (deliver): до него её содержимое не задано
            compFresh_ = true;
            target_->SetRoot(visual_.Get());
            dcomp_->Commit();
        }
    }
    if (FAILED(th)) {
        TLOG("surface: composition target failed 0x%08x (%ux%u)", (unsigned)th, width_, height_);
        if (th == DXGI_ERROR_DEVICE_REMOVED || th == DXGI_ERROR_DEVICE_RESET) dev.reportLost(th);
        return failCreate(hwnd, urgentVisibility);
    }
    hwnd_ = hwnd;
    retries_ = 0;
    return true;
}

void Surface::destroy() {
    retryHwnd_ = nullptr;
    retries_ = 0;
    resizeFailed_ = false;
    releaseTargets();
    // Объект можно использовать снова (в частности, после закрытия закреплённого снимка).
    // Старый HWND заставлял show() делать resize уже уничтоженной поверхности.
    hwnd_ = nullptr;
    width_ = height_ = wantW_ = wantH_ = reserveW_ = reserveH_ = 0;
    lastFrame_ = {};
    periodMonitor_ = nullptr;
    periodAt_ = 0;
    cm_.Reset();
    std::lock_guard lock(compLock());
    mirror_.Reset();
    mirrorTarget_.Reset();
    mirrorOn_ = false;
    contentVisible_=true;
    effect_.Reset();
    visual_.Reset();
    target_.Reset();
    comp_.Reset();
    dcomp_.Reset();
    undelivered_ = false;
}

bool Surface::createTargets() {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width_;
    td.Height = height_;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev_->d3d->CreateTexture2D(&td, nullptr, &frame_))) return false;
    if (FAILED(dev_->d3d->CreateRenderTargetView(frame_.Get(), nullptr, &rtv_))) return false;
    ComPtr<IDXGISurface> surf;
    frame_.As(&surf);
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    return SUCCEEDED(dev_->d2d->CreateBitmapFromDxgiSurface(surf.Get(), &props, &d2dTarget_));
}

void Surface::releaseTargets() {
    endThemeFade();
    rtv_.Reset();
    d2dTarget_.Reset();
    frame_.Reset();
    cmTex_.Reset();
    cmBitmap_.Reset();
    if (dev_) {
        dev_->d2d->SetTarget(nullptr);
        dev_->ctx->OMSetRenderTargets(0, nullptr, nullptr);
        dev_->ctx->Flush();
    }
}

bool Surface::resize(UINT width, UINT height) {
    wantW_ = fitSide(width);
    wantH_ = fitSide(height);
    return applySize();
}

bool Surface::reserve(UINT width, UINT height) {
    reserveW_ = width;
    reserveH_ = height;
    return wantW_ ? applySize() : true;
}

bool Surface::applySize() {
    const UINT width = fitSide(std::max(wantW_, reserveW_)), height = fitSide(std::max(wantH_, reserveH_));
    if (!comp_) return false;
    if (width == width_ && height == height_ && !resizeFailed_) return true;
    releaseTargets();
    width_ = width;
    height_ = height;
    // Новый размер не применился (не хватило видеопамяти): цели кадра нет, отметка «не вышло» — повтор из ready(). Раньше
    // повтор с тем же размером считался сделанным (width_/height_ уже новые) — окно оставалось пустым до следующей смены
    // размера; а при отказе CreateSurface кадр нового размера уходил в прежнюю поверхность меньшего
    auto failed = [this] {
        releaseTargets();
        resizeFailed_ = true;
        resizeRetryAt_ = GetTickCount64() + kResizeRetryMs;
        return false;
    };
    if (!createTargets()) {
        TLOG("surface: frame texture %ux%u failed", width_, height_);
        return failed();
    }
    std::lock_guard lock(compLock());
    ComPtr<IDCompositionSurface> next;
    const HRESULT hr = dcomp_ ? dcomp_->CreateSurface(width_, height_, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED, &next) : E_POINTER;
    if (FAILED(hr)) {
        TLOG("surface: CreateSurface %ux%u failed 0x%08x", width_, height_, (unsigned)hr);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) dev_->reportLost(hr);
        return failed();
    }
    // Визуал показывает прежнюю, пока в новую не придёт первый кадр (а не пустоту между ними)
    comp_ = next;
    compFresh_ = true;
    undelivered_ = false;
    resizeFailed_ = false;
    return true;
}

bool Surface::ready() {
    retryCreate();
    // Размер не применился (applySize): ещё раз, не чаще раза в kResizeRetryMs
    if (resizeFailed_ && comp_ && GetTickCount64() >= resizeRetryAt_) applySize();
    if (!comp_ || !rtv_) return false; // не создана (или размер не сменился) — рисовать некуда
    if (undelivered_ && !deliver()) return false;
    return paced();
}

// [M] Часы кадров идут с самым быстрым монитором (240 Гц), а окно может стоять на медленном (второй монитор
// пользователя — 75 Гц): кадры чаще, чем его монитор их показывает, — только лишняя работа GPU. Поэтому кадр — не раньше
// kPaceFraction его периода после начала прошлого: на мониторе с частотой часов это каждый тик (дрожь часов меньше
// четверти кадра), на медленном — раз в несколько тиков; перерисовка не теряется — окно остаётся «грязным» до следующего
// тика. Отсчёт — от начала кадра (beginFrame), не от вывода: считая от конца, кадр тяжелее ~1 мс пропускал следующий тик,
// и окно шло вдвое реже (замер «Системных настроек»: прокрутка 8.1 мс на кадр вместо 4.7)
bool Surface::paced() {
    constexpr double kPaceFraction = 0.75;
    // «Джинн» (срочный показ) — без темпа: его картинку готовят заранее в любой миг (нажатие «Свернуть»), отказ «рано»
    // оставил бы сворачивание без неё; он всегда на мониторе Dock
    if (own_ || !lastFrame_.QuadPart || !hwnd_) return true;
    const HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    if (mon != periodMonitor_ || GetTickCount64() - periodAt_ > 2000) { // частоту монитора могли сменить
        periodMonitor_ = mon;
        periodAt_ = GetTickCount64();
        periodS_ = 1.0 / 60;
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (GetMonitorInfoW(mon, &mi) && EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
            periodS_ = 1.0 / dm.dmDisplayFrequency;
    }
    LARGE_INTEGER now, f;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&f);
    return (double)(now.QuadPart - lastFrame_.QuadPart) / (double)f.QuadPart >= periodS_ * kPaceFraction;
}

bool Surface::waitReady(DWORD) {
    retryCreate();
    if (!comp_ || !rtv_) return false;
    if (undelivered_) deliver();
    return true;
}

ID3D11RenderTargetView* Surface::beginFrame() {
    QueryPerformanceCounter(&lastFrame_);
    finished_ = false;
    const float clear[4] = {0, 0, 0, 0};
    if (rtv_) dev_->ctx->ClearRenderTargetView(rtv_.Get(), clear);
    return rtv_.Get();
}

void Surface::setOffset(float x, float y) {
    std::lock_guard lock(compLock());
    if (!visual_ || !dcomp_) return;
    visual_->SetOffsetX(x);
    visual_->SetOffsetY(y);
    commit();
}

void Surface::endThemeFade() {
    if (!fadeLayer_) return;
    std::lock_guard lock(compLock());
    if (visual_) visual_->RemoveVisual(fadeLayer_.Get());
    fadeLayer_.Reset();
    fadeOpacity_.Reset();
    fadeAge_=fadeDuration_=0;
    commit();
}

bool Surface::beginThemeFade(double seconds) {
    // Reuse the last committed surface belonging to this window. No readback,
    // desktop screenshot or additional rerasterization during the crossfade.
    endThemeFade();
    if (!hwnd_ || !IsWindowVisible(hwnd_) || !comp_ || !dcomp_ || !visual_ || own_ || mirror_ ||
        !contentVisible_ || compFresh_ || undelivered_ || uint64_t(width_)*height_>6'000'000 ||
        !std::isfinite(seconds) || seconds<=0) return false;
    std::lock_guard lock(compLock());
    ComPtr<IDCompositionSurface> next;
    ComPtr<IDCompositionVisual> previous;
    ComPtr<IDCompositionEffectGroup> effect;
    if (FAILED(dcomp_->CreateSurface(width_,height_,DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_ALPHA_MODE_PREMULTIPLIED,&next)) ||
        FAILED(dcomp_->CreateVisual(&previous)) || FAILED(previous->SetContent(comp_.Get())) ||
        FAILED(dcomp_->CreateEffectGroup(&effect)) || FAILED(effect->SetOpacity(1.f)) ||
        FAILED(previous->SetEffect(effect.Get())) || FAILED(visual_->AddVisual(previous.Get(),TRUE,nullptr))) return false;
    comp_=std::move(next);
    compFresh_=true;
    fadeLayer_=std::move(previous);
    fadeOpacity_=std::move(effect);
    fadeDuration_=std::clamp(seconds,.05,.35);
    fadeAge_=0;
    return true;
}
bool Surface::tickThemeFade(double dt) {
    if (!fadeLayer_) return false;
    fadeAge_+=std::max(0.,dt);
    if (fadeAge_>=fadeDuration_ || !IsWindowVisible(hwnd_) || !contentVisible_) {
        endThemeFade();
        return false;
    }
    if (!compFresh_) {
        const float k=float(fadeAge_/fadeDuration_);
        std::lock_guard lock(compLock());
        fadeOpacity_->SetOpacity(1.f-k*k*(3.f-2.f*k));
        commit();
    }
    return true;
}

void Surface::setAppearance(float scale, float opacity, float offsetY, float scaleY, float offsetX) {
    std::lock_guard lock(compLock());
    if (!visual_ || !dcomp_) return;
    auto transform = D2D1::Matrix3x2F::Scale(scale, scaleY < 0 ? scale : scaleY, D2D1::Point2F(wantW_ / 2.0f, wantH_ / 2.0f));
    transform._31 += offsetX;
    transform._32 += offsetY;
    visual_->SetTransform(transform);
    if (!effect_) dcomp_->CreateEffectGroup(&effect_);
    if (effect_) {
        effect_->SetOpacity(opacity);
        // В покое эффекта нет: он заставляет композитор рисовать окно через промежуточную поверхность
        visual_->SetEffect(opacity < 1 ? effect_.Get() : nullptr);
    }
    commit();
}

void Surface::setContentVisible(bool on) {
    std::lock_guard lock(compLock());
    if (!visual_ || !dcomp_) return;
    const bool dropMirror = on && mirrorOn_ && mirror_;
    if (on == contentVisible_ && !dropMirror) return;
    contentVisible_ = on;
    if (on) visual_->SetClip(static_cast<IDCompositionClip*>(nullptr));
    else visual_->SetClip(D2D_RECT_F{0, 0, 0, 0});
    if (dropMirror) {
        mirror_->SetClip(D2D_RECT_F{0, 0, 0, 0});
        mirrorOn_ = false;
    }
    commit(own_);
}

bool Surface::addMirror(HWND hwnd) {
    std::lock_guard lock(compLock());
    if (mirror_) return true;
    if (!dcomp_ || !comp_ || FAILED(dcomp_->CreateTargetForHwnd(hwnd, TRUE, &mirrorTarget_))) return false;
    if (FAILED(dcomp_->CreateVisual(&mirror_))) {
        mirrorTarget_.Reset();
        return false;
    }
    if (!compFresh_) mirror_->SetContent(comp_.Get()); // иначе — с первым кадром новой поверхности (deliver)
    mirror_->SetClip(D2D_RECT_F{0, 0, 0, 0});
    mirrorTarget_->SetRoot(mirror_.Get());
    mirrorOn_ = false;
    commit(own_);
    return true;
}

void Surface::setMirror(bool on, float offsetX, float offsetY) {
    std::lock_guard lock(compLock());
    if (!mirror_ || !dcomp_ || (!on && !mirrorOn_)) return;
    if (on) {
        mirror_->SetOffsetX(offsetX);
        mirror_->SetOffsetY(offsetY);
        mirror_->SetClip(static_cast<IDCompositionClip*>(nullptr));
    } else {
        mirror_->SetClip(D2D_RECT_F{0, 0, 0, 0});
    }
    mirrorOn_ = on;
    commit(own_);
}

void Surface::finish() {
    if (finished_ || !cm_ || !frame_) return;
    finished_ = true;
    // Копия кадра → эффект (sRGB → профиль монитора) → обратно в тот же кадр с заменой пикселей
    D3D11_TEXTURE2D_DESC d{};
    frame_->GetDesc(&d);
    D3D11_TEXTURE2D_DESC cd{};
    if (cmTex_) cmTex_->GetDesc(&cd);
    if (!cmTex_ || cd.Width != d.Width || cd.Height != d.Height) {
        cmTex_.Reset();
        cmBitmap_.Reset();
        D3D11_TEXTURE2D_DESC td = d;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = 0;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.CPUAccessFlags = 0;
        if (FAILED(dev_->d3d->CreateTexture2D(&td, nullptr, &cmTex_))) return;
        ComPtr<IDXGISurface> surf;
        cmTex_.As(&surf);
        const D2D1_BITMAP_PROPERTIES1 props =
            D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(dev_->d2d->CreateBitmapFromDxgiSurface(surf.Get(), &props, &cmBitmap_))) {
            cmTex_.Reset();
            return;
        }
    }
    dev_->ctx->CopyResource(cmTex_.Get(), frame_.Get());
    auto* d2d = dev_->d2d.Get();
    d2d->SetTarget(d2dTarget_.Get());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    cm_->SetInput(0, cmBitmap_.Get());
    d2d->DrawImage(cm_.Get(), D2D1::Point2F(0, 0), D2D1::RectF(0, 0, (float)d.Width, (float)d.Height), D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                   D2D1_COMPOSITE_MODE_SOURCE_COPY);
    d2d->EndDraw();
    d2d->SetTarget(nullptr);
    cm_->SetInput(0, nullptr);
}

bool Surface::deliver() {
    std::lock_guard lock(compLock());
    if (!comp_ || !frame_ || !dcomp_) return false;
    ComPtr<ID3D11Texture2D> dst;
    POINT at{};
    const HRESULT hr = comp_->BeginDraw(nullptr, IID_PPV_ARGS(&dst), &at);
    if (FAILED(hr)) {
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) dev_->reportLost(hr);
        else if (!deliverLogged_) TLOG("surface: BeginDraw failed 0x%08x (%ux%u) - frame waits", (unsigned)hr, width_, height_);
        deliverLogged_ = true;
        return false;
    }
    // Поверхность может лежать в общей текстуре DirectComposition — наш кадр туда, где её место (at)
    dev_->ctx->CopySubresourceRegion(dst.Get(), 0, (UINT)at.x, (UINT)at.y, 0, frame_.Get(), 0, nullptr);
    comp_->EndDraw();
    if (compFresh_) {
        visual_->SetContent(comp_.Get());
        if (mirror_) mirror_->SetContent(comp_.Get());
        compFresh_ = false;
    }
    commit();
    undelivered_ = false;
    deliverLogged_ = false;
    return true;
}

void Surface::commit(bool urgent) {
    if (!dcomp_) return;
    if (urgent || !dev_ || !hwnd_ || !IsWindowVisible(hwnd_)) dcomp_->Commit();
    else dev_->deferCommit();
}

void Surface::present() {
    if (!comp_ || !rtv_) return; // поверхность не создана или размер не сменился (см. create)
    finish();
    // Кадр — в поверхность; композитору — одним Commit всех окон в конце кадра (commit): каждый следующий Commit за одно
    // обновление экрана ждал бы его. Темп — FrameClock (часы композитора) и монитор окна (paced)
    undelivered_ = true;
    deliver();
}

} // namespace tahoe
