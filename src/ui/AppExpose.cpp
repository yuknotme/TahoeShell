#include "ui/AppExpose.h"
#include "core/Log.h"
#include "design/Design.h"
#include "platform/CaptureVisibility.h"
#include "platform/Launcher.h"
#include "platform/WindowCapture.h"

namespace tahoe {

namespace {
constexpr wchar_t kClass[] = L"TahoeShell.AppExpose";
AppExpose* g_expose = nullptr;

float smooth01(double t) {
    const float x = (float)std::clamp(t, 0.0, 1.0);
    return x * x * (3 - 2 * x);
}

RectF inflate(const RectF& r, float d) { return RectF{r.x - d, r.y - d, r.w + 2 * d, r.h + 2 * d}; }
} // namespace

RECT windowVisibleRect(HWND w, bool minimized) {
    RECT r{};
    if (minimized) {
        WINDOWPLACEMENT wp{sizeof(wp)};
        if(GetWindowPlacement(w,&wp)) {
            r=wp.rcNormalPosition;
            MONITORINFO m{sizeof(m)};
            if(GetMonitorInfoW(MonitorFromWindow(w,MONITOR_DEFAULTTONEAREST),&m))
                r=placementOnScreen(r,m.rcMonitor,m.rcWork,(GetWindowLongW(w,GWL_EXSTYLE)&WS_EX_TOOLWINDOW)!=0);
        }
        return r;
    }
    if (FAILED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) GetWindowRect(w, &r);
    return r;
}

LRESULT CALLBACK AppExpose::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_expose && g_expose->hwnd_ == hwnd) return g_expose->onMessage(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void AppExpose::init(Env env) {
    env_ = std::move(env);
    g_expose = this;
}

// Файл из Проводника над окнами: сам файл сюда не бросить (это картинки окон) — держат над окном, пока оно не выйдет вперёд
class AppExpose::DropTarget : public IDropTarget {
public:
    explicit DropTarget(AppExpose* owner) : owner_(owner) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *out = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject*, DWORD, POINTL pt, DWORD* effect) override { return over(pt, effect); }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt, DWORD* effect) override { return over(pt, effect); }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        owner_->fileLeave();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject*, DWORD, POINTL, DWORD* effect) override {
        owner_->fileLeave();
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }

private:
    HRESULT over(POINTL pt, DWORD* effect) {
        owner_->fileOver(POINT{pt.x, pt.y});
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    AppExpose* owner_;
    std::atomic<ULONG> refs_{1};
};

void AppExpose::destroy() {
    if (hwnd_) RevokeDragDrop(hwnd_);
    if (dropTarget_) dropTarget_->Release();
    dropTarget_ = nullptr;
    surface_.destroy();
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    items_.clear();
    state_ = State::Closed;
}

bool AppExpose::ensureWindow() {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!hwnd_) {
        static bool registered = false;
        if (!registered) {
            WNDCLASSEXW wc{sizeof(wc)};
            wc.lpfnWndProc = wndProc;
            wc.hInstance = inst;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = kClass;
            RegisterClassExW(&wc);
            registered = true;
        }
        // Активное (клавиши — наши: Esc, стрелки, Return), без кнопки на панели задач, вывод — DirectComposition
        hwnd_ = CreateWindowExW((testMode_ ? WS_EX_NOACTIVATE : WS_EX_TOPMOST) | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP, kClass, L"TahoeShell App Exposé", WS_POPUP,
                                0, 0, 1, 1, nullptr, nullptr, inst, nullptr);
        if (!hwnd_) return false;
        capture::protect(hwnd_);
        dropTarget_ = new DropTarget(this);
        if (FAILED(RegisterDragDrop(hwnd_, dropTarget_))) TLOG("app expose: RegisterDragDrop failed");
        BOOL noTransitions = TRUE;
        DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
    }
    const RECT& m = monitor_.rect;
    const int w = m.right - m.left, h = m.bottom - m.top;
    SetWindowPos(hwnd_, nullptr, m.left, m.top, w, h, SWP_NOACTIVATE | SWP_NOZORDER);
    if (!surface_.hwnd()) return surface_.create(*env_.dev, hwnd_, w, h);
    if (surface_.width() != (UINT)w || surface_.height() != (UINT)h) surface_.resize(w, h);
    return true;
}

