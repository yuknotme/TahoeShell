#include "platform/UiaMenus.h"
#include "core/Log.h"
#include "platform/Launcher.h"

#include <UIAutomation.h>

#include <condition_variable>
#include <deque>
#include <thread>

namespace tahoe::uiamenu {

namespace {

// Ответ программы через UI Automation ждём не дольше (зависшая программа не держит поток навсегда)
constexpr DWORD kTimeoutMs = 1500;
// Раскрытое меню появляется не сразу: ждём его пункты шагами по kPollMs, всего до kPollSteps шагов
constexpr int kPollMs = 15, kPollSteps = 20;

using Elem = ComPtr<IUIAutomationElement>;

std::wstring bstr(BSTR b) {
    std::wstring s = b ? std::wstring(b, SysStringLen(b)) : std::wstring();
    SysFreeString(b);
    return s;
}

int controlType(IUIAutomationElement* e) {
    CONTROLTYPEID id = 0;
    e->get_CurrentControlType(&id);
    return id;
}

std::wstring nameOf(IUIAutomationElement* e) {
    BSTR b = nullptr;
    e->get_CurrentName(&b);
    return bstr(b);
}

// Пункты меню внутри container: сами пункты и разделители; обёртки (Menu у Qt, Group/Pane у WinUI) — насквозь
void collect(IUIAutomation* uia, IUIAutomationElement* container, std::vector<Elem>& out, int depth = 0) {
    ComPtr<IUIAutomationTreeWalker> walker;
    uia->get_ControlViewWalker(&walker);
    if (!walker) return;
    Elem c;
    walker->GetFirstChildElement(container, &c);
    while (c) {
        const int ct = controlType(c.Get());
        if (ct == UIA_MenuItemControlTypeId || ct == UIA_SeparatorControlTypeId) out.push_back(c);
        else if (depth < 3 && (ct == UIA_MenuControlTypeId || ct == UIA_GroupControlTypeId || ct == UIA_PaneControlTypeId ||
                               ct == UIA_CustomControlTypeId))
            collect(uia, c.Get(), out, depth + 1);
        Elem next;
        walker->GetNextSiblingElement(c.Get(), &next);
        c = next;
    }
}

// Строка меню программы — не «Системное меню» заголовка окна (у классических окон оно тоже MenuBar)
Elem findMenuBar(IUIAutomation* uia, IUIAutomationElement* root) {
    ComPtr<IUIAutomationCondition> cond;
    VARIANT v{};
    v.vt = VT_I4;
    v.lVal = UIA_MenuBarControlTypeId;
    uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &cond);
    ComPtr<IUIAutomationElementArray> all;
    if (!cond || FAILED(root->FindAll(TreeScope_Descendants, cond.Get(), &all)) || !all) return nullptr;
    int n = 0;
    all->get_Length(&n);
    Elem best;
    size_t bestCount = 0;
    for (int i = 0; i < n; ++i) {
        Elem e;
        all->GetElement(i, &e);
        if (!e) continue;
        BSTR aid = nullptr;
        e->get_CurrentAutomationId(&aid);
        if (bstr(aid) == L"SystemMenuBar") continue;
        BOOL off = FALSE;
        e->get_CurrentIsOffscreen(&off);
        if (off) continue; // спрятанная строка меню (Firefox без Alt) — её пункты не раскрыть
        std::vector<Elem> items;
        collect(uia, e.Get(), items);
        size_t count = 0;
        for (auto& it : items) {
            const std::wstring nm = nameOf(it.Get());
            if (!nm.empty() && nm != L"System" && nm != L"Система") ++count;
        }
        if (count > bestCount) {
            best = e;
            bestCount = count;
        }
    }
    return best;
}

Item itemOf(IUIAutomationElement* e) {
    Item it;
    if (controlType(e) == UIA_SeparatorControlTypeId) {
        it.separator = true;
        return it;
    }
    it.title = nameOf(e);
    BOOL en = TRUE;
    e->get_CurrentIsEnabled(&en);
    it.enabled = en != FALSE;
    BSTR acc = nullptr;
    e->get_CurrentAcceleratorKey(&acc);
    it.accel = bstr(acc);
    // Подменю — у кого есть «раскрыть» ([M] у простых пунктов Qt и WinUI — только «нажать»; у подменю Qt — и то, и то)
    ComPtr<IUnknown> ec;
    e->GetCurrentPattern(UIA_ExpandCollapsePatternId, &ec);
    it.submenu = ec != nullptr;
    ComPtr<IUIAutomationTogglePattern> toggle;
    if (SUCCEEDED(e->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(&toggle))) && toggle) {
        ToggleState st = ToggleState_Off;
        toggle->get_CurrentToggleState(&st);
        it.checked = st == ToggleState_On;
    }
    ComPtr<IUIAutomationSelectionItemPattern> si;
    if (SUCCEEDED(e->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(&si))) && si) {
        BOOL s = FALSE;
        si->get_CurrentIsSelected(&s);
        it.checked |= s != FALSE;
    }
    return it;
}

