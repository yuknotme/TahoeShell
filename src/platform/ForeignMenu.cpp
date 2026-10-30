#include "platform/ForeignMenu.h"
#include "core/Log.h"

#include <UIAutomation.h>
#include <oleacc.h>

#include <condition_variable>
#include <deque>
#include <thread>

namespace tahoe::foreignmenu {

namespace {

constexpr DWORD kTimeoutMs = 700;            // ответ программы через UI Automation — не дольше (зависшая не держит поток)
constexpr int kPollMs = 15, kPollSteps = 14; // раскрытое подменю: его пункты появляются не сразу
constexpr int kMaxSubmenus = 6;              // подменю, читаемых заранее (каждое раскрывается на время чтения)
constexpr int kMaxWrapDepth = 10;            // слоёв обёрток до пунктов: у Chromium их шесть, у Steam (CEF) — семь
constexpr LONG kCheckMarkPx = 16;            // картинка пункта не больше — это галочка («✓ Online» у Steam — картинка 13×13)

using Elem = ComPtr<IUIAutomationElement>;

class Worker {
public:
    void post(std::function<void()> fn) {
        {
            std::lock_guard lock(m_);
            if (quit_) return;
            if (!t_.joinable()) t_ = std::thread([this] { run(); });
            q_.push_back(std::move(fn));
        }
        cv_.notify_one();
    }
    void stop() {
        {
            std::lock_guard lock(m_);
            quit_ = true;
        }
        cv_.notify_one();
        if (t_.joinable()) t_.join();
    }
    ~Worker() { stop(); }
    std::function<void()> onExit;

private:
    void run() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        for (;;) {
            std::function<void()> fn;
            {
                std::unique_lock lock(m_);
                cv_.wait(lock, [this] { return quit_ || !q_.empty(); });
                if (quit_) break;
                fn = std::move(q_.front());
                q_.pop_front();
            }
            fn();
        }
        if (onExit) onExit();
        CoUninitialize();
    }
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> q_;
    std::thread t_;
    bool quit_ = false;
};

Worker& worker() {
    static Worker w;
    return w;
}

ComPtr<IUIAutomation> g_uia;
ComPtr<IUIAutomationCacheRequest> g_cache;

IUIAutomation* uia() {
    if (g_uia) return g_uia.Get();
    ComPtr<IUIAutomation2> u2;
    if (SUCCEEDED(CoCreateInstance(__uuidof(CUIAutomation8), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&u2))) && u2) {
        u2->put_ConnectionTimeout(kTimeoutMs);
        u2->put_TransactionTimeout(kTimeoutMs);
        g_uia = u2;
    } else {
        CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_uia));
    }
    if (g_uia && SUCCEEDED(g_uia->CreateCacheRequest(&g_cache))) {
        // Всё, что нужно о пункте, — одним запросом к программе вместе с самим элементом
        for (PROPERTYID p : {UIA_ControlTypePropertyId, UIA_NamePropertyId, UIA_IsEnabledPropertyId, UIA_BoundingRectanglePropertyId,
                             UIA_AcceleratorKeyPropertyId, UIA_IsTogglePatternAvailablePropertyId, UIA_ToggleToggleStatePropertyId,
                             UIA_IsExpandCollapsePatternAvailablePropertyId, UIA_ExpandCollapseExpandCollapseStatePropertyId,
                             UIA_IsSelectionItemPatternAvailablePropertyId, UIA_SelectionItemIsSelectedPropertyId,
                             UIA_IsLegacyIAccessiblePatternAvailablePropertyId, UIA_LegacyIAccessibleStatePropertyId})
            g_cache->AddProperty(p);
    }
    worker().onExit = [] {
        g_cache.Reset();
        g_uia.Reset();
    };
    return g_uia.Get();
}

std::wstring bstr(BSTR b) {
    std::wstring s = b ? std::wstring(b, SysStringLen(b)) : std::wstring();
    SysFreeString(b);
    return s;
}

int cachedInt(IUIAutomationElement* e, PROPERTYID id) {
    VARIANT v{};
    if (FAILED(e->GetCachedPropertyValue(id, &v))) return 0;
    int r = v.vt == VT_I4 ? v.lVal : v.vt == VT_BOOL ? (v.boolVal != VARIANT_FALSE) : 0;
    VariantClear(&v);
    return r;
}