ComPtr<ID2D1Bitmap1> croppedBitmap(Device& dev, ID3D11Texture2D* src, const RECT& crop) {
    if (!src) return nullptr;
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    const LONG l = std::clamp<LONG>(crop.left, 0, (LONG)d.Width - 1), t = std::clamp<LONG>(crop.top, 0, (LONG)d.Height - 1);
    const LONG r = std::clamp<LONG>(crop.right, l + 1, (LONG)d.Width), b = std::clamp<LONG>(crop.bottom, t + 1, (LONG)d.Height);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)(r - l);
    td.Height = (UINT)(b - t);
    td.MipLevels = td.ArraySize = 1;
    td.Format = d.Format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> tex;
    if (FAILED(dev.d3d->CreateTexture2D(&td, nullptr, &tex))) return nullptr;
    const D3D11_BOX box{(UINT)l, (UINT)t, 0, (UINT)r, (UINT)b, 1};
    dev.ctx->CopySubresourceRegion(tex.Get(), 0, 0, 0, 0, src, 0, &box);
    ComPtr<IDXGISurface> surf;
    if (FAILED(tex.As(&surf))) return nullptr;
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(td.Format, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap1> bmp;
    if (FAILED(dev.d2d->CreateBitmapFromDxgiSurface(surf.Get(), &props, &bmp))) return nullptr;
    return bmp;
}

ComPtr<ID2D1Bitmap1> AppExpose::bitmapFrom(ID3D11Texture2D* src, const RECT& crop) {
    return env_.dev ? croppedBitmap(*env_.dev, src, crop) : nullptr;
}

bool AppExpose::refreshPicture(Item& it) {
    if (it.minimized) {
        if (it.bitmap) return false;
        ComPtr<ID3D11Texture2D> tex;
        RECT crop{};
        if (env_.minimizedPicture && env_.minimizedPicture(it.hwnd, tex, crop)) it.bitmap = bitmapFrom(tex.Get(), crop);
        return (bool)it.bitmap;
    }
    WindowCapture* c = env_.captures ? env_.captures->get(it.hwnd) : nullptr;
    if (!c || !c->texture() || c->frameCount() == it.frames) return false;
    RECT wr{}, vis = windowVisibleRect(it.hwnd, false);
    GetWindowRect(it.hwnd, &wr);
    ComPtr<ID3D11Texture2D> tex;
    RECT crop{};
    if (!env_.captures->copyFrame(it.hwnd, wr, vis, vis, tex, crop)) return false;
    if (auto bmp = bitmapFrom(tex.Get(), crop)) {
        it.bitmap = std::move(bmp);
        it.frames = c->frameCount();
        return true;
    }
    return false;
}

void AppExpose::takeBackground() {
    if (background_ || !env_.background) return;
    RECT crop{};
    if (auto tex = env_.background(monitor_, crop)) {
        background_ = bitmapFrom(tex.Get(), crop); // снимок: живые обои за время показа не меняем
        dirty_ = true;
    }
}

void AppExpose::backgroundChanged() {
    if (state_ == State::Closed || background_) return;
    takeBackground();
    if (dirty_ && env_.requestFrame) env_.requestFrame();
}