// Видимое всплывающее меню программы pid (у WinUI и WPF раскрытое меню — не потомок пункта, а отдельное окно)
void popupItems(IUIAutomation* uia, IUIAutomationElement* root, DWORD pid, std::vector<Elem>& out) {
    VARIANT vt{}, vp{}, vo{};
    vt.vt = VT_I4;
    vt.lVal = UIA_MenuControlTypeId;
    vp.vt = VT_I4;
    vp.lVal = (LONG)pid;
    vo.vt = VT_BOOL;
    vo.boolVal = VARIANT_FALSE;
    ComPtr<IUIAutomationCondition> ct, pc, oc, both, all3;
    uia->CreatePropertyCondition(UIA_ControlTypePropertyId, vt, &ct);
    uia->CreatePropertyCondition(UIA_ProcessIdPropertyId, vp, &pc);
    uia->CreatePropertyCondition(UIA_IsOffscreenPropertyId, vo, &oc);
    if (!ct || !pc || !oc) return;
    uia->CreateAndCondition(ct.Get(), oc.Get(), &both);
    uia->CreateAndCondition(both.Get(), pc.Get(), &all3);
    Elem desktop;
    uia->GetRootElement(&desktop);
    for (IUIAutomationElement* where : {root, desktop.Get()}) {
        if (!where) continue;
        Elem menu;
        where->FindFirst(where == root ? TreeScope_Descendants : TreeScope_Children, all3.Get(), &menu);
        if (!menu) continue;
        collect(uia, menu.Get(), out);
        if (!out.empty()) return;
    }
}

// Раскрыть пункт (запомнив, что раскрыли, — закрыть потом) и вернуть его пункты
bool expandList(IUIAutomation* uia, IUIAutomationElement* root, DWORD pid, IUIAutomationElement* item, std::vector<Elem>& out,
                std::vector<ComPtr<IUIAutomationExpandCollapsePattern>>& opened) {
    out.clear();
    collect(uia, item, out); // уже раскрыто или пункты видны и так (WPF, WinForms)
    if (!out.empty()) return true;
    ComPtr<IUIAutomationExpandCollapsePattern> ec;
    if (FAILED(item->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_PPV_ARGS(&ec))) || !ec) return false;
    ExpandCollapseState st = ExpandCollapseState_Collapsed;
    ec->get_CurrentExpandCollapseState(&st);
    if (st != ExpandCollapseState_Expanded) {
        if (FAILED(ec->Expand())) return false;
        opened.push_back(ec);
    }
    for (int t = 0; t < kPollSteps; ++t) {
        collect(uia, item, out);
        if (out.empty()) popupItems(uia, root, pid, out);
        if (!out.empty()) return true;
        Sleep(kPollMs);
    }
    return false;
}

Elem pick(const std::vector<Elem>& list, const Step& s) {
    if (s.index >= 0 && s.index < (int)list.size() && nameOf(list[s.index].Get()) == s.name) return list[s.index];
    for (auto& e : list)
        if (nameOf(e.Get()) == s.name) return e; // меню сменилось — по названию
    return nullptr;
}

void collapseAll(std::vector<ComPtr<IUIAutomationExpandCollapsePattern>>& opened) {
    for (auto it = opened.rbegin(); it != opened.rend(); ++it) (*it)->Collapse();
    opened.clear();
}

// Свой поток с многопоточным COM (так UI Automation советует клиентам: ответы не ждут нашей очереди сообщений)
class Worker {
public:
    void post(std::function<void()> fn) {
        {
            std::lock_guard lock(m_);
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
    worker().onExit = [] { g_uia.Reset(); };
    return g_uia.Get();
}

// Дойти по пути до пункта: раскрывая заголовок и подменю по дороге
Elem walkTo(IUIAutomation* u, HWND hwnd, const Path& path, Elem& root, DWORD& pid,
            std::vector<ComPtr<IUIAutomationExpandCollapsePattern>>& opened) {
    if (path.empty() || FAILED(u->ElementFromHandle(hwnd, &root)) || !root) return nullptr;
    GetWindowThreadProcessId(hwnd, &pid);
    Elem bar = findMenuBar(u, root.Get());
    if (!bar) return nullptr;
    std::vector<Elem> level;
    collect(u, bar.Get(), level);
    Elem cur = pick(level, path[0]);
    for (size_t i = 1; cur && i < path.size(); ++i) {
        if (!expandList(u, root.Get(), pid, cur.Get(), level, opened)) return nullptr;
        cur = pick(level, path[i]);
    }
    return cur;
}

} // namespace

Reader& Reader::get() {
    static Reader r;
    return r;
}

bool Reader::worthAsking(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || isElevatedWindow(hwnd)) return false;
    wchar_t cls[128] = {};
    GetClassNameW(hwnd, cls, (int)std::size(cls));
    const std::wstring c = cls;
    // Chromium, Electron, Firefox: обращение UIA включает доступность всего содержимого страницы (заметно тормозит)
    return c != L"Chrome_WidgetWin_1" && c != L"MozillaWindowClass" && c != L"CabinetWClass" && c != L"Progman" && c != L"WorkerW";
}

