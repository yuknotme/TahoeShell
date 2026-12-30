#include "platform/DesktopShell.h"
#include "core/Log.h"

#include <commctrl.h>
#include <exdisp.h>
#include <oleacc.h>
#include <propkey.h>
#include <shellscalingapi.h>

#include <cstdio>

namespace tahoe::desk {

namespace {

std::wstring takeString(PWSTR s) {
    std::wstring out = s ? s : L"";
    CoTaskMemFree(s);
    return out;
}

struct SortProp {
    SortKey key;
    PROPERTYKEY prop;
};
const SortProp kSortProps[] = {
    {SortKey::Name, PKEY_ItemNameDisplay}, {SortKey::Kind, PKEY_ItemTypeText},     {SortKey::DateOpened, PKEY_DateAccessed},
    {SortKey::DateModified, PKEY_DateModified}, {SortKey::DateCreated, PKEY_DateCreated}, {SortKey::Size, PKEY_Size},
};

} // namespace

// ───────────────────────────── окна ─────────────────────────────

Windows findWindows() {
    Windows w;
    // Обычно SHELLDLL_DefView лежит в Progman; при слайд-шоу и живых обоях Проводник переносит его в WorkerW
    HWND progman = FindWindowW(L"Progman", nullptr);
    HWND def = progman ? FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr) : nullptr;
    HWND top = progman;
    if (!def) {
        HWND worker = nullptr;
        while ((worker = FindWindowExW(nullptr, worker, L"WorkerW", nullptr)) != nullptr) {
            def = FindWindowExW(worker, nullptr, L"SHELLDLL_DefView", nullptr);
            if (def) {
                top = worker;
                break;
            }
        }
    }
    if (!def) return w;
    w.top = top;
    w.view = def;
    w.list = FindWindowExW(def, nullptr, L"SysListView32", nullptr);
    return w;
}

bool isDesktopWindow(HWND hwnd, const Windows& w) {
    if (!hwnd || !w.view) return false;
    if (hwnd == w.list || hwnd == w.view || hwnd == w.top) return true;
    // Значки скрыты или под курсором дочернее окно Progman (живые обои кладут своё окно в WorkerW внутри Progman)
    return GetAncestor(hwnd, GA_ROOT) == w.top && !IsWindowVisible(w.list);
}

namespace {

const char* awarenessName(HWND w) {
    switch (GetAwarenessFromDpiAwarenessContext(GetWindowDpiAwarenessContext(w))) {
    case DPI_AWARENESS_UNAWARE: return "unaware";
    case DPI_AWARENESS_SYSTEM_AWARE: return "system";
    case DPI_AWARENESS_PER_MONITOR_AWARE: return "per-monitor";
    default: return "?";
    }
}

// Уровень прав процесса (как у UAC): 0x2000 — обычный, 0x3000 — администратор; 0 — не открыть
DWORD integrityOf(DWORD pid) {
    DWORD rid = 0;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return 0;
    HANDLE token = nullptr;
    if (OpenProcessToken(proc, TOKEN_QUERY, &token)) {
        BYTE buf[64];
        DWORD n = 0;
        if (GetTokenInformation(token, TokenIntegrityLevel, buf, sizeof(buf), &n)) {
            PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf)->Label.Sid;
            rid = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
        }
        CloseHandle(token);
    }
    CloseHandle(proc);
    return rid;
}

} // namespace

std::string describeWindows(const Windows& w) {
    char buf[512];
    if (!w.view) return "desktop windows: no SHELLDLL_DefView";
    wchar_t cls[64]{};
    GetClassNameW(w.top, cls, 63);
    DWORD pid = 0;
    GetWindowThreadProcessId(w.list ? w.list : w.view, &pid);
    // Сколько окон WorkerW и есть ли представление прямо в Progman (Windows 11 24H2+ кладёт WorkerW обоев внутрь Progman)
    int workers = 0, childWorkers = 0;
    for (HWND x = nullptr; (x = FindWindowExW(nullptr, x, L"WorkerW", nullptr)) != nullptr;) ++workers;
    if (HWND pm = FindWindowW(L"Progman", nullptr))
        for (HWND x = nullptr; (x = FindWindowExW(pm, x, L"WorkerW", nullptr)) != nullptr;) ++childWorkers;
    RECT lr{};
    if (w.list) GetWindowRect(w.list, &lr);
    snprintf(buf, sizeof(buf),
             "desktop windows: view in %S, list %s (%ld,%ld-%ld,%ld, dpi %u, %s), WorkerW %d top-level + %d in Progman, "
             "Explorer integrity 0x%lx vs ours 0x%lx",
             cls, w.list ? (IsWindowVisible(w.list) ? "visible" : "hidden") : "missing", lr.left, lr.top, lr.right, lr.bottom,
             w.list ? GetDpiForWindow(w.list) : 0, w.list ? awarenessName(w.list) : "-", workers, childWorkers, (unsigned long)integrityOf(pid),
             (unsigned long)integrityOf(GetCurrentProcessId()));
    std::string out = buf;
    // Мониторы с масштабом: значки на мониторе другого масштаба — частая причина расхождений
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT r, LPARAM p) -> BOOL {
        UINT dx = 0, dy = 0;
        GetDpiForMonitor(m, MDT_EFFECTIVE_DPI, &dx, &dy);
        char b[96];
        snprintf(b, sizeof(b), "; monitor %ld,%ld-%ld,%ld at %u%%", r->left, r->top, r->right, r->bottom, dx * 100 / 96);
        *reinterpret_cast<std::string*>(p) += b;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));
    return out;
}