bool AppExpose::open(const std::vector<HWND>& windows, const std::vector<HWND>& minimized, const MonitorInfo& monitor, const RECT& dock,
                     HWND dockVisual, HWND dockHit) {
    if (!env_.dev || state_ != State::Closed || windows.empty()) return false;
    monitor_ = monitor;
    dock_ = dock;
    dockVisual_ = dockVisual;
    dockHit_ = dockHit;
    if (!ensureWindow()) { surface_.destroy(); return false; }
    items_.clear();
    const RECT& m = monitor_.rect;
    auto add = [this, &m](HWND w, bool mini) {
        if (!IsWindow(w)) return;
        Item it;
        it.hwnd = w;
        it.minimized = mini;
        wchar_t title[256] = {};
        GetWindowTextW(w, title, (int)std::size(title));
        it.title = title;
        const RECT r = windowVisibleRect(w, mini);
        const float rw = (float)std::max<LONG>(1, r.right - r.left), rh = (float)std::max<LONG>(1, r.bottom - r.top);
        it.aspect = std::clamp(rw / rh, 0.2f, 5.0f);
        it.natH = rh;
        it.from = RectF{(float)(r.left - m.left), (float)(r.top - m.top), rw, rh};
        if (!mini && env_.captures) env_.captures->want(w);
        items_.push_back(std::move(it));
    };
    for (HWND w : windows)
        if (!IsIconic(w)) add(w, false);
    for (HWND w : minimized)
        if (IsIconic(w)) add(w, true);
    if (items_.empty()) { surface_.destroy(); return false; }
    for (Item& it : items_) refreshPicture(it);
    background_ = nullptr;
    takeBackground();
    layout();
    prevForeground_ = testMode_ ? nullptr : GetForegroundWindow();
    selected_ = pressed_ = springItem_ = -1;
    lastMouse_ = POINT{LONG_MIN, LONG_MIN};
    chosen_ = nullptr;
    chosenMinimized_ = activateAtEnd_ = showPending_ = false;
    t_ = 0;
    waited_ = 0;
    state_ = State::Waiting;
    if (env_.onOpenChanged) env_.onOpenChanged(true);
    TLOG("app expose: %zu windows on %s", items_.size(), narrow(monitor_.device).c_str());
    dirty_ = true;
    if (env_.requestFrame) env_.requestFrame();
    return true;
}

std::vector<HWND> AppExpose::windows() const {
    std::vector<HWND> out;
    if (state_ == State::Closed) return out;
    for (const Item& it : items_)
        if (!it.minimized) out.push_back(it.hwnd);
    return out;
}

void AppExpose::framesArrived() {
    if (state_ == State::Closed) return;
    for (Item& it : items_)
        if (refreshPicture(it)) dirty_ = true;
    if (dirty_ && env_.requestFrame) env_.requestFrame();
}

