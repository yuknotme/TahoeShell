#include "Probe.h"

#include "Common.h"

#include <ole2.h> // UIAutomation.h ждёт COM-заголовков, а WIN32_LEAN_AND_MEAN их убирает
#include <UIAutomation.h>
#include <dwmapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <deque>
#include <mutex>

using Microsoft::WRL::ComPtr;

namespace tl {

RECT Buttons::unionRect() const {
    RECT u{};
    bool first = true;
    for (int i = 0; i < 3; ++i) {
        if (!has[i]) continue;
        if (first) u = r[i], first = false;
        else UnionRect(&u, &u, &r[i]);
    }
    if (!first && extra.right > extra.left) UnionRect(&u, &u, &extra);
    return u;
}

static int codeIndex(LRESULT ht) {
    switch (ht) {
    case HTCLOSE: return BtnClose;
    case HTMINBUTTON: return BtnMin;
    case HTMAXBUTTON: return BtnMax;
    default: return -1;
    }
}

// Не нашли закрыть/свернуть, но нашли «развернуть» (так отвечают программы ради макетов прикрепления) — достраиваем
// соседей того же размера по порядку Windows: [свернуть][развернуть][закрыть]
static void inferNeighbours(Buttons& b) {
    if (!b.has[BtnMax]) return;
    const RECT m = b.r[BtnMax];
    const int w = m.right - m.left;
    if (!b.has[BtnClose]) b.r[BtnClose] = RECT{m.right, m.top, m.right + w, m.bottom}, b.has[BtnClose] = b.inferred[BtnClose] = true;
    if (!b.has[BtnMin]) b.r[BtnMin] = RECT{m.left - w, m.top, m.left, m.bottom}, b.has[BtnMin] = b.inferred[BtnMin] = true;
}

Buttons probeHitTest(HWND h) {
    Buttons b;
    b.source = L"nchittest";
    GetWindowRect(h, &b.window);
    b.frame = frameBounds(h);
    const double t0 = nowMs();
    bool hung = false;
    auto hit = [&](int x, int y) -> int {
        DWORD_PTR res = 0;
        ++b.calls;
        if (!SendMessageTimeoutW(h, WM_NCHITTEST, 0, MAKELPARAM((WORD)(short)x, (WORD)(short)y), SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT,
                                 250, &res)) {
            hung = true;
            return -2;
        }
        return codeIndex((LRESULT)res);
    };
    const RECT& f = b.frame;
    const int x0 = std::max(f.left, f.right - 420), y1 = std::min(f.bottom, f.top + 84);
    const int sx = 2, sy = 3;
    RECT bb[3];
    bool has[3] = {};
    for (int y = f.top; y < y1 && !hung; y += sy)
        for (int x = x0; x < f.right && !hung; x += sx) {
            const int k = hit(x, y);
            if (k < 0) continue;
            if (!has[k]) bb[k] = RECT{x, y, x, y}, has[k] = true;
            bb[k].left = std::min<LONG>(bb[k].left, x), bb[k].right = std::max<LONG>(bb[k].right, x);
            bb[k].top = std::min<LONG>(bb[k].top, y), bb[k].bottom = std::max<LONG>(bb[k].bottom, y);
        }
    // Края — до пикселя по средним линиям
    for (int k = 0; k < 3 && !hung; ++k) {
        if (!has[k]) continue;
        RECT& r = bb[k];
        const int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
        for (int x = r.left - 1; x > r.left - sx && hit(x, cy) == k; --x) r.left = x;
        for (int x = r.right + 1; x < r.right + sx && hit(x, cy) == k; ++x) r.right = x;
        for (int y = r.top - 1; y > r.top - sy && y >= f.top && hit(cx, y) == k; --y) r.top = y;
        for (int y = r.bottom + 1; y < r.bottom + sy && hit(cx, y) == k; ++y) r.bottom = y;
        r.right += 1, r.bottom += 1;
        b.r[k] = r, b.has[k] = true;
    }
    if (hung) {
        b = Buttons{};
        b.source = L"hung";
    } else {
        inferNeighbours(b);
    }
    b.ms = nowMs() - t0;
    return b;
}

static int matchName(std::wstring name, std::wstring aid) {
    name = lower(name), aid = lower(aid);
    auto is = [&](const wchar_t* s) { return name == s || aid == s; };
    if (is(L"close") || is(L"закрыть") || is(L"close window")) return BtnClose;
    if (is(L"minimize") || is(L"minimise") || is(L"свернуть")) return BtnMin;
    if (is(L"maximize") || is(L"maximise") || is(L"restore") || is(L"restore down") || is(L"развернуть") ||
        is(L"восстановить") || is(L"maximize-restore"))
        return BtnMax;
    return -1;
}

Buttons probeUia(HWND h, int budgetMs) {
    Buttons b;
    b.source = L"uia";
    GetWindowRect(h, &b.window);
    b.frame = frameBounds(h);
    // UI Automation — по одному потоку за раз: два потока, создающие её одновременно, получают E_FAIL на
    // CreateCacheRequest (замер 2026-10-29: Проводник и Блокнот вместе). В оболочке — один поток UIA на всех
    static std::mutex uiaMx;
    std::lock_guard uiaLock(uiaMx);
    const double t0 = nowMs();
    ComPtr<IUIAutomation> uia;
    ComPtr<IUIAutomationCacheRequest> cache;
    ComPtr<IUIAutomationCondition> all;
    HRESULT hr = CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia));
    if (SUCCEEDED(hr)) hr = uia->CreateCacheRequest(&cache);
    if (SUCCEEDED(hr)) hr = uia->CreateTrueCondition(&all);
    if (FAILED(hr) || !cache || !all) {
        logf(L"UI Automation недоступна: 0x%08X", (unsigned)hr);
        b.source = L"uia-unavailable";
        return b;
    }
    for (PROPERTYID p : {UIA_ControlTypePropertyId, UIA_NamePropertyId, UIA_AutomationIdPropertyId, UIA_BoundingRectanglePropertyId})
        cache->AddProperty(p);
    const RECT& f = b.frame;
    const LONG stripTop = f.top - 4, stripBottom = f.top + 90;
    RECT best[3]{};
    bool has[3] = {};
    auto tryPass = [&]() {
        ComPtr<IUIAutomationElement> root;
        if (FAILED(uia->ElementFromHandleBuildCache(h, cache.Get(), &root)) || !root) return;
        std::deque<std::pair<ComPtr<IUIAutomationElement>, int>> q;
        q.push_back({root, 0});
        int visited = 0;
        while (!q.empty() && visited < 4000 && nowMs() - t0 < budgetMs) {
            auto [el, depth] = q.front();
            q.pop_front();
            ++visited;
            ++b.calls;
            ComPtr<IUIAutomationElementArray> kids;
            if (FAILED(el->FindAllBuildCache(TreeScope_Children, all.Get(), cache.Get(), &kids)) || !kids) continue;
            int n = 0;
            kids->get_Length(&n);
            for (int i = 0; i < n; ++i) {
                ComPtr<IUIAutomationElement> k;
                if (FAILED(kids->GetElement(i, &k)) || !k) continue;
                CONTROLTYPEID ct = 0;
                k->get_CachedControlType(&ct);
                RECT r{};
                k->get_CachedBoundingRectangle(&r);
                const bool empty = r.right <= r.left || r.bottom <= r.top;
                if (ct == UIA_ButtonControlTypeId && !empty) {
                    BSTR name = nullptr, aid = nullptr;
                    k->get_CachedName(&name);
                    k->get_CachedAutomationId(&aid);
                    const int m = matchName(name ? name : L"", aid ? aid : L"");
                    SysFreeString(name);
                    SysFreeString(aid);
                    const LONG w = r.right - r.left;
                    // Кнопка заголовка: у верхнего края окна, в правой его части, разумного размера
                    if (m >= 0 && r.top < f.top + 70 && r.bottom <= f.top + 110 && w >= 10 && w <= 140 && r.left > f.left + (f.right - f.left) / 2) {
                        if (!has[m] || r.right > best[m].right) best[m] = r, has[m] = true;
                    }
                }
                if (depth < 18 && (empty || (r.bottom > stripTop && r.top < stripBottom))) q.push_back({k, depth + 1});
            }
        }
    };
    tryPass();
    // Chromium включает дерево специальных возможностей по первому запросу — второй проход его уже видит
    if (!has[0] && !has[1] && !has[2] && nowMs() - t0 < budgetMs) {
        Sleep(400);
        tryPass();
    }
    for (int k = 0; k < 3; ++k) b.r[k] = best[k], b.has[k] = has[k];
    inferNeighbours(b);
    b.ms = nowMs() - t0;
    return b;
}

