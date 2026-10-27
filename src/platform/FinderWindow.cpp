#include "platform/FinderWindow.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "platform/StaThread.h"

#include <exdisp.h>

namespace tahoe::finder {

namespace {

StaThread& thread() {
    static StaThread t("finder");
    t.start();
    return t;
}

// Представление рабочего стола в потоке «finder» (свои объекты COM; не освобождаем при выходе — COM потока уже закрыт)
desk::View& desktopView() {
    static auto* v = new desk::View;
    return *v;
}

std::wstring take(PWSTR s) {
    std::wstring r = s ? s : L"";
    CoTaskMemFree(s);
    return r;
}

// Браузер окна Проводника hwnd. С вкладками (Windows 11) у окна несколько браузеров — нужен активной вкладки: её окно
// ShellTabWindowClass — первое среди вкладок (выше остальных)
ComPtr<IShellBrowser> browserOf(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return nullptr;
    ComPtr<IShellWindows> windows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&windows)))) return nullptr;
    const HWND activeTab = FindWindowExW(hwnd, nullptr, L"ShellTabWindowClass", nullptr);
    long n = 0;
    windows->get_Count(&n);
    ComPtr<IShellBrowser> first;
    for (long i = 0; i < n; ++i) {
        VARIANT v{};
        v.vt = VT_I4;
        v.lVal = i;
        ComPtr<IDispatch> disp;
        if (FAILED(windows->Item(v, &disp)) || !disp) continue;
        ComPtr<IWebBrowserApp> app;
        SHANDLE_PTR h = 0;
        if (FAILED(disp.As(&app)) || FAILED(app->get_HWND(&h)) || (HWND)h != hwnd) continue;
        ComPtr<IServiceProvider> sp;
        ComPtr<IShellBrowser> browser;
        if (FAILED(disp.As(&sp)) || FAILED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) || !browser) continue;
        HWND tab = nullptr;
        if (!activeTab || (SUCCEEDED(browser->GetWindow(&tab)) && tab == activeTab)) return browser;
        if (!first) first = browser;
    }
    return first;
}

ComPtr<IFolderView2> viewOf(IShellBrowser* browser) {
    ComPtr<IShellView> view;
    ComPtr<IFolderView2> fv;
    if (browser && SUCCEEDED(browser->QueryActiveShellView(&view)) && view) view.As(&fv);
    return fv;
}

struct SortColumn {
    desk::SortKey key;
    const PROPERTYKEY* pkey;
    int direction; // [M] Finder: имена — по алфавиту, даты и размер — сначала новые и большие
};
const SortColumn kSort[] = {
    {desk::SortKey::Name, &PKEY_ItemNameDisplay, SORT_ASCENDING},
    {desk::SortKey::Kind, &PKEY_ItemTypeText, SORT_ASCENDING},
    {desk::SortKey::DateOpened, &PKEY_DateAccessed, SORT_DESCENDING},
    {desk::SortKey::DateModified, &PKEY_DateModified, SORT_DESCENDING},
    {desk::SortKey::DateCreated, &PKEY_DateCreated, SORT_DESCENDING},
    {desk::SortKey::Size, &PKEY_Size, SORT_DESCENDING},
};