// [M] A5: строки одинаковой высоты (3 окна — 448), сверху marginTop, между строками rowGap (подписи — в этом промежутке),
// низ подписей последней строки — в bottomGap над Dock; окно не крупнее maxScale своего размера. Строки — по верху окон
// на экране, в строке — слева направо; свободное место в строке — поровну между окнами и краями
void AppExpose::layout() {
    const auto& t = env_.cfg->theme().appExpose;
    const float s = monitor_.scale;
    const RECT& m = monitor_.rect;
    const float W = (float)(m.right - m.left), H = (float)(m.bottom - m.top);
    float bottom = H;
    if (!IsRectEmpty(&dock_) && dock_.top > m.top + (m.bottom - m.top) / 2) bottom = (float)(dock_.top - m.top);
    std::vector<Item*> open, mini;
    for (Item& it : items_) (it.minimized ? mini : open).push_back(&it);
    const float stripTop = bottom - t.stripHeight * s;
    const float labelSpace = (t.labelGap + t.labelSize * 0.7f) * s;
    const float areaTop = t.marginTop * s, areaBottom = (mini.empty() ? bottom - t.bottomGap * s : stripTop);
    const float areaL = t.marginX * s, areaR = W - t.marginX * s;
    const float areaW = std::max(1.0f, areaR - areaL), areaH = std::max(1.0f, areaBottom - areaTop);
    if (!open.empty()) {
        std::sort(open.begin(), open.end(), [](const Item* a, const Item* b) { return a->from.y < b->from.y; });
        const int n = (int)open.size();
        int bestRows = 1;
        float bestH = -1;
        auto rowsOf = [&](int r) {
            std::vector<std::vector<Item*>> rows(r);
            for (int i = 0, k = 0; k < r; ++k) {
                const int take = (n - i + (r - k) - 1) / (r - k); // верхние строки — не короче нижних
                for (int j = 0; j < take; ++j) rows[k].push_back(open[i++]);
                std::sort(rows[k].begin(), rows[k].end(), [](const Item* a, const Item* b) { return a->from.x < b->from.x; });
            }
            return rows;
        };
        for (int r = 1; r <= n; ++r) {
            float h = (areaH - (r - 1) * t.rowGap * s - labelSpace) / r;
            for (auto& row : rowsOf(r)) {
                float sumAspect = 0;
                for (Item* it : row) sumAspect += it->aspect;
                h = std::min(h, (areaW - (row.size() - 1) * t.columnGap * s) / std::max(0.1f, sumAspect));
            }
            if (h > bestH + 0.5f) {
                bestH = h;
                bestRows = r;
            }
        }
        const auto rows = rowsOf(bestRows);
        float total = labelSpace + (bestRows - 1) * t.rowGap * s;
        std::vector<float> rowH;
        for (auto& row : rows) {
            float rh = 0;
            for (Item* it : row) rh = std::max(rh, std::min(bestH, it->natH * t.maxScale));
            rowH.push_back(rh);
            total += rh;
        }
        float y = areaTop + std::max(0.0f, (areaH - total) * 0.5f);
        for (size_t k = 0; k < rows.size(); ++k) {
            float sumW = 0;
            for (Item* it : rows[k]) sumW += it->aspect * std::min(bestH, it->natH * t.maxScale);
            const float gap = std::max(t.columnGap * s, (areaW - sumW) / (float)(rows[k].size() + 1));
            float x = areaL + std::max(0.0f, (areaW - sumW - gap * (rows[k].size() - 1)) * 0.5f);
            for (Item* it : rows[k]) {
                const float h = std::min(bestH, it->natH * t.maxScale), w = it->aspect * h;
                it->to = RectF{std::round(x), std::round(y + (rowH[k] - h) * 0.5f), std::round(w), std::round(h)};
                x += w + gap;
            }
            y += rowH[k] + t.rowGap * s;
        }
    }
    // Свёрнутые — полосой над Dock, по порядку их миниатюр, по середине экрана
    for (size_t i = 0; i < mini.size(); ++i) {
        Item* it = mini[i];
        float w = t.stripThumbWidth * s, h = w / it->aspect;
        if (h > t.stripThumbHeight * s) {
            h = t.stripThumbHeight * s;
            w = h * it->aspect;
        }
        const float cx = W * 0.5f + ((float)i - (float)(mini.size() - 1) * 0.5f) * t.stripPitch * s;
        const float cy = stripTop + t.stripThumbCenter * s;
        it->to = RectF{std::round(cx - w * 0.5f), std::round(cy - h * 0.5f), std::round(w), std::round(h)};
        it->from = it->to;
    }
    // Подписи — заголовки окон
    const Font f = design().font(t.labelSize, s);
    for (Item& it : items_) {
        const float maxW = std::max(it.to.w + 2 * t.columnGap * s, 120 * s);
        it.label = design().layoutRaw(f, it.title, maxW, t.labelSize * 1.6f * s);
        if (it.label) {
            it.label->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            it.label->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            ComPtr<IDWriteInlineObject> dots;
            env_.dev->dwrite->CreateEllipsisTrimmingSign(it.label.Get(), &dots);
            it.label->SetTrimming(&trim, dots.Get());
        }
        it.labelW = maxW;
    }
}

RectF AppExpose::rectOf(const Item& it, float e) const {
    return RectF{it.from.x + (it.to.x - it.from.x) * e, it.from.y + (it.to.y - it.from.y) * e, it.from.w + (it.to.w - it.from.w) * e,
                 it.from.h + (it.to.h - it.from.h) * e};
}