bool desktopHasKeyboard() {
    const Windows w = findWindows();
    const HWND fg = GetForegroundWindow();
    if (!w.view || !fg || fg != w.top) return false;
    GUITHREADINFO gti{sizeof(gti)};
    if (!GetGUIThreadInfo(GetWindowThreadProcessId(fg, nullptr), &gti)) return false;
    // В поле переименования клавиша меню — меню текста Windows («Вырезать», «Копировать»…), как у Mac в поле имени
    return gti.hwndFocus == w.list || gti.hwndFocus == w.view || gti.hwndFocus == w.top;
}

// ───────────────────────────── представление ─────────────────────────────

bool View::attach() {
    wins_ = findWindows();
    if (folderView_ && view_) {
        HWND hv = nullptr;
        if (SUCCEEDED(view_->GetWindow(&hv)) && hv == wins_.view && IsWindow(hv)) return true;
    }
    folderView_.Reset();
    view_.Reset();
    if (!wins_.view) return false;
    ComPtr<IShellWindows> shellWindows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&shellWindows)))) return false;
    VARIANT loc{};
    loc.vt = VT_I4;
    loc.lVal = CSIDL_DESKTOP;
    VARIANT empty{};
    long hwnd = 0;
    ComPtr<IDispatch> disp;
    if (shellWindows->FindWindowSW(&loc, &empty, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, &disp) != S_OK || !disp) return false;
    ComPtr<IServiceProvider> sp;
    ComPtr<IShellBrowser> browser;
    if (FAILED(disp.As(&sp)) || FAILED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser)))) return false;
    if (FAILED(browser->QueryActiveShellView(&view_)) || FAILED(view_.As(&folderView_))) {
        view_.Reset();
        folderView_.Reset();
        return false;
    }
    return true;
}

std::vector<Item> View::items(size_t bound,bool* complete,const std::atomic<bool>* stop) {
    if(complete) *complete=false;
    std::vector<Item> out;
    if (!folderView_) return out;
    int n = 0;
    if (FAILED(folderView_->ItemCount(SVGIO_ALLVIEW, &n))) return out;
    if(n<0 || (bound && size_t(n)>bound)) return out;
    const std::vector<int> sel = bound?std::vector<int>{}:selection();
    const int iconPx = info().iconSize;
    for (int i = 0; i < n; ++i) {
        if(stop && stop->load()) return {};
        Item it;
        it.index = i;
        ComPtr<IShellItem> si;
        if (FAILED(folderView_->GetItem(i, IID_PPV_ARGS(&si)))) continue;
        PWSTR s = nullptr;
        if (SUCCEEDED(si->GetDisplayName(SIGDN_NORMALDISPLAY, &s))) it.name = takeString(s);
        if (SUCCEEDED(si->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &s))) it.parsing = takeString(s);
        SFGAOF attr = 0;
        si->GetAttributes(SFGAO_FOLDER | SFGAO_FILESYSTEM | SFGAO_LINK | SFGAO_STREAM | SFGAO_CANRENAME, &attr);
        it.folder = (attr & SFGAO_FOLDER) && !(attr & SFGAO_STREAM); // .zip — и папка, и файл: считаем файлом
        it.fileSystem = (attr & SFGAO_FILESYSTEM) != 0;
        it.link = (attr & SFGAO_LINK) != 0;
        it.canRename = (attr & SFGAO_CANRENAME) != 0;
        if (it.fileSystem && SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &s))) it.path = takeString(s);
        it.selected = std::find(sel.begin(), sel.end(), i) != sel.end();
        // Место значка — по MSAA (то же, что видит экранный диктор): прямоугольник значка с подписью
        LPITEMIDLIST pidl = nullptr;
        if (SUCCEEDED(folderView_->Item(i, reinterpret_cast<PITEMID_CHILD*>(&pidl))) && pidl) {
            POINT pt{};
            if (SUCCEEDED(folderView_->GetItemPosition(reinterpret_cast<PCUITEMID_CHILD>(pidl), &pt)) && wins_.list) {
                ClientToScreen(wins_.list, &pt);
                it.icon = RECT{pt.x, pt.y, pt.x + iconPx, pt.y + iconPx};
            }
            CoTaskMemFree(pidl);
        }
        out.push_back(std::move(it));
    }
    if(complete) *complete=out.size()==size_t(n);
    if(bound) return out;
    // Точные прямоугольники — у самого списка значков (MSAA: дочерний элемент i + 1 — значок i)
    ComPtr<IAccessible> acc;
    if (wins_.list && SUCCEEDED(AccessibleObjectFromWindow(wins_.list, (DWORD)OBJID_CLIENT, IID_PPV_ARGS(&acc)))) {
        for (Item& it : out) {
            VARIANT child{};
            child.vt = VT_I4;
            child.lVal = it.index + 1;
            long l = 0, t = 0, w = 0, h = 0;
            if (SUCCEEDED(acc->accLocation(&l, &t, &w, &h, child)) && w > 0 && h > 0) {
                // Значок — квадрат сверху по центру, подпись — под ним
                const LONG cx = l + w / 2;
                it.icon = RECT{cx - iconPx / 2, t, cx + iconPx / 2, t + std::min<LONG>(h, iconPx + 4)};
                it.label = RECT{l, it.icon.bottom, l + w, t + h};
            }
        }
    }
    return out;
}