bool isItem(int ct) {
    return ct == UIA_MenuItemControlTypeId || ct == UIA_CheckBoxControlTypeId || ct == UIA_RadioButtonControlTypeId ||
           ct == UIA_SeparatorControlTypeId;
}

bool isWrapper(int ct) {
    return ct == UIA_PaneControlTypeId || ct == UIA_GroupControlTypeId || ct == UIA_MenuControlTypeId ||
           ct == UIA_MenuBarControlTypeId || ct == UIA_CustomControlTypeId || ct == UIA_DocumentControlTypeId ||
           ct == UIA_WindowControlTypeId || ct == UIA_ListControlTypeId;
}

// Пункты уровня в порядке дерева: обёртки (Pane, Group, Menu, Document — у Chromium до шести слоёв) насквозь; внутрь
// пунктов не спускаемся — там текст и картинки пункта, у WPF ещё и его раскрытое подменю
void collect(IUIAutomation* u, IUIAutomationElement* parent, std::vector<Elem>& out, int depth = 0) {
    ComPtr<IUIAutomationTreeWalker> walker;
    u->get_RawViewWalker(&walker);
    if (!walker || !g_cache) return;
    Elem c;
    walker->GetFirstChildElementBuildCache(parent, g_cache.Get(), &c);
    while (c) {
        const int ct = cachedInt(c.Get(), UIA_ControlTypePropertyId);
        if (isItem(ct)) out.push_back(c);
        else if (depth < kMaxWrapDepth && isWrapper(ct)) collect(u, c.Get(), out, depth + 1);
        Elem next;
        walker->GetNextSiblingElementBuildCache(c.Get(), g_cache.Get(), &next);
        c = next;
    }
}

// Пункт для показа; false — скрытый: Electron держит невидимые пункты в дереве с пустым прямоугольником (Discord:
// «Заглушить», «Откл. звук» — в меню их нет). Разделители — всегда: у Steam они в дереве без прямоугольника, а на
// экране есть
bool describe(IUIAutomation* u, IUIAutomationElement* e, NativeMenuItem& out, bool* unsized = nullptr) {
    const int ct = cachedInt(e, UIA_ControlTypePropertyId);
    if (ct == UIA_SeparatorControlTypeId) {
        out.separator = true;
        return true;
    }
    RECT r{};
    e->get_CachedBoundingRectangle(&r);
    if (r.right <= r.left || r.bottom <= r.top) return false;
    BSTR name = nullptr;
    e->get_CachedName(&name);
    std::wstring title = bstr(name);
    while (!title.empty() && iswspace(title.back())) title.pop_back();
    while (!title.empty() && iswspace(title.front())) title.erase(title.begin());
    if (title.empty()) return false;
    // Многоточие программ — тремя точками; у Mac — один знак
    if (title.size() >= 3 && title.compare(title.size() - 3, 3, L"...") == 0) title.replace(title.size() - 3, 3, L"…");
    out.title = title;
    BSTR accel = nullptr;
    e->get_CachedAcceleratorKey(&accel);
    out.shortcut = bstr(accel);
    BOOL enabled = TRUE;
    e->get_CachedIsEnabled(&enabled);
    out.enabled = enabled != FALSE;
    if (cachedInt(e, UIA_IsTogglePatternAvailablePropertyId))
        out.checked = cachedInt(e, UIA_ToggleToggleStatePropertyId) == ToggleState_On;
    if (!out.checked && cachedInt(e, UIA_IsSelectionItemPatternAvailablePropertyId))
        out.checked = cachedInt(e, UIA_SelectionItemIsSelectedPropertyId) != 0;
    if (!out.checked && cachedInt(e, UIA_IsLegacyIAccessiblePatternAvailablePropertyId))
        out.checked = (cachedInt(e, UIA_LegacyIAccessibleStatePropertyId) & STATE_SYSTEM_CHECKED) != 0;
    out.submenu = cachedInt(e, UIA_IsExpandCollapsePatternAvailablePropertyId) &&
                  cachedInt(e, UIA_ExpandCollapseExpandCollapseStatePropertyId) != ExpandCollapseState_LeafNode;
    if (!out.checked && !out.submenu && ct == UIA_MenuItemControlTypeId) {
        // Галочка картинкой (меню на HTML — Steam): маленькая картинка без подписи внутри пункта. Значки игр — 22×22
        ComPtr<IUIAutomationCondition> cond;
        VARIANT v{};
        v.vt = VT_I4;
        v.lVal = UIA_ImageControlTypeId;
        u->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &cond);
        Elem img;
        if (cond && SUCCEEDED(e->FindFirst(TreeScope_Descendants, cond.Get(), &img)) && img) {
            RECT ir{};
            img->get_CurrentBoundingRectangle(&ir);
            const LONG w = ir.right - ir.left, h = ir.bottom - ir.top;
            out.checked = w > 0 && h > 0 && w <= kCheckMarkPx && h <= kCheckMarkPx;
            // Картинка ещё без размера (страница меню не разложена) — галочку не узнать: прочитать ещё раз
            if ((w <= 0 || h <= 0) && unsized) *unsized = true;
        }
    }
    return true;
}