int AppExpose::itemAt(POINT p) const {
    if (state_ != State::Open) return -1;
    for (int i = (int)items_.size() - 1; i >= 0; --i) {
        const RectF& r = items_[i].to;
        if (p.x >= r.x && p.x < r.right() && p.y >= r.y && p.y < r.bottom()) return i;
    }
    return -1;
}

void AppExpose::fileOver(POINT screen) {
    if (state_ != State::Open) return; // окна ещё едут в сетку
    const int at = itemAt(POINT{screen.x - monitor_.rect.left, screen.y - monitor_.rect.top});
    if (at != springItem_) {
        springItem_ = at;
        springTime_ = 0;
        if (at >= 0 && env_.requestFrame) env_.requestFrame(); // tick отсчитывает ожидание
    }
    setSelected(at);
}

void AppExpose::fileLeave() {
    springItem_ = -1;
    if (state_ == State::Open) setSelected(-1);
}

bool AppExpose::springLit() const {
    const auto& sl = env_.cfg->motion().dock.springLoad;
    if (springItem_ < 0 || springItem_ != selected_ || springTime_ < sl.delay) return true;
    return std::fmod(springTime_ - sl.delay, sl.blinkPeriod) / sl.blinkPeriod >= 0.5;
}

void AppExpose::setSelected(int index) {
    if (index == selected_) return;
    selected_ = index;
    dirty_ = true;
    if (env_.requestFrame) env_.requestFrame();
}

// [M] A6a: стрелки двигают выделение к ближайшему окну в ту сторону (первое нажатие — на первое окно), Return — выбор;
// A5b: Esc — выход без перемен
void AppExpose::onKey(UINT vk) {
    if (state_ != State::Open && state_ != State::Opening) return;
    if (vk == VK_ESCAPE) {
        startClose(nullptr);
        return;
    }
    if (vk == VK_RETURN) {
        if (selected_ >= 0) choose(selected_);
        return;
    }
    if (vk != VK_LEFT && vk != VK_RIGHT && vk != VK_UP && vk != VK_DOWN) return;
    if (selected_ < 0) {
        // Первое нажатие — левое окно верхней строки
        float topCy = 1e30f, minH = 1e30f;
        for (const Item& it : items_) {
            topCy = std::min(topCy, it.to.y + it.to.h * 0.5f);
            minH = std::min(minH, it.to.h);
        }
        int first = 0;
        for (int i = 0; i < (int)items_.size(); ++i) {
            const RectF& r = items_[i].to;
            if (r.y + r.h * 0.5f <= topCy + minH * 0.5f && (items_[first].to.y + items_[first].to.h * 0.5f > topCy + minH * 0.5f || r.x < items_[first].to.x))
                first = i;
        }
        setSelected(first);
        return;
    }
    const RectF& c = items_[selected_].to;
    const float cx = c.x + c.w * 0.5f, cy = c.y + c.h * 0.5f;
    int best = -1;
    float bestD = 1e30f;
    for (int i = 0; i < (int)items_.size(); ++i) {
        if (i == selected_) continue;
        const RectF& r = items_[i].to;
        const float dx = r.x + r.w * 0.5f - cx, dy = r.y + r.h * 0.5f - cy;
        const bool ok = vk == VK_LEFT ? dx < -1 : vk == VK_RIGHT ? dx > 1 : vk == VK_UP ? dy < -1 : dy > 1;
        if (!ok) continue;
        // Вдоль направления — ближе, поперёк — штраф вдвое
        const bool horiz = vk == VK_LEFT || vk == VK_RIGHT;
        const float d = (horiz ? std::abs(dx) : std::abs(dy)) + 2 * (horiz ? std::abs(dy) : std::abs(dx));
        if (d < bestD) {
            bestD = d;
            best = i;
        }
    }
    if (best >= 0) setSelected(best);
}