std::string Hit::describe() const {
    auto v = [](int x) { return x == kNoAnswer ? std::string("?") : std::to_string(x); };
    char buf[160];
    snprintf(buf, sizeof(buf), "icon %d by %s (msaa %s, place %s, hot %s, msaa vs view %d px)", index, by, v(msaa).c_str(), v(place).c_str(),
             v(hot).c_str(), msaaShift);
    return buf;
}

bool View::itemPosition(int index, POINT& client) {
    if (!folderView_ || index < 0) return false;
    PITEMID_CHILD pidl = nullptr;
    if (FAILED(folderView_->Item(index, &pidl)) || !pidl) return false;
    const HRESULT hr = folderView_->GetItemPosition(pidl, &client);
    CoTaskMemFree(pidl);
    return SUCCEEDED(hr);
}

namespace {
// Значок на экране, px: размер у вида Проводника — в точках 96 dpi (тот же, что в «Вид → Крупные значки»)
int iconPixels(int iconSize, HWND list) { return iconSize * (int)std::max<UINT>(96, GetDpiForWindow(list)) / 96; }
} // namespace

RECT View::placeRect(int index) {
    POINT at{};
    const ViewInfo vi = info();
    if (!wins_.list || !itemPosition(index, at) || vi.spacing.cx <= 0 || vi.spacing.cy <= 0) return RECT{};
    // [M] Замер на ПК пользователя (--desktop-probe): место у вида Проводника — левый верхний угол самой картинки
    // значка (на 3 px выше), клетка значка с подписью шириной в шаг сетки — по её центру. Прежде место считалось углом
    // клетки: щелчок по левой трети значка попадал в соседний значок слева или «в пустоту»
    const int icon = iconPixels(vi.iconSize, wins_.list);
    ClientToScreen(wins_.list, &at);
    const LONG left = at.x + icon / 2 - vi.spacing.cx / 2;
    return RECT{left, at.y, left + vi.spacing.cx, at.y + vi.spacing.cy};
}

Hit View::hitTest(POINT screen) {
    Hit h;
    if (!folderView_ || !wins_.list) return h;
    if (!IsWindowVisible(wins_.list)) { // значки скрыты («Показывать значки рабочего стола» выключено) — под щелчком фон
        h.by = "hidden icons";
        return h;
    }
    // MSAA самого списка значков (внутри — LVM_HITTEST, как у Проводника на правый щелчок). Не AccessibleObjectFromPoint:
    // тот заново ищет окно под точкой и попадал в окно поверх рабочего стола, появившееся после щелчка
    ComPtr<IAccessible> acc;
    if (SUCCEEDED(AccessibleObjectFromWindow(wins_.list, (DWORD)OBJID_CLIENT, IID_PPV_ARGS(&acc))) && acc) {
        VARIANT child{};
        if (SUCCEEDED(acc->accHitTest(screen.x, screen.y, &child))) {
            if (child.vt == VT_I4) h.msaa = child.lVal > 0 ? child.lVal - 1 : -1;
            // Значок отдельным объектом (так отвечает мост UI Automation → MSAA): чей он — по месту его середины
            if (child.vt == VT_DISPATCH && child.pdispVal) {
                ComPtr<IAccessible> obj;
                VARIANT self{};
                self.vt = VT_I4;
                self.lVal = CHILDID_SELF;
                long l = 0, t = 0, w = 0, hh = 0;
                if (SUCCEEDED(child.pdispVal->QueryInterface(IID_PPV_ARGS(&obj))) && SUCCEEDED(obj->accLocation(&l, &t, &w, &hh, self)) && w > 0)
                    h.msaa = hitTestByPosition(POINT{l + w / 2, t + std::min<long>(hh / 2, 24)});
            }
        }
        VariantClear(&child);
    }
    // «Горячий» значок — тот, что Проводник подсвечивает под курсором; только в журнал (не у всех списков он ведётся)
    DWORD_PTR hot = 0;
    if (SendMessageTimeoutW(wins_.list, LVM_GETHOTITEM, 0, 0, SMTO_ABORTIFHUNG, 100, &hot)) h.hot = (int)(INT_PTR)hot;
    // Сверка MSAA с видом Проводника по одному значку (найденному или первому): прямоугольник у MSAA и клетка по месту у
    // вида — одно место экрана. Разошлись (масштаб экрана, номера значков не те) или MSAA не знает, где значок, — ответ
    // MSAA не в счёт, значок ищется по местам у вида Проводника (перебор всех значков — десятки мс, только тогда)
    const int probe = h.msaa >= 0 ? h.msaa : 0;
    const RECT mr = itemRect(probe), pr = placeRect(probe);
    if (mr.right > mr.left && pr.right > pr.left)
        h.msaaShift = (int)std::max(std::abs((mr.left + mr.right) / 2 - (pr.left + pr.right) / 2), std::abs(mr.top - pr.top));
    const bool msaaSane = h.msaaShift >= 0 && h.msaaShift <= std::max<LONG>(8, (pr.right - pr.left) / 4);
    // [M] Второй ПК пользователя: правый щелчок по значку программы или папки открывал меню рабочего стола — «Свойства»
    // показывали весь рабочий стол
    if (msaaSane && h.msaa >= -1) {
        h.index = h.msaa;
        h.by = "msaa";
    } else {
        h.place = hitTestByPosition(screen);
        h.index = h.place;
        h.by = "place";
    }
    return h;
}