RECT dwmCaptionBounds(HWND h) {
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_CAPTION_BUTTON_BOUNDS, &r, sizeof(r)))) return RECT{};
    return r;
}

// Программы, чьи кнопки не видны ни Windows, ни UI Automation (рисуют их сами в своём веб-движке), — места кнопок
// по снимку экрана. Steam (CEF, окно SDL_app): три кнопки 34 пикс шириной у правого края, середина ряда — в 17.5 от
// верха [замер 2026-10-29, 96 DPI]
static void profileButtons(HWND h, Buttons& b) {
    if (lower(baseName(exeOfWindow(h))) != L"steamwebhelper.exe" || classOf(h) != L"SDL_app") return;
    const float s = GetDpiForWindow(h) / 96.0f;
    const RECT f = b.frame;
    auto px = [&](float v) { return (LONG)lround(v * s); };
    for (int k = 0; k < 3; ++k) {
        const int slot = k == BtnClose ? 0 : k == BtnMax ? 1 : 2; // справа налево: закрыть, развернуть, свернуть
        b.r[k] = RECT{f.right - px(34.0f * (slot + 1)), f.top + px(1), f.right - px(34.0f * slot), f.top + px(34)};
        b.has[k] = true;
    }
    b.source = L"profile";
}

// Кнопки, которые рисует сам Windows, на WM_NCHITTEST отвечают прямоугольниками меньше видимых (замер на окне с рамкой
// Windows 11: 30×20 при видимых 42×28, «—» выглядывала из-под подложки) — подложку растягиваем до границ DWM
static void widenByDwm(Buttons& b, HWND h) {
    RECT d = dwmCaptionBounds(h);
    if (d.right <= d.left) return;
    OffsetRect(&d, b.window.left, b.window.top);
    RECT u = b.unionRect(), x;
    if (IntersectRect(&x, &u, &d)) b.extra = d;
}