// Пункты, которые показываем, и их элементы (тот же отбор и порядок — у read и invoke)
void level(IUIAutomation* u, IUIAutomationElement* container, std::vector<NativeMenuItem>& items, std::vector<Elem>& elems,
           bool* unsized = nullptr) {
    std::vector<Elem> all;
    collect(u, container, all);
    for (auto& e : all) {
        NativeMenuItem item;
        if (!describe(u, e.Get(), item, unsized)) continue;
        items.push_back(std::move(item));
        elems.push_back(e);
    }
}

bool hasItems(const std::vector<NativeMenuItem>& items) {
    return std::any_of(items.begin(), items.end(), [](const NativeMenuItem& i) { return !i.separator; });
}

// Видимые всплывающие окна программы, кроме уже известных (подменю Chromium — своё окно)
std::vector<HWND> popupsOf(const std::vector<DWORD>& pids, const std::vector<HWND>& known) {
    struct Ctx {
        const std::vector<DWORD>* pids;
        const std::vector<HWND>* known;
        std::vector<HWND> out;
    } ctx{&pids, &known, {}};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        if (!IsWindowVisible(h) || !(GetWindowLongW(h, GWL_STYLE) & WS_POPUP)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (std::find(c->pids->begin(), c->pids->end(), pid) == c->pids->end()) return TRUE;
        if (std::find(c->known->begin(), c->known->end(), h) != c->known->end()) return TRUE;
        c->out.push_back(h);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.out;
}

// Раскрыть подменю пункта e и дождаться его пунктов: у WPF они появляются под самим пунктом, у Chromium — в новом окне
// (его, как и меню, прячет поток меню трея). opened — раскрытый пункт (свернуть потом)
bool expand(IUIAutomation* u, IUIAutomationElement* e, HWND menu, const std::vector<DWORD>& pids, std::vector<NativeMenuItem>& items,
            std::vector<Elem>& elems, ComPtr<IUIAutomationExpandCollapsePattern>& opened) {
    const std::vector<HWND> before = popupsOf(pids, {menu});
    ComPtr<IUIAutomationExpandCollapsePattern> ec;
    if (FAILED(e->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_PPV_ARGS(&ec))) || !ec || FAILED(ec->Expand())) {
        // Нет «раскрыть» — действие по умолчанию у пункта подменю и есть раскрытие
        ComPtr<IUIAutomationLegacyIAccessiblePattern> acc;
        if (FAILED(e->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId, IID_PPV_ARGS(&acc))) || !acc || FAILED(acc->DoDefaultAction()))
            return false;
    }
    opened = ec;
    std::vector<HWND> known = before;
    known.push_back(menu);
    for (int step = 0; step < kPollSteps; ++step) {
        Sleep(kPollMs);
        items.clear();
        elems.clear();
        level(u, e, items, elems);
        if (hasItems(items)) return true;
        for (HWND w : popupsOf(pids, known)) {
            Elem root;
            if (FAILED(u->ElementFromHandle(w, &root)) || !root) continue;
            items.clear();
            elems.clear();
            level(u, root.Get(), items, elems);
            if (hasItems(items)) return true;
        }
    }
    return false;
}