int View::hitTestByPosition(POINT screen) {
    if (!folderView_ || !wins_.list) return -1;
    POINT pt = screen;
    ScreenToClient(wins_.list, &pt);
    const ViewInfo vi = info();
    int count = 0;
    if (vi.spacing.cx <= 0 || vi.spacing.cy <= 0 || FAILED(folderView_->ItemCount(SVGIO_ALLVIEW, &count))) return -1;
    const int icon = iconPixels(vi.iconSize, wins_.list);
    // Клетка — по центру картинки значка (см. placeRect); клетки соседей, поставленных вручную, бывают внахлёст —
    // ближайший центр
    int best = -1;
    long bestDist = LONG_MAX;
    for (int i = 0; i < count && i < 4096; ++i) {
        POINT at{};
        if (!itemPosition(i, at)) continue;
        const long dx = pt.x - (at.x + icon / 2), dy = pt.y - (at.y + icon / 2);
        if (std::abs(dx) * 2 >= vi.spacing.cx || pt.y < at.y || pt.y >= at.y + vi.spacing.cy) continue;
        if (dx * dx + dy * dy < bestDist) {
            bestDist = dx * dx + dy * dy;
            best = i;
        }
    }
    return best;
}

std::vector<int> View::selection() {
    std::vector<int> out;
    int want = 0;
    if (!folderView_ || FAILED(folderView_->ItemCount(SVGIO_SELECTION, &want)) || want <= 0) return out;
    int i = -1;
    // GetSelectedItem: следующий выделенный после i (−1 — с начала)
    for (int guard = 0; guard < 100000 && (int)out.size() < want; ++guard) {
        int next = -1;
        if (folderView_->GetSelectedItem(i + 1, &next) != S_OK || next <= i) break;
        out.push_back(next);
        i = next;
    }
    if ((int)out.size() >= want) return out;
    // [M] Самопроверка: из двух выделенных GetSelectedItem нашёл один (ищет в порядке вида, не номеров) — тогда правый
    // щелчок по второму выделенному снимал выделение с остальных. Не все нашлись — по каждому значку
    out.clear();
    int count = 0;
    folderView_->ItemCount(SVGIO_ALLVIEW, &count);
    for (int k = 0; k < count && k < 100000 && (int)out.size() < want; ++k) {
        PITEMID_CHILD pidl = nullptr;
        if (FAILED(folderView_->Item(k, &pidl)) || !pidl) continue;
        DWORD state = 0;
        if (SUCCEEDED(folderView_->GetSelectionState(pidl, &state)) && (state & SVSI_SELECT)) out.push_back(k);
        CoTaskMemFree(pidl);
    }
    return out;
}

void View::select(int index, bool keepOthers) {
    if (!folderView_ || index < 0) return;
    folderView_->SelectItem(index, SVSI_SELECT | SVSI_FOCUSED | (keepOthers ? 0 : SVSI_DESELECTOTHERS));
}

void View::deselectAll() {
    if (view_) view_->SelectItem(nullptr, SVSI_DESELECTOTHERS);
}

bool View::rename(int index) {
    if (!folderView_ || index < 0) return false;
    LPITEMIDLIST pidl = nullptr;
    if (FAILED(folderView_->Item(index, reinterpret_cast<PITEMID_CHILD*>(&pidl))) || !pidl) return false;
    const bool ok = renamePidl(reinterpret_cast<PCUITEMID_CHILD>(pidl));
    CoTaskMemFree(pidl);
    return ok;
}

bool View::commitRename() {
    // Поле ввода имени — дочернее окно списка значков; Enter в нём сохраняет имя (как щелчок мимо в Windows и Finder)
    if (!wins_.list) return false;
    const HWND edit = FindWindowExW(wins_.list, nullptr, L"Edit", nullptr);
    if (!edit || !IsWindowVisible(edit)) return false;
    PostMessageW(edit, WM_KEYDOWN, VK_RETURN, 0x001C0001);
    PostMessageW(edit, WM_KEYUP, VK_RETURN, 0xC01C0001);
    return true;
}

bool View::renaming() {
    const HWND edit = wins_.list ? FindWindowExW(wins_.list, nullptr, L"Edit", nullptr) : nullptr;
    return edit && IsWindowVisible(edit);
}

namespace {
// Ждать, крутя очередь сообщений (поле имени Проводник открывает не сразу; в самопроверке список — в этом же потоке)
bool waitFor(DWORD ms, const std::function<bool()>& done) {
    const ULONGLONG end = GetTickCount64() + ms;
    while (!done()) {
        const ULONGLONG now = GetTickCount64();
        if (now >= end) return false;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, (DWORD)std::min<ULONGLONG>(end - now, 20), QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) {
                PostQuitMessage((int)m.wParam);
                return false;
            }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    return true;
}
} // namespace