Buttons probeAll(HWND h, bool allowUia) {
    Buttons b = probeHitTest(h);
    if (b.source == L"hung") return b;
    if (b.any() && !allowUia) {
        widenByDwm(b, h);
        return b;
    }
    if (b.any()) {
        // Где UI Automation знает ту же кнопку рядом с найденными — её прямоугольник: он совпадает с тем, что видно на экране
        // (у кнопок DWM ответы WM_NCHITTEST ещё и сдвинуты — середина «свернуть» вне видимой кнопки)
        Buttons u = probeUia(h, 1200);
        const RECT hu = b.unionRect();
        int matched = 0;
        for (int k = 0; k < 3; ++k) {
            if (!u.has[k] || u.inferred[k]) continue;
            const RECT& r = u.r[k];
            if (r.right < hu.left - 60 || r.left > hu.right + 60 || r.bottom < hu.top - 20 || r.top > hu.bottom + 20) continue;
            b.r[k] = r, b.has[k] = true, b.inferred[k] = false, ++matched;
        }
        b.ms += u.ms, b.calls += u.calls;
        if (matched) b.source = L"nchittest+uia";
        else widenByDwm(b, h);
        return b;
    }
    Buttons u = probeUia(h);
    u.calls += b.calls;
    u.ms += b.ms;
    if (!u.any() && u.source == L"uia") u.source = L"none";
    if (!u.any()) profileButtons(h, u);
    return u;
}

std::wstring describe(const Buttons& b) {
    std::wstring s;
    wchar_t buf[200];
    static const wchar_t* names[3] = {L"close", L"min", L"max"};
    for (int k = 0; k < 3; ++k) {
        if (!b.has[k]) continue;
        const RECT& r = b.r[k];
        swprintf_s(buf, L"%s%s=(%ld,%ld %ldx%ld) ", names[k], b.inferred[k] ? L"*" : L"", r.left - b.window.right, r.top - b.window.top,
                   r.right - r.left, r.bottom - r.top);
        s += buf;
    }
    if (s.empty()) s = L"(нет кнопок) ";
    swprintf_s(buf, L"src=%s %.0f ms, %d запросов", b.source.c_str(), b.ms, b.calls);
    return s + buf;
}

} // namespace tl