void collapse(ComPtr<IUIAutomationExpandCollapsePattern>& opened) {
    if (opened) opened->Collapse();
    opened.Reset();
}

} // namespace

void post(std::function<void()> task) { worker().post(std::move(task)); }
void stop() { worker().stop(); }

bool read(HWND menu, const std::vector<DWORD>& pids, std::vector<NativeMenuItem>& items, bool* settled) {
    IUIAutomation* u = uia();
    Elem root;
    if (!u || !IsWindow(menu) || FAILED(u->ElementFromHandle(menu, &root)) || !root) return false;
    std::vector<Elem> elems;
    items.clear();
    bool unsized = false;
    level(u, root.Get(), items, elems, &unsized);
    if (settled) *settled = !unsized;
    if (!hasItems(items)) return false;
    int budget = kMaxSubmenus;
    for (size_t i = 0; i < items.size(); ++i) {
        if (!items[i].submenu || !items[i].enabled || budget-- <= 0) continue;
        std::vector<Elem> subElems;
        ComPtr<IUIAutomationExpandCollapsePattern> opened;
        if (expand(u, elems[i].Get(), menu, pids, items[i].children, subElems, opened)) {
            for (auto& c : items[i].children) c.submenu = false; // глубже одного уровня не читаем
        } else {
            items[i].children.clear();
        }
        collapse(opened);
    }
    return true;
}

bool invoke(HWND menu, const std::vector<DWORD>& pids, const std::vector<int>& path, const std::vector<std::wstring>& titles) {
    IUIAutomation* u = uia();
    Elem root;
    if (path.empty() || !u || !IsWindow(menu) || FAILED(u->ElementFromHandle(menu, &root)) || !root) return false;
    std::vector<NativeMenuItem> items;
    std::vector<Elem> elems;
    level(u, root.Get(), items, elems);
    ComPtr<IUIAutomationExpandCollapsePattern> opened;
    for (size_t depth = 0; depth < path.size(); ++depth) {
        // Номер пункта — как при чтении; меню сменилось — ищем по названию
        int at = path[depth];
        const std::wstring want = depth < titles.size() ? titles[depth] : std::wstring();
        if (at < 0 || at >= (int)items.size() || (!want.empty() && items[(size_t)at].title != want)) {
            at = -1;
            for (size_t i = 0; i < items.size() && at < 0; ++i)
                if (!items[i].separator && items[i].title == want) at = (int)i;
        }
        if (at < 0) {
            TLOG("traymenu: item to choose is not in the app menu any more");
            return false;
        }
        IUIAutomationElement* e = elems[(size_t)at].Get();
        if (depth + 1 < path.size()) {
            std::vector<NativeMenuItem> subItems;
            std::vector<Elem> subElems;
            if (!expand(u, e, menu, pids, subItems, subElems, opened)) return false;
            items = std::move(subItems);
            elems = std::move(subElems);
            continue;
        }
        // Сам пункт: нажать (переключатель — переключить, радиокнопку — выбрать), как щелчок по нему
        ComPtr<IUIAutomationInvokePattern> inv;
        if (SUCCEEDED(e->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&inv))) && inv && SUCCEEDED(inv->Invoke())) return true;
        ComPtr<IUIAutomationTogglePattern> tog;
        if (SUCCEEDED(e->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(&tog))) && tog && SUCCEEDED(tog->Toggle())) return true;
        ComPtr<IUIAutomationSelectionItemPattern> sel;
        if (SUCCEEDED(e->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(&sel))) && sel && SUCCEEDED(sel->Select())) return true;
        ComPtr<IUIAutomationLegacyIAccessiblePattern> acc;
        if (SUCCEEDED(e->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId, IID_PPV_ARGS(&acc))) && acc && SUCCEEDED(acc->DoDefaultAction()))
            return true;
        TLOG("traymenu: the app's item took no action");
        return false;
    }
    return false;
}

} // namespace tahoe::foreignmenu