bool View::renameSelection() {
    if (!view_ || !folderView_) return false;
    // Пункт «Переименовать» меню Windows этого выделения — та же команда, что F2 и «Переименовать» у самого Проводника:
    // он и раздаёт введённое имя всем выделенным с номерами. Выделение и фокус не трогаем (SelectItem с SVSI_FOCUSED
    // оставлял выделенным один значок); по имени без меню команда не выполняется (E_NOTIMPL) — только по номеру пункта
    ComPtr<IContextMenu> cm;
    if (FAILED(view_->GetItemObject(SVGIO_SELECTION, IID_PPV_ARGS(&cm))) || !cm) return false;
    // Меню должно знать свой вид, как когда его показывает сам Проводник: команда «Переименовать» уходит виду
    ComPtr<IObjectWithSite> site;
    if (SUCCEEDED(cm.As(&site))) site->SetSite(view_.Get());
    HMENU menu = CreatePopupMenu();
    const ULONGLONG t0 = GetTickCount64();
    cm->QueryContextMenu(menu, 0, 1, 0x7FFF, CMF_NORMAL | CMF_CANRENAME);
    UINT id = 0;
    for (int i = 0, n = GetMenuItemCount(menu); i < n && !id; ++i) {
        const UINT cmd = GetMenuItemID(menu, i);
        wchar_t verb[64]{};
        if (cmd != (UINT)-1 && cmd >= 1 && SUCCEEDED(cm->GetCommandString(cmd - 1, GCS_VERBW, nullptr, reinterpret_cast<LPSTR>(verb), 63)) &&
            _wcsicmp(verb, L"rename") == 0)
            id = cmd;
    }
    HRESULT hr = E_FAIL;
    if (id) {
        CMINVOKECOMMANDINFOEX ici{sizeof(ici)};
        ici.fMask = CMIC_MASK_UNICODE;
        ici.hwnd = wins_.top;
        ici.lpVerb = MAKEINTRESOURCEA(id - 1);
        ici.lpVerbW = MAKEINTRESOURCEW(id - 1);
        ici.nShow = SW_SHOWNORMAL;
        hr = cm->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&ici));
    }
    DestroyMenu(menu);
    if (site) site->SetSite(nullptr);
    if (SUCCEEDED(hr) && waitFor(1000, [this] { return renaming(); })) return true;
    TLOG("desktop: rename of %d selected item(s) did not start (item %u, 0x%08lx, %llu ms)", (int)selection().size(), id, (unsigned long)hr,
         GetTickCount64() - t0);
    return false;
}

bool View::attachTo(IShellView* v) {
    view_ = v;
    folderView_.Reset();
    if (!view_ || FAILED(view_.As(&folderView_))) return false;
    HWND hv = nullptr;
    view_->GetWindow(&hv);
    wins_.view = hv;
    wins_.list = hv ? FindWindowExW(hv, nullptr, L"SysListView32", nullptr) : nullptr;
    wins_.top = hv ? GetAncestor(hv, GA_ROOT) : nullptr;
    return wins_.list != nullptr;
}

RECT View::itemRect(int index) {
    RECT r{};
    ComPtr<IAccessible> acc;
    if (!wins_.list || index < 0 || FAILED(AccessibleObjectFromWindow(wins_.list, (DWORD)OBJID_CLIENT, IID_PPV_ARGS(&acc)))) return r;
    VARIANT child{};
    child.vt = VT_I4;
    child.lVal = index + 1; // MSAA: дочерний элемент i + 1 — значок i
    long l = 0, t = 0, w = 0, h = 0;
    if (SUCCEEDED(acc->accLocation(&l, &t, &w, &h, child)) && w > 0 && h > 0) r = RECT{l, t, l + w, t + h};
    return r;
}

bool View::renamePidl(PCUITEMID_CHILD pidl) {
    if (!view_ || !pidl) return false;
    return SUCCEEDED(view_->SelectItem(pidl, SVSI_EDIT | SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_ENSUREVISIBLE | SVSI_FOCUSED));
}

bool View::positionPidl(PCUITEMID_CHILD pidl, POINT screen) {
    if (!folderView_ || !wins_.list || !pidl) return false;
    POINT pt = screen;
    ScreenToClient(wins_.list, &pt);
    PCUITEMID_CHILD arr[1] = {pidl};
    return SUCCEEDED(folderView_->SelectAndPositionItems(1, arr, &pt, SVSI_POSITIONITEM | SVSI_SELECT | SVSI_DESELECTOTHERS));
}

void View::selectPidls(const std::vector<PITEMID_CHILD>& pidls) {
    if (!view_) return;
    bool first = true;
    for (PITEMID_CHILD p : pidls) {
        if (!p) continue;
        view_->SelectItem(p, SVSI_SELECT | SVSI_ENSUREVISIBLE | (first ? SVSI_DESELECTOTHERS | SVSI_FOCUSED : 0));
        first = false;
    }
}

PITEMID_CHILD View::pidlOf(const std::wstring& path) {
    if (!folderView_) return nullptr;
    ComPtr<IShellFolder> folder;
    if (FAILED(folderView_->GetFolder(IID_PPV_ARGS(&folder)))) return nullptr;
    // Рабочий стол объединяет «Рабочий стол» пользователя и общий — разбираем имя относительно него
    const size_t s = path.find_last_of(L"\\/");
    std::wstring name = s == std::wstring::npos ? path : path.substr(s + 1);
    LPITEMIDLIST pidl = nullptr;
    if (FAILED(folder->ParseDisplayName(wins_.list, nullptr, name.data(), nullptr, &pidl, nullptr))) return nullptr;
    // Не в представлении (ещё не дошло уведомление) — Проводник не найдёт его по этому ключу
    return reinterpret_cast<PITEMID_CHILD>(pidl);
}