State readState(HWND hwnd) {
    State st;
    if (!hwnd) {
        // Рабочий стол: выделенные значки и сортировка — через представление рабочего стола
        desk::View& desktop = desktopView();
        st.desktop = true;
        st.folderPath = st.folder = desk::desktopPath();
        st.view = ViewMode::Icons;
        if (!desktop.attach()) return st;
        st.ok = true;
        st.sort = desktop.info().sort;
        const std::vector<int> sel = desktop.selection();
        for (int i : sel) {
            const desk::Item it = desktop.item(i);
            st.selection.push_back(it.parsing);
            if (!it.path.empty()) st.selectionPaths.push_back(it.path);
            if (sel.size() == 1) {
                st.selectionFolder = it.folder;
                st.selectionLink = it.link;
            }
        }
        return st;
    }
    ComPtr<IShellBrowser> browser = browserOf(hwnd);
    ComPtr<IFolderView2> fv = viewOf(browser.Get());
    if (!fv) return st;
    st.ok = true;
    ComPtr<IShellItem> folder;
    if (SUCCEEDED(fv->GetFolder(IID_PPV_ARGS(&folder))) && folder) {
        PWSTR s = nullptr;
        if (SUCCEEDED(folder->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &s))) st.folder = take(s);
        if (SUCCEEDED(folder->GetDisplayName(SIGDN_FILESYSPATH, &s))) st.folderPath = take(s);
    }
    ComPtr<IShellItemArray> sel;
    if (SUCCEEDED(fv->GetSelection(FALSE, &sel)) && sel) {
        DWORD n = 0;
        sel->GetCount(&n);
        for (DWORD i = 0; i < n && i < 1000; ++i) {
            ComPtr<IShellItem> it;
            if (FAILED(sel->GetItemAt(i, &it))) continue;
            PWSTR s = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &s))) st.selection.push_back(take(s));
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &s))) st.selectionPaths.push_back(take(s));
            if (n == 1) {
                SFGAOF attr = 0;
                it->GetAttributes(SFGAO_FOLDER | SFGAO_STREAM | SFGAO_LINK, &attr);
                st.selectionFolder = (attr & SFGAO_FOLDER) && !(attr & SFGAO_STREAM);
                st.selectionLink = (attr & SFGAO_LINK) != 0;
            }
        }
    }
    FOLDERVIEWMODE mode = FVM_AUTO;
    int size = 0;
    if (SUCCEEDED(fv->GetViewModeAndIconSize(&mode, &size))) {
        switch (mode) {
        case FVM_DETAILS: st.view = ViewMode::List; break;
        case FVM_LIST: st.view = ViewMode::Columns; break;
        case FVM_ICON: case FVM_THUMBNAIL: case FVM_THUMBSTRIP: st.view = size >= 192 ? ViewMode::Gallery : ViewMode::Icons; break;
        default: st.view = ViewMode::Unknown; break;
        }
    }
    SORTCOLUMN col{};
    if (SUCCEEDED(fv->GetSortColumns(&col, 1)))
        for (const SortColumn& s : kSort)
            if (IsEqualPropertyKey(col.propkey, *s.pkey)) st.sort = s.key;
    return st;
}

} // namespace

void post(std::function<void()> task) { thread().post(std::move(task)); }

void state(HWND hwnd, std::function<void(State)> done) {
    post([hwnd, done] { done(readState(hwnd)); });
}

void navigate(HWND hwnd, const std::wstring& parsing) {
    post([hwnd, parsing] {
        ComPtr<IShellBrowser> browser = browserOf(hwnd);
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (browser && SUCCEEDED(SHParseDisplayName(parsing.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
            // [M] «Переход» у Finder открывает папку в переднем окне, а не в новом
            const HRESULT hr = browser->BrowseObject(pidl, SBSP_SAMEBROWSER | SBSP_ABSOLUTE);
            CoTaskMemFree(pidl);
            if (SUCCEEDED(hr)) return;
        }
        openShellPath(parsing); // рабочий стол или окно не нашли — новое окно
    });
}

void setView(HWND hwnd, ViewMode mode) {
    post([hwnd, mode] {
        ComPtr<IFolderView2> fv = viewOf(browserOf(hwnd).Get());
        if (!fv) return;
        switch (mode) {
        case ViewMode::Icons: fv->SetViewModeAndIconSize(FVM_ICON, 96); break;
        case ViewMode::List: fv->SetViewModeAndIconSize(FVM_DETAILS, 16); break;
        case ViewMode::Columns: fv->SetViewModeAndIconSize(FVM_LIST, 16); break;
        case ViewMode::Gallery: fv->SetViewModeAndIconSize(FVM_ICON, 256); break;
        default: break;
        }
    });
}

void setSort(HWND hwnd, desk::SortKey key) {
    post([hwnd, key] {
        if (!hwnd) {
            if (desktopView().attach()) desktopView().setSort(key, true);
            return;
        }
        ComPtr<IFolderView2> fv = viewOf(browserOf(hwnd).Get());
        if (!fv) return;
        for (const SortColumn& s : kSort)
            if (s.key == key) {
                SORTCOLUMN col{*s.pkey, (SORTDIRECTION)s.direction};
                fv->SetSortColumns(&col, 1);
            }
    });
}

void stop() { thread().stop(); }

} // namespace tahoe::finder