void Reader::stop() { worker().stop(); }

void Reader::probe(HWND hwnd, std::function<void(Probe)> done) {
    const uint64_t gen = ++probeGen_;
    worker().post([this, hwnd, done, gen] {
        Probe out;
        if (gen != probeGen_.load()) {
            // Окно уже сменилось — спрашивать незачем. Но ответить надо: молчание вызывающий считал «спросили, ответа
            // нет» навсегда, и у этого окна меню программы больше не появлялись
            out.skipped = true;
            done(std::move(out));
            return;
        }
        IUIAutomation* u = uia();
        Elem root;
        if (u && IsWindow(hwnd) && SUCCEEDED(u->ElementFromHandle(hwnd, &root)) && root) {
            if (Elem bar = findMenuBar(u, root.Get())) {
                std::vector<Elem> items;
                collect(u, bar.Get(), items);
                for (auto& e : items) {
                    Item it = itemOf(e.Get());
                    if (!it.separator && !it.title.empty()) out.titles.push_back(std::move(it));
                }
            }
            if (out.titles.empty()) {
                // Кнопки панели команд, у которых программа сама назвала сочетание (WinUI AppBarButton)
                VARIANT vb{}, ve{};
                vb.vt = VT_I4;
                vb.lVal = UIA_ButtonControlTypeId;
                ve.vt = VT_BSTR;
                ve.bstrVal = SysAllocString(L"");
                ComPtr<IUIAutomationCondition> isButton, emptyKey, hasKey, both;
                u->CreatePropertyCondition(UIA_ControlTypePropertyId, vb, &isButton);
                u->CreatePropertyCondition(UIA_AcceleratorKeyPropertyId, ve, &emptyKey);
                VariantClear(&ve);
                if (isButton && emptyKey) {
                    u->CreateNotCondition(emptyKey.Get(), &hasKey);
                    u->CreateAndCondition(isButton.Get(), hasKey.Get(), &both);
                }
                ComPtr<IUIAutomationElementArray> all;
                if (both && SUCCEEDED(root->FindAll(TreeScope_Descendants, both.Get(), &all)) && all) {
                    int n = 0;
                    all->get_Length(&n);
                    for (int i = 0; i < n && out.commands.size() < 40; ++i) {
                        Elem e;
                        all->GetElement(i, &e);
                        BOOL off = FALSE;
                        if (!e || (e->get_CurrentIsOffscreen(&off), off)) continue;
                        Item it = itemOf(e.Get());
                        if (!it.title.empty() && !it.accel.empty()) out.commands.push_back(std::move(it));
                    }
                }
            }
        }
        done(std::move(out));
    });
}

void Reader::read(HWND hwnd, Path path, std::function<void(std::vector<Item>)> done) {
    worker().post([hwnd, path, done] {
        std::vector<Item> out;
        IUIAutomation* u = uia();
        std::vector<ComPtr<IUIAutomationExpandCollapsePattern>> opened;
        Elem root;
        DWORD pid = 0;
        if (u && IsWindow(hwnd)) {
            if (Elem target = walkTo(u, hwnd, path, root, pid, opened)) {
                std::vector<Elem> items;
                if (expandList(u, root.Get(), pid, target.Get(), items, opened))
                    for (auto& e : items) out.push_back(itemOf(e.Get()));
            }
            collapseAll(opened);
        }
        done(std::move(out));
    });
}

void Reader::invoke(HWND hwnd, Path path) {
    worker().post([hwnd, path] {
        IUIAutomation* u = uia();
        if (!u || !IsWindow(hwnd)) return;
        std::vector<ComPtr<IUIAutomationExpandCollapsePattern>> opened;
        Elem root;
        DWORD pid = 0;
        Elem target = walkTo(u, hwnd, path, root, pid, opened);
        bool done = false;
        if (target) {
            ComPtr<IUIAutomationInvokePattern> inv;
            ComPtr<IUIAutomationTogglePattern> tog;
            ComPtr<IUIAutomationSelectionItemPattern> sel;
            if (SUCCEEDED(target->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&inv))) && inv) done = SUCCEEDED(inv->Invoke());
            else if (SUCCEEDED(target->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(&tog))) && tog) done = SUCCEEDED(tog->Toggle());
            else if (SUCCEEDED(target->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(&sel))) && sel) done = SUCCEEDED(sel->Select());
        }
        if (!done) TLOG("uia menu: could not invoke %s", path.empty() ? "" : narrow(path.back().name).c_str());
        // Программа закрывает своё меню сама после команды; не закрыла (или не вышло) — закрываем мы
        for (auto it = opened.rbegin(); it != opened.rend(); ++it) {
            ExpandCollapseState st = ExpandCollapseState_Collapsed;
            if (SUCCEEDED((*it)->get_CurrentExpandCollapseState(&st)) && st == ExpandCollapseState_Expanded) (*it)->Collapse();
        }
    });
}

} // namespace tahoe::uiamenu