Item View::item(int index) {
    Item it;
    it.index = index;
    ComPtr<IShellItem> si = shellItem(index);
    if (!si) return it;
    PWSTR s = nullptr;
    if (SUCCEEDED(si->GetDisplayName(SIGDN_NORMALDISPLAY, &s))) it.name = takeString(s);
    if (SUCCEEDED(si->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &s))) it.parsing = takeString(s);
    SFGAOF attr = 0;
    si->GetAttributes(SFGAO_FOLDER | SFGAO_FILESYSTEM | SFGAO_LINK | SFGAO_STREAM | SFGAO_CANRENAME, &attr);
    it.folder = (attr & SFGAO_FOLDER) && !(attr & SFGAO_STREAM);
    it.fileSystem = (attr & SFGAO_FILESYSTEM) != 0;
    it.link = (attr & SFGAO_LINK) != 0;
    it.canRename = (attr & SFGAO_CANRENAME) != 0;
    if (it.fileSystem && SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &s))) it.path = takeString(s);
    it.selected = true;
    return it;
}

bool View::positionItem(const std::wstring& path, POINT screen) {
    if (!folderView_ || !wins_.list) return false;
    for (const Item& it : items())
        if (_wcsicmp(it.path.c_str(), path.c_str()) == 0) {
            LPITEMIDLIST pidl = nullptr;
            if (FAILED(folderView_->Item(it.index, reinterpret_cast<PITEMID_CHILD*>(&pidl))) || !pidl) return false;
            POINT pt = screen;
            ScreenToClient(wins_.list, &pt);
            PCUITEMID_CHILD arr[1] = {reinterpret_cast<PCUITEMID_CHILD>(pidl)};
            const HRESULT hr = folderView_->SelectAndPositionItems(1, arr, &pt, SVSI_POSITIONITEM);
            CoTaskMemFree(pidl);
            return SUCCEEDED(hr);
        }
    return false;
}

ComPtr<IShellItem> View::shellItem(int index) {
    ComPtr<IShellItem> si;
    if (folderView_) folderView_->GetItem(index, IID_PPV_ARGS(&si));
    return si;
}

ComPtr<IShellItemArray> View::shellItems(const std::vector<int>& indexes) {
    std::vector<LPITEMIDLIST> abs;
    for (int i : indexes) {
        ComPtr<IShellItem> si = shellItem(i);
        LPITEMIDLIST pidl = nullptr;
        if (si && SUCCEEDED(SHGetIDListFromObject(si.Get(), &pidl))) abs.push_back(pidl);
    }
    ComPtr<IShellItemArray> arr;
    if (!abs.empty())
        SHCreateShellItemArrayFromIDLists((UINT)abs.size(), const_cast<PCIDLIST_ABSOLUTE_ARRAY>(abs.data()), &arr);
    for (LPITEMIDLIST p : abs) CoTaskMemFree(p);
    return arr;
}

ViewInfo View::info() {
    ViewInfo vi;
    if (!folderView_) return vi;
    FOLDERVIEWMODE mode = FVM_ICON;
    int size = 0;
    if (SUCCEEDED(folderView_->GetViewModeAndIconSize(&mode, &size)) && size > 0) vi.iconSize = size;
    POINT sp{};
    if (SUCCEEDED(folderView_->GetSpacing(&sp))) vi.spacing = SIZE{sp.x, sp.y};
    DWORD flags = 0;
    if (SUCCEEDED(folderView_->GetCurrentFolderFlags(&flags))) {
        vi.autoArrange = (flags & FWF_AUTOARRANGE) != 0;
        vi.snapToGrid = (flags & FWF_SNAPTOGRID) != 0;
        vi.iconsHidden = (flags & FWF_NOICONS) != 0;
    }
    int count = 0;
    if (SUCCEEDED(folderView_->GetSortColumnCount(&count)) && count > 0) {
        SORTCOLUMN col{};
        if (SUCCEEDED(folderView_->GetSortColumns(&col, 1)))
            for (const SortProp& sp2 : kSortProps)
                if (IsEqualPropertyKey(col.propkey, sp2.prop)) {
                    vi.sort = sp2.key;
                    vi.sortDescending = col.direction == SORT_DESCENDING;
                }
    }
    return vi;
}

void View::folderFlags(DWORD mask, DWORD flags) {
    if (folderView_) folderView_->SetCurrentFolderFlags(mask, flags);
}

void View::setSort(SortKey key, bool keepArranged) {
    if (!folderView_) return;
    if (key == SortKey::None) {
        setAutoArrange(false); // «не выбрано» — значки где положили
        return;
    }
    for (const SortProp& sp : kSortProps)
        if (sp.key == key) {
            // По датам и размеру — сначала новые и большие (как Finder); по имени и типу — по алфавиту
            const bool desc = key == SortKey::DateOpened || key == SortKey::DateModified || key == SortKey::DateCreated || key == SortKey::Size;
            SORTCOLUMN col{sp.prop, desc ? SORT_DESCENDING : SORT_ASCENDING};
            folderView_->SetSortColumns(&col, 1);
        }
    if (keepArranged) setAutoArrange(true);
}