// [M] A5a, A8a: выбранное окно — вперёд, остальные окна программы — где были (щелчок по значку Dock поднял бы все); A5c:
// свёрнутое — разворачивается
void AppExpose::choose(int index) {
    if (index < 0 || index >= (int)items_.size()) return;
    const Item& it = items_[index];
    chosenMinimized_ = it.minimized;
    // Окно «поверх всех» встало бы над нами сразу — его делаем активным в конце, как и свёрнутое
    activateAtEnd_ = it.minimized || (GetWindowLongPtrW(it.hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST);
    startClose(it.hwnd);
}

void AppExpose::startClose(HWND chosen) {
    if (state_ == State::Closing || state_ == State::Closed) return;
    chosen_ = chosen;
    if (state_ == State::Waiting) {
        finishClose();
        return;
    }
    state_ = State::Closing;
    // Выбранное (обычное) — активным сразу: оно встаёт впереди под нами, и пока мы гаснем, окна уже в новом порядке
    if (chosen_ && !activateAtEnd_) activateWindowNow(chosen_);
    TLOG("app expose: closing%s", chosen_ ? " - a window chosen" : "");
    dirty_ = true;
    if (env_.requestFrame) env_.requestFrame();
}

void AppExpose::finishClose() {
    state_ = State::Closed;
    showPending_ = false;
    if (chosen_ && activateAtEnd_) activateWindow(chosen_); // свёрнутое — разворачивается (обратный «Джинн» из Dock)
    else if (!chosen_ && prevForeground_ && IsWindow(prevForeground_) && !IsIconic(prevForeground_)) activateWindowNow(prevForeground_);
    if (surface_.hwnd()) surface_.setContentVisible(false);
    if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
    // An inactive overview must not retain a swap chain at monitor resolution.
    if(surface_.hwnd()) surface_.destroy();
    items_.clear();
    background_ = nullptr;
    if (env_.onOpenChanged) env_.onOpenChanged(false);
}

void AppExpose::cancel() { startClose(nullptr); }

void AppExpose::reset() {
    if(state_==State::Closed) return;
    chosen_=prevForeground_=nullptr;
    pressed_=springItem_=selected_=-1;
    finishClose();
}

bool AppExpose::tick(double dt) {
    if (state_ == State::Closed) return false;
    const auto& mo = env_.cfg->motion().appExpose;
    if (state_ == State::Waiting) {
        waited_ += dt;
        takeBackground();
        bool ready = (bool)background_;
        for (const Item& it : items_) ready &= it.minimized || (bool)it.bitmap;
        if (!ready && waited_ < mo.waitFrames) return true;
        // Картинки готовы (или дольше не ждём): первый кадр (обои прозрачны, окна на своих местах — как экран сейчас)
        // рисуем ещё скрытыми, показываемся после него (render) — и дальше проявляемся
        state_ = State::Opening;
        showPending_ = true;
        dirty_ = true;
        return true;
    }
    if (state_ == State::Opening) {
        if (showPending_) return true; // время пойдёт с показа
        t_ = std::min(1.0, t_ + dt / mo.duration);
        if (t_ >= 1.0) state_ = State::Open;
        dirty_ = true;
        return true;
    }
    if (state_ == State::Closing) {
        t_ = std::max(0.0, t_ - dt / mo.duration);
        dirty_ = true;
        if (t_ <= 0.0) {
            finishClose();
            return false;
        }
        return true;
    }
    const auto& sl = env_.cfg->motion().dock.springLoad;
    if (state_ == State::Open && springItem_ >= 0 && sl.enabled) {
        // Держат файл над окном: ждём, мигаем рамкой — и окно вперёд
        const bool wasLit = springLit();
        springTime_ += dt;
        if (springTime_ >= sl.delay + sl.blinks * sl.blinkPeriod) {
            const int chosen = springItem_;
            springItem_ = -1;
            TLOG("app expose: spring-loaded window %d", chosen);
            choose(chosen);
            return true;
        }
        if (springLit() != wasLit) dirty_ = true;
        return true;
    }
    return false;
}

void AppExpose::render() {
    if (state_ == State::Closed || state_ == State::Waiting || !dirty_ || !surface_.hwnd() || !surface_.ready()) return;
    dirty_ = false;
    const auto& t = env_.cfg->theme().appExpose;
    const float s = monitor_.scale;
    const float e = smooth01(t_);
    auto* d2d = env_.dev->d2d.Get();
    surface_.beginFrame();
    d2d->SetTarget(surface_.d2dTarget());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    if (!brush_) d2d->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &brush_);
    const RECT& m = monitor_.rect;
    const float W = (float)(m.right - m.left), H = (float)(m.bottom - m.top);
    // Обои: проявляются — окна под нами гаснут (у Mac остальные окна и строка меню исчезают)
    if (background_) {
        d2d->DrawBitmap(background_.Get(), D2D1::RectF(0, 0, W, H), e, D2D1_INTERPOLATION_MODE_LINEAR, nullptr);
    } else {
        brush_->SetColor(D2D1::ColorF(0.12f, 0.12f, 0.13f, e));
        d2d->FillRectangle(D2D1::RectF(0, 0, W, H), brush_.Get());
    }
    // Окна: сзади вперёд (items_ — переднее первым среди открытых), выбранное — поверх всех
    std::vector<int> order;
    for (int i = (int)items_.size() - 1; i >= 0; --i)
        if (items_[i].hwnd != chosen_) order.push_back(i);
    for (int i = 0; i < (int)items_.size(); ++i)
        if (items_[i].hwnd == chosen_) order.push_back(i);
    const float settled = std::clamp((e - 0.85f) / 0.15f, 0.0f, 1.0f); // подписи и рамка — когда окна почти на месте
    for (int i : order) {
        const Item& it = items_[i];
        const RectF r = rectOf(it, e);
        const float a = it.minimized ? e : 1.0f;
        const float scaleNow = r.w / std::max(1.0f, it.from.w);
        const float radius = t.windowRadius * s * std::clamp(it.minimized ? it.to.w / std::max(1.0f, it.natH * it.aspect) : scaleNow, 0.2f, 1.0f);
        // Мягкая тень: несколько расширяющихся скруглённых слоёв
        const float sh = t.shadowSize * s;
        for (int k = 1; k <= 4; ++k) {
            const RectF sr = inflate(r, sh * k / 4.0f);
            brush_->SetColor(D2D1::ColorF(0, 0, 0, t.shadowOpacity * e * a / 4.0f * (1.0f - (k - 1) / 4.0f)));
            const float rr = radius + sh * k / 4.0f;
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sr.x, sr.y + sh * 0.25f, sr.right(), sr.bottom() + sh * 0.25f), rr, rr),
                                      brush_.Get());
        }
        if (it.bitmap) {
            // Углы окна — скруглённые, как у самого окна (захват отдаёт прямоугольник)
            ComPtr<ID2D1RoundedRectangleGeometry> clip;
            env_.dev->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(r), radius, radius), &clip);
            if (clip) d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE), nullptr);
            d2d->DrawBitmap(it.bitmap.Get(), toD2D(r), a, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
            if (clip) d2d->PopLayer();
        } else {
            brush_->SetColor(D2D1::ColorF(0.5f, 0.5f, 0.52f, 0.85f * a)); // картинки нет — карточка окна
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(r), radius, radius), brush_.Get());
        }
        if (i == selected_ && state_ == State::Open && springLit()) {
            const float bw = t.borderWidth * s, off = t.borderOffset * s + bw * 0.5f;
            const RectF br = inflate(r, off);
            brush_->SetColor(toD2D(env_.cfg->palette().accent));
            d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(br), radius + off, radius + off), brush_.Get(), bw);
        }
        if (it.label && settled > 0) {
            // [M] A5: подпись свёрнутого — на одной строке под полосой (под рамкой stripThumbHeight), а не под самой миниатюрой
            const float under = it.minimized ? r.y + r.h * 0.5f + (t.stripThumbHeight * 0.5f + t.stripLabelGap) * s : r.bottom() + t.labelGap * s;
            const D2D1_POINT_2F at = D2D1::Point2F(r.x + r.w * 0.5f - it.labelW * 0.5f, under - t.labelSize * 0.45f * s);
            brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.45f * settled));
            d2d->DrawTextLayout(D2D1::Point2F(at.x, at.y + std::max(1.0f, s)), it.label.Get(), brush_.Get());
            brush_->SetColor(D2D1::ColorF(1, 1, 1, settled));
            d2d->DrawTextLayout(at, it.label.Get(), brush_.Get());
        }
    }
    d2d->EndDraw();
    d2d->SetTarget(nullptr);
    surface_.present();
    if (showPending_) {
        showPending_ = false;
        surface_.setContentVisible(true);
        // Активное окно «поверх всех» Windows ставит наверх слоя — над строкой меню и над всеми окнами (и «поверх всех»,
        // как Claude); Dock — снова над нами: у Mac он виден и работает
        SetWindowPos(hwnd_, testMode_ ? HWND_BOTTOM : HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if(!testMode_) activateWindowNow(hwnd_); // клавиши — нам
        for (HWND d : {dockVisual_, dockHit_})
            if (d && IsWindow(d)) SetWindowPos(d, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        if (env_.requestFrame) env_.requestFrame();
    }
}

LRESULT AppExpose::onMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_ACTIVATE;
    case WM_MOUSEMOVE: {
        // Только настоящее движение: Windows шлёт WM_MOUSEMOVE и когда под курсором меняются окна — выбор стрелками
        // от этого не сбрасывается
        const POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (p.x == lastMouse_.x && p.y == lastMouse_.y) return 0;
        const bool first = lastMouse_.x == LONG_MIN;
        lastMouse_ = p;
        if (state_ == State::Open && !first) setSelected(itemAt(p));
        return 0;
    }
    case WM_LBUTTONDOWN:
        pressed_ = itemAt(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_LBUTTONUP: {
        // [M] A5a: щелчок по окну — выбор; A5b: щелчок мимо окон — выход без перемен
        const int at = itemAt(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (state_ != State::Open) return 0;
        if (at >= 0 && at == pressed_) choose(at);
        else if (at < 0 && pressed_ < 0) startClose(nullptr);
        pressed_ = -1;
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        onKey((UINT)wp);
        return 0;
    case WM_ACTIVATE:
        // Ушли в другое окно (Alt+Tab, щелчок по Dock, который открыл программу) — выходим, ничего не выбирая
        if (LOWORD(wp) == WA_INACTIVE && (state_ == State::Open || state_ == State::Opening)) {
            prevForeground_ = nullptr; // активное уже другое — не перебивать его
            startClose(nullptr);
        }
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

AppExpose::TestInfo AppExpose::testInfo() const {
    TestInfo ti;
    ti.shown = state_ == State::Open;
    ti.selected = selected_;
    for (const Item& it : items_) {
        ++ti.items;
        ti.minimized += it.minimized;
        ti.hwnds.push_back(it.hwnd);
        ti.rects.push_back(RECT{(LONG)it.to.x + monitor_.rect.left, (LONG)it.to.y + monitor_.rect.top, (LONG)it.to.right() + monitor_.rect.left,
                                (LONG)it.to.bottom() + monitor_.rect.top});
    }
    return ti;
}

void AppExpose::testClick(POINT screen) {
    const POINT p{screen.x - monitor_.rect.left, screen.y - monitor_.rect.top};
    pressed_ = itemAt(p);
    onMessage(WM_LBUTTONUP, 0, MAKELPARAM((SHORT)p.x, (SHORT)p.y));
}

} // namespace tahoe