void View::setAutoArrange(bool on) { folderFlags(FWF_AUTOARRANGE, on ? FWF_AUTOARRANGE : 0); }
void View::setSnapToGrid(bool on) { folderFlags(FWF_SNAPTOGRID, on ? FWF_SNAPTOGRID : 0); }

void View::cleanUp() {
    // «Очистить» Finder: значки встают в ближайшие ячейки сетки один раз; привязка к сетке — как была
    const bool wasSnap = info().snapToGrid;
    setSnapToGrid(true);
    if (!wasSnap) setSnapToGrid(false);
}

void View::setIconSize(int px) {
    if (folderView_) folderView_->SetViewModeAndIconSize(FVM_ICON, std::clamp(px, 16, 256));
}

void View::setIconsHidden(bool hidden) { folderFlags(FWF_NOICONS, hidden ? FWF_NOICONS : 0); }

void View::refresh() {
    if (view_) view_->Refresh();
}

ComPtr<IContextMenu> View::contextMenu(const std::vector<int>& indexes) {
    ComPtr<IContextMenu> cm;
    if (!view_ || !folderView_) return cm;
    if (indexes.empty()) {
        view_->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&cm));
        return cm;
    }
    ComPtr<IShellFolder> folder;
    if (FAILED(folderView_->GetFolder(IID_PPV_ARGS(&folder)))) return cm;
    std::vector<LPITEMIDLIST> pidls;
    for (int i : indexes) {
        LPITEMIDLIST p = nullptr;
        if (SUCCEEDED(folderView_->Item(i, reinterpret_cast<PITEMID_CHILD*>(&p))) && p) pidls.push_back(p);
    }
    if (!pidls.empty())
        folder->GetUIObjectOf(wins_.list, (UINT)pidls.size(), const_cast<PCUITEMID_CHILD_ARRAY>(pidls.data()), IID_IContextMenu, nullptr,
                              reinterpret_cast<void**>(cm.GetAddressOf()));
    for (LPITEMIDLIST p : pidls) CoTaskMemFree(p);
    return cm;
}

// ───────────────────────────── прочее ─────────────────────────────

std::wstring desktopPath() {
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &p))) return takeString(p);
    return L"";
}

std::wstring sortKeyTitle(SortKey k) {
    switch (k) {
    case SortKey::Name: return L"по имени";
    case SortKey::Kind: return L"по типу";
    case SortKey::DateOpened: return L"по дате последнего открытия";
    case SortKey::DateAdded: return L"по дате добавления";
    case SortKey::DateModified: return L"по дате изменения";
    case SortKey::DateCreated: return L"по дате создания";
    case SortKey::Size: return L"по размеру";
    default: return L"не выбрано";
    }
}

// ───────────────────────────── проверка ─────────────────────────────

namespace {

void dumpMenu(FILE* f, IContextMenu* cm, HMENU menu, int depth) {
    ComPtr<IContextMenu3> cm3;
    cm->QueryInterface(IID_PPV_ARGS(&cm3));
    const int n = GetMenuItemCount(menu);
    for (int i = 0; i < n; ++i) {
        wchar_t text[512]{};
        MENUITEMINFOW mi{sizeof(mi)};
        mi.fMask = MIIM_FTYPE | MIIM_ID | MIIM_STRING | MIIM_SUBMENU | MIIM_STATE | MIIM_BITMAP;
        mi.dwTypeData = text;
        mi.cch = 511;
        if (!GetMenuItemInfoW(menu, i, TRUE, &mi)) continue;
        wchar_t verb[256]{};
        if (!mi.hSubMenu && mi.wID >= 1 && !(mi.fType & MFT_SEPARATOR))
            cm->GetCommandString(mi.wID - 1, GCS_VERBW, nullptr, reinterpret_cast<LPSTR>(verb), 255);
        fwprintf(f, L"%*s%s%s [id %u%s%s%s] verb='%s'\n", depth * 2, L"", (mi.fType & MFT_SEPARATOR) ? L"────" : text,
                 mi.hSubMenu ? L" ›" : L"", mi.wID, (mi.fType & MFT_OWNERDRAW) ? L" ownerdraw" : L"", (mi.fState & MFS_DISABLED) ? L" disabled" : L"",
                 mi.hbmpItem ? L" bmp" : L"", verb);
        if (mi.hSubMenu && depth < 3) {
            LRESULT res = 0;
            if (cm3) cm3->HandleMenuMsg2(WM_INITMENUPOPUP, (WPARAM)mi.hSubMenu, MAKELPARAM(i, FALSE), &res);
            dumpMenu(f, cm, mi.hSubMenu, depth + 1);
        }
    }
}

} // namespace

int runProbe(const std::wstring& outPath) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    FILE* f = nullptr;
    _wfopen_s(&f, outPath.c_str(), L"w, ccs=UTF-8");
    if (!f) return 1;
    const Windows w = findWindows();
    fwprintf(f, L"windows: top=%p view=%p list=%p\n", (void*)w.top, (void*)w.view, (void*)w.list);
    if (w.list) {
        RECT rc{};
        GetWindowRect(w.list, &rc);
        fwprintf(f, L"list rect: %ld,%ld - %ld,%ld visible=%d\n", rc.left, rc.top, rc.right, rc.bottom, IsWindowVisible(w.list));
        DWORD_PTR hot = 0, spacing = 0;
        SendMessageTimeoutW(w.list, LVM_GETHOTITEM, 0, 0, SMTO_ABORTIFHUNG, 200, &hot);
        SendMessageTimeoutW(w.list, LVM_GETITEMSPACING, FALSE, 0, SMTO_ABORTIFHUNG, 200, &spacing);
        fwprintf(f, L"hot item=%d, LVM spacing=%d x %d\n", (int)hot, (int)LOWORD(spacing), (int)HIWORD(spacing));
        fwprintf(f, L"%S\n", describeWindows(w).c_str());
    }
    {
    View v; // в своём блоке: прокси Проводника отпускаем до CoUninitialize
    const bool ok = v.attach();
    fwprintf(f, L"attach: %d\n", ok);
    if (ok) {
        const ViewInfo vi = v.info();
        fwprintf(f, L"icon %d px, spacing %ld x %ld, autoArrange=%d snap=%d hidden=%d sort=%s desc=%d\n", vi.iconSize, vi.spacing.cx,
                 vi.spacing.cy, vi.autoArrange, vi.snapToGrid, vi.iconsHidden, sortKeyTitle(vi.sort).c_str(), vi.sortDescending);
        const auto sel = v.selection();
        fwprintf(f, L"selection: %zu\n", sel.size());
        for (const Item& it : v.items())
            fwprintf(f, L"  #%d '%s' folder=%d fs=%d link=%d sel=%d icon=%ld,%ld-%ld,%ld label=%ld,%ld-%ld,%ld path='%s' parsing='%s'\n", it.index,
                     it.name.c_str(), it.folder, it.fileSystem, it.link, it.selected, it.icon.left, it.icon.top, it.icon.right, it.icon.bottom,
                     it.label.left, it.label.top, it.label.right, it.label.bottom, it.path.c_str(), it.parsing.c_str());
        // Что под точкой — всеми способами, у середины значка и у его краёв: место значка у вида Проводника против
        // прямоугольника MSAA, ответ MSAA, по местам, «горячий» значок списка
        fwprintf(f, L"\n== hit tests (spacing %ld x %ld)\n", vi.spacing.cx, vi.spacing.cy);
        int shown = 0;
        const bool hover = GetEnvironmentVariableW(L"TAHOE_PROBE_HOVER",nullptr,0) != 0; // и что подсветит сам список (движение мыши ему одному)
        for (const Item& it : v.items()) {
            const RECT r = v.itemRect(it.index);
            if (r.right <= r.left) continue;
            POINT c{(r.left + r.right) / 2, (r.top + it.icon.bottom) / 2};
            if (!MonitorFromPoint(c, MONITOR_DEFAULTTONULL) || ++shown > 12) continue;
            POINT at{};
            v.itemPosition(it.index, at);
            const RECT pr = v.placeRect(it.index);
            fwprintf(f, L"  #%d msaa rect %ld,%ld-%ld,%ld; view position %ld,%ld (place %ld,%ld-%ld,%ld)\n", it.index, r.left, r.top, r.right,
                     r.bottom, at.x, at.y, pr.left, pr.top, pr.right, pr.bottom);
            const POINT probes[] = {c, {r.left + 2, c.y}, {r.right - 3, c.y}, {c.x, r.top + 2}, {c.x, r.bottom - 3}, {c.x, r.bottom + 4}};
            for (POINT p : probes) {
                const ULONGLONG t0 = GetTickCount64();
                const Hit h = v.hitTest(p);
                const ULONGLONG took = GetTickCount64() - t0;
                int hot = -9;
                if (hover) {
                    POINT cp = p;
                    ScreenToClient(w.list, &cp);
                    DWORD_PTR res = 0;
                    SendMessageTimeoutW(w.list, WM_MOUSEMOVE, 0, MAKELPARAM(cp.x, cp.y), SMTO_ABORTIFHUNG, 200, &res);
                    if (SendMessageTimeoutW(w.list, LVM_GETHOTITEM, 0, 0, SMTO_ABORTIFHUNG, 200, &res)) hot = (int)(INT_PTR)res;
                }
                fwprintf(f, L"    at %ld,%ld: %S in %llu ms; by place alone %d; hover → hot %d\n", p.x, p.y, h.describe().c_str(), took,
                         v.hitTestByPosition(p), hot);
            }
        }
        // Меню Windows фона рабочего стола и первого значка — какие пункты и команды (verb) доступны
        for (int which = 0; which < 2; ++which) {
            std::vector<int> idx;
            if (which == 1) {
                if (v.items().empty()) break;
                idx.push_back(0);
            }
            ComPtr<IContextMenu> cm = v.contextMenu(idx);
            fwprintf(f, L"\n== native menu (%s): %s\n", which ? L"item 0" : L"background", cm ? L"ok" : L"none");
            if (!cm) continue;
            HMENU m = CreatePopupMenu();
            const ULONGLONG t0 = GetTickCount64();
            const HRESULT hr = cm->QueryContextMenu(m, 0, 1, 0x7FFF, CMF_NORMAL);
            fwprintf(f, L"QueryContextMenu hr=0x%08lx in %llu ms\n", (unsigned long)hr, GetTickCount64() - t0);
            if (GetMenuItemCount(m) > 0) dumpMenu(f, cm.Get(), m, 1); // пункты бывают и при ошибке одного расширения
            DestroyMenu(m);
        }
    }
    }
    fclose(f);
    CoUninitialize();
    return 0;
}

} // namespace tahoe::desk
