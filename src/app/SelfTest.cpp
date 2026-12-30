// Самопроверка TahoeShell: сценарии «как от мыши и клавиатуры», но без настоящего курсора.
// На каждом шаге — снимки (Dock, строка меню, открытое меню) и проверки в selftest.log.
// Запуск: TahoeShell.exe --child --config <…> --shaders <…> --self-test <папка>

#include "app/App.h"
#include "app/ForeignWindow.h"
#include "app/ScreenProbe.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/Lang.h"
#include "core/Stats.h"
#include "ui/MenuActions.h"
#include "platform/AppleIcons.h"
#include "platform/InputHooks.h"
#include "platform/InputLanguage.h"
#include <wincrypt.h>
#include "platform/MacIcons.h"
#include "platform/AppStoreIcons.h"
#include "platform/Zip.h"
#include "platform/ShellOps.h"
#include "render/Snapshot.h"
#include "render/SettingsIcon.h"
#include "platform/AppIdentity.h"
#include "platform/SteamClient.h"
#include "platform/JumpLists.h"
#include "platform/Launcher.h"

#include <propvarutil.h>
#include <psapi.h>
#include <array>
#include <filesystem>
#include <fstream>
#include <thread>

namespace tahoe {

namespace prefs {
std::string pageForUri(const std::wstring& uri); // settings/PrefsApp.cpp
}

namespace {
constexpr UINT_PTR kTimerSelfTest = 4;
// Цвета тестового окна (рамка и середина): самопроверка перекрашивает его — так видно, замечает ли стекло Dock перемены
// под собой
COLORREF g_testWindowColor = RGB(70, 130, 220), g_testWindowInner = RGB(250, 250, 250);
ScreenProbe g_testProbe; // запись экрана по кадрам композитора (сворачивание без предупреждения)
ForeignWindow g_foreign; // окно «другой программы» — в своём потоке

std::string readAll(const std::wstring& path) {
    std::string s;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return s;
    char buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) s.append(buf, n);
    fclose(f);
    return s;
}

void writeAll(const std::wstring& path, const std::string& data) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return;
    fwrite(data.data(), 1, data.size(), f);
    fclose(f);
}

// Архив глазами Windows: её «Сжатая ZIP-папка» находит в нём файл и копирует наружу — независимая проверка имён и
// сжатия. Объект создаётся напрямую, так что работает, даже если ZIP-файлы открывает другая программа
bool explorerUnzip(const std::wstring& zip, const std::wstring& name, const std::wstring& destDir) {
    static const CLSID kCompressedFolder = {0xE88DCCE0, 0xB7B3, 0x11d1, {0xA9, 0xF0, 0x00, 0xAA, 0x00, 0x60, 0xFA, 0x31}};
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHParseDisplayName(zip.c_str(), nullptr, &pidl, 0, nullptr))) return false;
    bool ok = false;
    ComPtr<IPersistFolder> pf;
    ComPtr<IShellFolder> sf;
    PIDLIST_RELATIVE child = nullptr;
    if (SUCCEEDED(CoCreateInstance(kCompressedFolder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pf))) && SUCCEEDED(pf->Initialize(pidl)) &&
        SUCCEEDED(pf.As(&sf)) && SUCCEEDED(sf->ParseDisplayName(nullptr, nullptr, const_cast<LPWSTR>(name.c_str()), nullptr, &child, nullptr))) {
        ComPtr<IShellItem> src, dst;
        ComPtr<IFileOperation> op;
        CreateDirectoryW(destDir.c_str(), nullptr);
        if (SUCCEEDED(SHCreateItemWithParent(pidl, sf.Get(), (PCUITEMID_CHILD)child, IID_PPV_ARGS(&src))) &&
            SUCCEEDED(SHCreateItemFromParsingName(destDir.c_str(), nullptr, IID_PPV_ARGS(&dst))) &&
            SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) {
            op->SetOperationFlags(FOF_NO_UI);
            BOOL aborted = FALSE;
            ok = SUCCEEDED(op->CopyItem(src.Get(), dst.Get(), nullptr, nullptr)) && SUCCEEDED(op->PerformOperations()) &&
                 SUCCEEDED(op->GetAnyOperationsAborted(&aborted)) && !aborted;
        }
        CoTaskMemFree(child);
    }
    CoTaskMemFree(pidl);
    return ok;
}
// Тестовое окно самопроверки (TahoeShell.TestWindow): рамка g_testWindowColor, середина g_testWindowInner. Класс — сразу при
// запуске самопроверки: им пользуются разные разделы (--only запускает любой из них отдельно)
LRESULT CALLBACK testWindowProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        // Через картинку в памяти и одним BitBlt: иначе захват окна может взять кадр между заливками
        // (рамка уже залита, середина — ещё нет), и проверки стекла увидят «перемену», которой не было
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, std::max(1L, rc.right), std::max(1L, rc.bottom));
        HGDIOBJ old = SelectObject(mem, bmp);
        HBRUSH b = CreateSolidBrush(g_testWindowColor);
        FillRect(mem, &rc, b);
        DeleteObject(b);
        RECT inner = rc;
        InflateRect(&inner, -40, -40);
        b = CreateSolidBrush(g_testWindowInner);
        FillRect(mem, &inner, b);
        DeleteObject(b);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_ERASEBKGND) return 1; // всё закрашивает WM_PAINT
    return DefWindowProcW(h, m, w, l);
}

void registerTestWindowClass() {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = testWindowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"TahoeShell.TestWindow";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
}

// Что под точкой на настоящем рабочем столе — только чтение (выделение и значки не трогаем). У значков на экране —
// середина, левый и правый край: ответ hitTest и одних мест у вида Проводника против прямоугольника MSAA
struct DesktopHitResult {
    std::atomic<bool> done{false};
    int icons = 0, points = 0, hitOk = 0, placeOk = 0, oldPlaceOk = 0;
    std::string windows, firstMiss;
};
void desktopHitCheck(std::shared_ptr<DesktopHitResult> r) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    {
        desk::View v;
        if (v.attach()) {
            r->windows = desk::describeWindows(v.windows());
            const desk::ViewInfo vi = v.info();
            for (const desk::Item& it : v.items()) {
                const RECT mr = v.itemRect(it.index);
                if (mr.right <= mr.left || r->icons >= 8) continue;
                const POINT c{(mr.left + mr.right) / 2, (mr.top + it.icon.bottom) / 2};
                if (!MonitorFromPoint(c, MONITOR_DEFAULTTONULL)) continue;
                ++r->icons;
                POINT pos{};
                v.itemPosition(it.index, pos);
                ClientToScreen(v.windows().list, &pos);
                for (POINT p : {c, POINT{mr.left + 2, c.y}, POINT{mr.right - 3, c.y}}) {
                    ++r->points;
                    const desk::Hit h = v.hitTest(p);
                    const int place = v.hitTestByPosition(p);
                    if (h.index == it.index) ++r->hitOk;
                    else if (r->firstMiss.empty()) r->firstMiss = "#" + std::to_string(it.index) + ": " + h.describe();
                    if (place == it.index) ++r->placeOk;
                    // Прежнее правило: место у вида — угол клетки (на деле — угол картинки значка)
                    if (p.x >= pos.x && p.x < pos.x + vi.spacing.cx && p.y >= pos.y && p.y < pos.y + vi.spacing.cy) ++r->oldPlaceOk;
                }
            }
        }
    }
    CoUninitialize();
    r->done = true;
}

// «Переименовать» в своём окне папки (IExplorerBrowser со списком SysListView32 — как у рабочего стола) во временной
// папке: один значок — поле имени под ним, Enter — новое имя; два выделенных — как F2 Проводника, оба с номерами
struct RenameResult {
    std::atomic<bool> done{false};
    bool listView = false, singleEdit = false, single = false, multiEdit = false, multi = false;
    int selected = 0; // выделено перед «Переименовать» для нескольких
    std::wstring files;
};
void renameCheck(std::wstring dir, std::shared_ptr<RenameResult> r) {
    namespace fs = std::filesystem;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    OleInitialize(nullptr);
    std::error_code ec;
    fs::create_directories(dir, ec);
    for (const wchar_t* n : {L"первый.txt", L"второй.txt", L"третий.txt"}) writeAll(dir + L"\\" + n, "TahoeShell");
    auto pump = [](DWORD ms, const std::function<bool()>& done) {
        const ULONGLONG end = GetTickCount64() + ms;
        while (!done() && GetTickCount64() < end) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
        return done();
    };
    // Окно за краем экрана: значков и ввода никто не видит; панель задач и Dock его не показывают
    HWND host = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"TahoeShell rename test", WS_POPUP | WS_VISIBLE, -6000, -6000, 640, 480, nullptr,
                                nullptr, GetModuleHandleW(nullptr), nullptr);
    ComPtr<IExplorerBrowser> eb;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (host && SUCCEEDED(CoCreateInstance(CLSID_ExplorerBrowser, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&eb))) &&
        SUCCEEDED(SHParseDisplayName(dir.c_str(), nullptr, &pidl, 0, nullptr))) {
        RECT rc{0, 0, 640, 480};
        FOLDERSETTINGS fs{FVM_ICON, FWF_NOWEBVIEW};
        ComPtr<IFolderViewOptions> fvo;
        if (SUCCEEDED(eb.As(&fvo))) fvo->SetFolderViewOptions(FVO_VISTALAYOUT, FVO_VISTALAYOUT); // список, как у рабочего стола
        eb->Initialize(host, &rc, &fs);
        eb->SetOptions(EBO_NOBORDER);
        eb->BrowseToIDList(pidl, SBSP_ABSOLUTE);
        ComPtr<IShellView> sv;
        ComPtr<IFolderView2> fv;
        pump(5000, [&] {
            int n = 0;
            if (!sv && SUCCEEDED(eb->GetCurrentView(IID_PPV_ARGS(&sv)))) sv.As(&fv);
            return fv && SUCCEEDED(fv->ItemCount(SVGIO_ALLVIEW, &n)) && n == 3;
        });
        desk::View v;
        r->listView = sv && v.attachTo(sv.Get());
        auto indexOf = [&](const std::wstring& name) {
            for (const desk::Item& it : v.items())
                if (it.path == dir + L"\\" + name) return it.index;
            return -1;
        };
        // Имя в поле — без расширения, если Проводник их прячет; с расширением — расширение оставляем (иначе Windows
        // спрашивает, точно ли менять расширение)
        auto type = [&](const std::wstring& base) {
            HWND edit = FindWindowExW(v.windows().list, nullptr, L"Edit", nullptr);
            wchar_t cur[260] = L"";
            GetWindowTextW(edit, cur, 259);
            const std::wstring now = cur;
            SetWindowTextW(edit, (base + (now.size() > 4 && now.substr(now.size() - 4) == L".txt" ? L".txt" : L"")).c_str());
            PostMessageW(edit, WM_KEYDOWN, VK_RETURN, 0x001C0001);
            PostMessageW(edit, WM_KEYUP, VK_RETURN, 0xC01C0001);
        };
        if (r->listView) {
            const int a = indexOf(L"первый.txt");
            r->singleEdit = a >= 0 && v.rename(a) && pump(1000, [&] { return v.renaming(); });
            if (r->singleEdit) type(L"переименован");
            r->single = pump(3000, [&] { return fs::exists(dir + L"\\переименован.txt") && !fs::exists(dir + L"\\первый.txt"); });
            pump(500, [&] { return indexOf(L"переименован.txt") >= 0; });
            const int b = indexOf(L"второй.txt"), c = indexOf(L"третий.txt");
            if (b >= 0 && c >= 0) {
                // Как выделяет несколько сам вид (View::selectPidls): первый — с фокусом, остальные — к нему
                std::vector<PITEMID_CHILD> two;
                for (int i : {b, c}) {
                    PITEMID_CHILD p = nullptr;
                    if (SUCCEEDED(fv->Item(i, &p)) && p) two.push_back(p);
                }
                v.selectPidls(two);
                for (PITEMID_CHILD p : two) CoTaskMemFree(p);
                pump(300, [&] { return v.selection().size() == 2; });
                r->selected = (int)v.selection().size();
                r->multiEdit = v.renameSelection();
                if (r->multiEdit) type(L"пара");
            }
            r->multi = pump(3000, [&] { return fs::exists(dir + L"\\пара (1).txt") && fs::exists(dir + L"\\пара (2).txt"); });
        }
        for (const auto& e : fs::directory_iterator(dir, ec)) r->files += (r->files.empty() ? L"" : L", ") + e.path().filename().wstring();
        eb->Destroy();
    }
    if (pidl) CoTaskMemFree(pidl);
    eb.Reset();
    if (host) DestroyWindow(host);
    fs::remove_all(dir, ec); // только свои временные файлы
    OleUninitialize();
    CoUninitialize();
    r->done = true;
}
} // namespace

void App::startSelfTest() {
    // В отдельном --only island-scenarios первая проверка полноэкранного режима идёт до testMouse.
    // С самого начала брать состояние из сценария и не совершать действий с живыми уведомлениями.
    island_.enableSelfTest();
    CreateDirectoryW(opts_.selfTestDir.c_str(), nullptr);
    registerTestWindowClass();
    dock_.setTestMode(true);
    // Проверка не зависит от личных настроек: автоскрытие Dock (его включают в «Рабочий стол и Dock») спрятало бы Dock,
    // и наведение не нашло бы значков; «Погружение» — тоже, если активное окно пользователя развёрнуто. Только в памяти —
    // user.json не трогаем
    cfg_.setAutohideForTest(false);
    cfg_.setImmersiveForTest(false);
    dock_.applyConfig();
    for (auto& b : bars_) b->applyConfig();
    updateImmersive();
    const std::wstring dir = opts_.selfTestDir + L"\\";
    auto shotNo = std::make_shared<int>(0);

    auto check = [this](bool ok, const std::string& what) {
        (ok ? testPass_ : testFail_)++;
        testLog_ += (ok ? "PASS  " : "FAIL  ") + what + "\n";
        TLOG("selftest: %s %s", ok ? "PASS" : "FAIL", what.c_str());
    };
    auto note = [this](const std::string& s) { testLog_ += "      " + s + "\n"; };
    // Снимки: d — Dock, b — строка меню, m — меню (уровень 0), s — подменю (уровень 1)
    auto shoot = [this, dir, shotNo](const std::wstring& name, const std::string& what) {
        wchar_t prefix[8];
        swprintf_s(prefix, L"%02d-", ++*shotNo);
        std::wstring base = dir + prefix + name;
        if (what.find('d') != std::string::npos) dock_.requestSnapshot(base + L"-dock.png", nullptr);
        if (what.find('b') != std::string::npos && !bars_.empty()) bars_.front()->requestSnapshot(base + L"-bar.png", nullptr);
        if (what.find('m') != std::string::npos) menus_.requestSnapshot(base + L"-menu.png", nullptr, 0);
        if (what.find('s') != std::string::npos) menus_.requestSnapshot(base + L"-submenu.png", nullptr, 1);
        requestFrame();
    };
    auto info = [this, note](const char* label) {
        auto t = dock_.testInfo();
        char buf[512];
        snprintf(buf, sizeof(buf), "%s: hover=%d '%s' tooltip='%s' tipA=%.2f magnify=%.2f platter=%.0fx%.0f at %.0f,%.0f", label,
                 t.hoverIndex, narrow(t.hoverName).c_str(), narrow(t.tooltip).c_str(), t.tooltipOpacity, t.magnify, t.platter.w,
                 t.platter.h, t.platter.x, t.platter.y);
        note(buf);
        return t;
    };

    auto& S = testSteps_;
    // [M] Разделы — где в списке шагов начинается каждый: быстрая проверка (--only genie,spotlight) — только они, «покой» в
    // начале (иконки успевают загрузиться) и итог. Полная — ~5 мин на язык, раздел — от 5 с до минуты (пользователь:
    // «по 10–20 минут уходит»). Раздел не опирается на то, что сделали до него другие
    std::vector<std::pair<std::string, size_t>> sections;
    auto section = [&](const char* name) { sections.emplace_back(name, S.size()); };
    section("dock-rest");
    // 1. Покой: иконки загрузились, Dock не увеличен
    S.push_back({2500, [=]() mutable {
        auto t = info("rest");
        std::string names;
        for (auto& n : t.names) names += narrow(n) + " ";
        note("items: " + names);
        check(t.names.size() >= 3, "dock has items");
        check(t.magnify < 0.01f, "dock at rest is not magnified");
        check(t.platter.w > 100 && t.platter.h > 20, "platter has sane size");
        shoot(L"rest", "db");
    }});
    section("dock-hover");
    // 2. Наведение: увеличение и подпись над иконкой
    S.push_back({200, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, 0.25f); }});
    S.push_back({500, [=]() mutable {
        auto t = info("hover 25%");
        check(t.hoverIndex >= 0, "hover finds an item");
        check(t.magnify > 0.95f, "magnification reaches full");
        check(!t.tooltip.empty() && t.tooltip == t.hoverName, "tooltip shows hovered item name");
        check(t.tooltipOpacity > 0.9f, "tooltip faded in");
        shoot(L"hover-25", "d");
    }});
    S.push_back({100, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, 0.6f); }});
    S.push_back({300, [=]() mutable {
        auto t = info("hover 60%");
        check(t.tooltip == t.hoverName, "tooltip follows to new item");
        shoot(L"hover-60", "d");
    }});
    S.push_back({100, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, 0.985f); }});
    S.push_back({300, [=]() mutable {
        auto t = info("hover right edge");
        check(t.platter.right() <= (float)(dockMonitor_.rect.right - dockMonitor_.rect.left), "magnified dock stays on screen");
        shoot(L"hover-edge", "d");
    }});
    // 3. Уход курсора: всё возвращается в покой
    S.push_back({100, [=]() mutable { dock_.testMouse(WM_MOUSELEAVE, 0); }});
    S.push_back({800, [=]() mutable {
        auto t = info("after leave");
        check(t.magnify < 0.02f, "magnification collapses after leave");
        check(t.tooltipOpacity < 0.02f, "tooltip fades out after leave");
        shoot(L"after-leave", "d");
    }});
    section("dock-menu");
    // 4. Контекстное меню иконки — стеклянное, над иконкой
    S.push_back({100, [=]() mutable { dock_.testMouse(WM_RBUTTONUP, 0.08f); }});
    S.push_back({450, [=]() mutable {
        check(menus_.depth() == 1, "dock context menu opens");
        if (auto* p = menus_.panelAt(0)) {
            RECT c = p->contentRect();
            auto t = dock_.testInfo();
            check(c.bottom <= dockMonitor_.rect.bottom - (LONG)t.platter.h, "dock menu is above the dock");
        }
        shoot(L"dock-menu", "dm");
    }});
    S.push_back({100, [=]() mutable { menus_.testKey(VK_ESCAPE); }});
    S.push_back({400, [=]() mutable { check(menus_.depth() == 0, "Esc closes dock menu"); }});
    // Набор в открытом меню — к пункту с таким началом (type-select, как у Mac); цифры одни в любой раскладке
    S.push_back({100, [=]() mutable {
        auto item = [](const wchar_t* t) {
            MenuItem m;
            m.title = t;
            m.action = [] {};
            return m;
        };
        menus_.openAt({item(L"1 Alpha"), item(L"2 Beta"), item(L"21 Gamma")}, POINT{dockMonitor_.rect.left + 300, dockMonitor_.rect.top + 300},
                      dockMonitor_, backdropFor(dockMonitor_.handle));
        menus_.testKey('2');
        MenuPanel* p = menus_.panelAt(0);
        const bool first = p && p->highlight() == 1;
        menus_.testKey('1');
        check(first && p && p->highlight() == 2, "menu type-select: typed characters jump to the item that starts with them");
        menus_.closeAll(false);
    }});
    section("dock-drag");
    // 4б. Перетаскивание: иконка на новое место, Finder не выбрасывается, выброшенная — исчезает
    auto fracOf = [this](int i) {
        auto t = dock_.testInfo();
        if (i < 0 || i >= (int)t.icons.size() || t.platter.w <= 0) return 0.5f;
        return (t.icons[i].cx() - t.platter.x) / t.platter.w;
    };
    auto names = std::make_shared<std::vector<std::wstring>>();
    S.push_back({200, [=]() mutable {
        *names = dock_.testInfo().names;
        dock_.testMouse(WM_LBUTTONDOWN, fracOf(2));
    }});
    S.push_back({60, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, fracOf(2) + 0.03f); }});
    S.push_back({60, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, fracOf(2) + 0.12f); }});
    S.push_back({200, [=]() mutable {
        auto t = info("dragging");
        check(t.dragging == (*names)[2], "drag starts after small move");
        shoot(L"dragging", "d");
        dock_.testMouse(WM_MOUSEMOVE, 0.32f);
    }});
    S.push_back({300, [=]() mutable { dock_.testMouse(WM_LBUTTONUP, 0.32f); }});
    S.push_back({60, [=]() mutable { check(dock_.testInfo().landing, "the released icon flies to its place (as on the Mac), not appears there"); }});
    S.push_back({500, [=]() mutable {
        check(!dock_.testInfo().landing, "…and lands within half a second");
        auto t = info("after reorder");
        std::wstring moved = (*names)[2];
        int pos = -1;
        for (size_t k = 0; k < t.names.size(); ++k)
            if (t.names[k] == moved) pos = (int)k;
        check(pos >= 0 && pos != 2, "dragged icon lands at a new place");
        check(t.dragging.empty(), "drag ends on mouse up");
        shoot(L"after-reorder", "d");
        *names = t.names;
        dock_.testMouse(WM_LBUTTONDOWN, fracOf(0)); // Finder
    }});
    S.push_back({60, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, fracOf(0), 40); }});
    S.push_back({60, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, fracOf(0), 160); }});
    S.push_back({250, [=]() mutable { dock_.testMouse(WM_LBUTTONUP, fracOf(0), 160); }});
    S.push_back({500, [=]() mutable {
        auto t = info("finder dragged out");
        check(!t.names.empty() && t.names[0] == (*names)[0], "Finder cannot be removed from Dock");
        *names = t.names;
        dock_.testMouse(WM_LBUTTONDOWN, fracOf(4));
    }});
    S.push_back({60, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, fracOf(4), 40); }});
    S.push_back({60, [=]() mutable { dock_.testMouse(WM_MOUSEMOVE, fracOf(4), 160); }});
    S.push_back({250, [=]() mutable {
        shoot(L"drag-out", "d");
        dock_.testMouse(WM_LBUTTONUP, fracOf(4), 160);
    }});
    S.push_back({700, [=]() mutable {
        auto t = info("after drag out");
        std::wstring gone = (*names)[4];
        int pos = -1;
        for (size_t k = 0; k < t.names.size(); ++k)
            if (t.names[k] == gone) pos = (int)k;
        check(pos != 4, "icon dragged out leaves its place (removed or moved to running apps)");
        note("dragged out: " + narrow(gone) + (pos < 0 ? " -> removed" : " -> stays as running app"));
    }});
    // Dock сам ничего не закрепляет [M]: щелчок с дрожью руки по незакреплённому значку (запущенная программа) — не перенос,
    // значок остаётся незакреплённым на своём месте; документ, отпущенный между значками, в Dock не встаёт
    {
        auto loose = std::make_shared<int>(-1);
        auto before = std::make_shared<std::vector<std::wstring>>();
        S.push_back({200, [=]() mutable {
            auto t = dock_.testInfo();
            *before = t.names;
            *loose = -1;
            for (size_t i = 0; i < t.names.size(); ++i)
                if (!t.pinned[i] && t.names[i] != L"|" && t.icons[i].w > 4) { *loose = (int)i; break; }
            if (*loose < 0) {
                note("no running unpinned app in the Dock: the shaky-click check is skipped");
                return;
            }
            note("unpinned app: " + narrow(t.names[*loose]));
            dock_.testMouse(WM_LBUTTONDOWN, fracOf(*loose));
        }});
        S.push_back({60, [=]() mutable { if (*loose >= 0) dock_.testMouse(WM_MOUSEMOVE, fracOf(*loose), -8); }});
        S.push_back({60, [=]() mutable { if (*loose >= 0) dock_.testMouse(WM_MOUSEMOVE, fracOf(*loose), -4); }});
        S.push_back({60, [=]() mutable { if (*loose >= 0) dock_.testMouse(WM_LBUTTONUP, fracOf(*loose), -4); }});
        S.push_back({600, [=]() mutable {
            if (*loose < 0) return;
            auto t = dock_.testInfo();
            bool stillLoose = false;
            for (size_t i = 0; i < t.names.size(); ++i)
                if (t.names[i] == (*before)[*loose]) stillLoose = !t.pinned[i];
            check(stillLoose, "a shaky click on an unpinned app does not pin it");
            check(t.names == *before, "…and it stays where it was");
            dock_.testMouse(WM_MOUSELEAVE, 0);
        }});
        S.push_back({100, [=]() mutable {
            const std::wstring doc = L"C:\\TahoeShell-selftest-no-such-file.json";
            const size_t n = dock_.testInfo().names.size();
            const DWORD over = dock_.testFileBetween(0, doc, false);
            dock_.testFileBetween(0, doc, true);
            check(over == DROPEFFECT_NONE && dock_.testInfo().names.size() == n,
                  "a document dropped between Dock icons is not kept in the Dock (only apps and folders)");
            const DWORD app = dock_.testFileBetween(0, L"C:\\TahoeShell-selftest-no-such-app.exe", false);
            dock_.testFileLeave();
            check(app == DROPEFFECT_LINK, "…a program dragged between icons is still offered a place");
            dock_.testMouse(WM_MOUSELEAVE, 0);
        }});
    }
    section("dock-autohide");
    // 4в. Автоскрытие
    S.push_back({100, [=]() mutable {
        cfg_.setAutohideForTest(true);
        dock_.applyConfig();
        dock_.testMouse(WM_MOUSELEAVE, 0);
    }});
    S.push_back({1400, [=]() mutable {
        auto t = info("autohide on");
        check(t.hide > 0.95f, "dock hides when cursor is away");
        shoot(L"autohide-hidden", "d");
        dock_.testEdge(true);
    }});
    S.push_back({1300, [=]() mutable {
        auto t = info("edge touched");
        check(t.hide < 0.05f, "dock appears after holding cursor at the edge");
        shoot(L"autohide-shown", "d");
        dock_.testEdge(false);
        dock_.testMouse(WM_MOUSELEAVE, 0);
    }});
    S.push_back({1400, [=]() mutable {
        check(dock_.testInfo().hide > 0.95f, "dock hides again after leaving");
        // Край экрана ловит и хук мыши (InputHooks::setDockEdges): окно под Dock, перехватившее курсор, ему не мешает
        const RECT z = dock_.edgeZone();
        const RECT& mr = dockMonitor_.rect;
        check(!IsRectEmpty(&z) && z.bottom == mr.bottom && z.bottom - z.top == 2 && z.left > mr.left && z.right < mr.right,
              "a hidden Dock gives the mouse hook a 2 px zone at the screen edge along it");
        dock_.edgeTouch(true);
    }});
    S.push_back({1300, [=]() mutable {
        check(dock_.testInfo().hide < 0.05f, "the hook alone (pointer at the edge) brings the hidden Dock out");
        dock_.edgeTouch(false);
        dock_.testMouse(WM_MOUSELEAVE, 0);
    }});
    S.push_back({1400, [=]() mutable {
        check(dock_.testInfo().hide > 0.95f, "…and it hides again when the pointer leaves the edge");
        cfg_.setAutohideForTest(false);
        dock_.applyConfig();
    }});
    S.push_back({900, [=]() mutable { check(dock_.testInfo().hide < 0.05f, "dock returns when autohide is off"); }});
    section("immersive");
    // 4г. «Погружение» (theme.immersive, по мотивам MyDockFinder): Dock места не держит и уступает активному развёрнутому
    // окну — уезжает за край и выезжает от края экрана; строка меню продолжает верх окна под собой; окно вернули — всё
    // назад. «Чужое» окно — в своём потоке; о нём WindowTracker не сообщает (своя программа) — пересчёт и захват сами
    MenuBar* immBar = nullptr;
    for (auto& b : bars_)
        if (b->monitor().handle == dockMonitor_.handle) immBar = b.get();
    // Под строкой может быть и развёрнутое окно пользователя — строка продолжает и его: проверяется, что́ она продолжает
    // Полоса под строкой (составной фон: обои и захваты окон) — то же, что на экране; rgb — и такого цвета
    auto stripMatchesScreen = [immBar, note](const uint8_t* rgb) {
        float c[3];
        std::vector<uint8_t> px;
        if (!immBar || !immBar->testStripColor(c) || !readScreenPixels(immBar->testStripRect(), px) || px.empty()) {
            note("strip under the menu bar: no data");
            return false;
        }
        double sc[3] = {};
        for (size_t i = 0; i < px.size(); i += 4)
            for (int k = 0; k < 3; ++k) sc[k] += px[i + 2 - k];
        bool ok = true;
        for (int k = 0; k < 3; ++k) {
            sc[k] /= (double)(px.size() / 4);
            ok = ok && std::abs(c[k] * 255.0 - sc[k]) < 10 && (!rgb || std::abs(c[k] * 255.0 - rgb[k]) < 6);
        }
        char buf[160];
        snprintf(buf, sizeof buf, "strip under the menu bar %.0f,%.0f,%.0f, on screen %.0f,%.0f,%.0f", c[0] * 255, c[1] * 255, c[2] * 255,
                 sc[0], sc[1], sc[2]);
        note(buf);
        return ok;
    };
    auto underBar = [this, immBar, note]() -> HWND {
        HWND h = immBar ? maximizedUnderBar(*immBar) : nullptr;
        wchar_t cls[64] = L"";
        if (h) GetClassNameW(h, cls, 64);
        note("window under the menu bar: " + (h == g_foreign.hwnd() ? std::string("the test window") : h ? "a window of class " + narrow(cls) : std::string("none")));
        return h;
    };
    S.push_back({100, [=]() mutable { clickForForeground(); }}); // право вывести «чужое» окно вперёд (замок переднего плана)
    S.push_back({300, [=]() mutable {
        cfg_.setImmersiveForTest(true);
        dock_.applyConfig();
        for (auto& b : bars_) b->applyConfig();
        dock_.testMouse(WM_MOUSELEAVE, 0);
        const RECT& mr = dockMonitor_.rect;
        const RECT r{(mr.left + mr.right) / 2 - 300, mr.top + 200, (mr.left + mr.right) / 2 + 300, mr.top + 600};
        if (g_foreign.start(r, RGB(24, 64, 120))) activateWindowNow(g_foreign.hwnd());
    }});
    S.push_back({400, [=]() mutable {
        updateImmersive();
        const HWND under = underBar();
        check(g_foreign.hwnd() && !dock_.dodging() && under != g_foreign.hwnd(),
              "Immersive: the active window is not maximized — the Dock stays, the menu bar does not continue it");
        g_foreign.maximize();
    }});
    S.push_back({500, [=]() mutable {
        tracker_.testRescan();               // своё окно: событий о нём нет — список окон заново
        captures_.want(g_foreign.hwnd(), 0); // составной фон: полоса под строкой меню видит окно через его захват
        updateLayers();
        updateImmersive();
        check(dock_.dodging(), "Immersive: the Dock steps aside for the active maximized window");
        RECT vis{};
        DwmGetWindowAttribute(g_foreign.hwnd(), DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis));
        check(vis.bottom >= dockMonitor_.rect.bottom - 2, "…the maximized window reaches the bottom of the screen (no room kept for the Dock)");
    }});
    // Строка перенимает цвет окна, когда в фоне уже есть кадр окна (App::updateImmersive) — к этому шагу он пришёл
    S.push_back({700, [=]() mutable {
        check(immBar && immBar->immersive() && underBar() == g_foreign.hwnd(), "…the menu bar continues the window below it");
        check(dock_.testInfo().hide > 0.95f, "…the Dock has slid away");
        check(immBar && immBar->immersiveAmount() > 0.95f, "…the menu bar has taken the window's color");
        // [M] У развёрнутого окна с рамкой Windows кадр захвата начинается на 8 px выше видимой части: без поправки полоса
        // видела прозрачный верх кадра — обои вместо заголовка окна
        check(stripMatchesScreen(nullptr), "…it continues exactly what is on screen under it (a window with a Windows title bar)");
        shoot(L"immersive", "bd");
        check(dock_.testEdgeCatches(), "…the bottom edge of the screen is still the hidden Dock's (a 2 px strip over the window)");
        dock_.testEdge(true);
    }});
    S.push_back({1300, [=]() mutable {
        check(dock_.testInfo().hide < 0.05f, "…the pointer at the bottom edge brings the Dock over the window");
        dock_.testEdge(false);
        dock_.testMouse(WM_MOUSELEAVE, 0);
    }});
    // [M] Второй раз (пользователь: «док спрятался — и больше не реагирует»): в начале выезда Dock ещё за краем экрана, и
    // курсор, упёртый в край, должен оставаться над ним — раньше проваливался в окно под ним, Dock уезжал обратно
    S.push_back({1400, [=]() mutable {
        check(dock_.testInfo().hide > 0.95f, "…and it slides away again when the pointer leaves");
        check(dock_.testEdgeCatches(), "…then the edge is the Dock's again");
        dock_.testEdge(true);
        dock_.testBeginReveal();
        check(dock_.testEdgeCatches(), "…and while it starts coming out from under the edge, the pointer stays over it (does not fall through to the window)");
    }});
    S.push_back({1300, [=]() mutable {
        check(dock_.testInfo().hide < 0.05f, "…so the Dock comes out the second time too");
        dock_.testEdge(false);
        dock_.testMouse(WM_MOUSELEAVE, 0);
    }});
    S.push_back({1400, [=]() mutable {
        check(dock_.testInfo().hide > 0.95f, "…and slides away again");
        // [M] Невидимая накладка (помощник HyperX NGENUITY: вся рабочая область, прозрачность 0) — не развёрнутое окно:
        // строка меню и Dock продолжали её сплошной серый фон и становились белыми
        const HWND w = g_foreign.hwnd();
        const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
        SetWindowLongPtrW(w, GWL_EXSTYLE, ex | WS_EX_LAYERED);
        SetLayeredWindowAttributes(w, 0, 0, LWA_ALPHA);
        check(underBar() != w, "A fully transparent window over the whole screen does not count as a maximized window (the glass stays clear)");
        SetWindowLongPtrW(w, GWL_EXSTYLE, ex);
        g_foreign.restore();
    }});
    // Как у App по событию окна: «Погружение» — раньше фона, и строка гаснет с последним кадром окна, а не с обоями
    S.push_back({40, [=]() mutable {
        updateImmersive();
        updateLayers();
    }});
    S.push_back({100, [=]() mutable { shoot(L"immersive-restored", "b"); }});
    S.push_back({400, [=]() mutable {
        updateImmersive();
        updateLayers();
        const HWND under = underBar();
        check(!dock_.dodging() && under != g_foreign.hwnd() && immBar && immBar->immersive() == (under != nullptr),
              "…the window restored: the Dock comes back, the menu bar no longer continues it");
    }});
    S.push_back({100, [=]() mutable { clickForForeground(); }}); // право вывести «чужое» окно вперёд (замок переднего плана)
    S.push_back({800, [=]() mutable {
        check(dock_.testInfo().hide < 0.05f && immBar && std::abs(immBar->immersiveAmount() - (immBar->immersive() ? 1.0f : 0.0f)) < 0.05f,
              "…both are back in place");
        // Окно со своим заголовком (Chromium, Electron, CEF — Zen, Discord, Steam): верх окна — его же цвет
        const RECT& mr = dockMonitor_.rect;
        const RECT r{(mr.left + mr.right) / 2 - 300, mr.top + 200, (mr.left + mr.right) / 2 + 300, mr.top + 600};
        if (g_foreign.start(r, RGB(200, 70, 40), ForeignWindow::Frame::Chromium)) activateWindowNow(g_foreign.hwnd());
    }});
    S.push_back({400, [=]() mutable { g_foreign.maximize(); }});
    S.push_back({600, [=]() mutable {
        tracker_.testRescan();
        captures_.want(g_foreign.hwnd(), 0);
        updateLayers();
        updateImmersive();
    }});
    S.push_back({700, [=]() mutable {
        check(dock_.dodging() && immBar && immBar->immersive() && underBar() == g_foreign.hwnd(),
              "Immersive: a maximized window with its own title bar (Chromium, Zen, Discord, Steam) — the same");
        static const uint8_t kOwn[3] = {200, 70, 40};
        check(immBar && immBar->immersiveAmount() > 0.95f && stripMatchesScreen(kOwn), "…the menu bar takes its exact color");
        shoot(L"immersive-own-title", "b");
    }});
    S.push_back({400, [=]() mutable {
        g_foreign.stop();
        cfg_.setImmersiveForTest(false);
        dock_.applyConfig();
        for (auto& b : bars_) b->applyConfig();
        updateImmersive();
    }});
    section("dock-edges");
    // 4в'. Dock слева и справа [M] «Расположение Dock на экране»: столбиком посередине рабочей области, увеличение — от
    // края экрана, подпись и меню — сбоку от значка; потом снова внизу
    for (DockEdge side : {DockEdge::Left, DockEdge::Right}) {
        const bool left = side == DockEdge::Left;
        auto offCentre = std::make_shared<bool>(false);
        const std::wstring name = left ? L"left" : L"right";
        S.push_back({100, [=]() mutable {
            cfg_.setDockEdgeForTest(side);
            dock_.applyConfig();
            dock_.testMouse(WM_MOUSELEAVE, 0);
        }});
        S.push_back({600, [=]() mutable {
            auto t = info(left ? "dock left" : "dock right");
            const RECT& mr = dockMonitor_.rect;
            const RECT dr = dock_.platterScreenRect();
            check(t.platter.h > t.platter.w * 2, left ? "Dock on the left: a column, not a row" : "Dock on the right: a column, not a row");
            bool down = t.icons.size() >= 2;
            for (size_t i = 1; i < t.icons.size(); ++i) down &= t.icons[i].cy() >= t.icons[i - 1].cy() - 0.5f;
            check(down, "…icons go from top to bottom");
            check(left ? dr.left - mr.left < 20 : mr.right - dr.right < 20, "…at its edge of the screen");
            MONITORINFO mi{sizeof(mi)};
            GetMonitorInfoW(dockMonitor_.handle, &mi);
            const LONG mid = (dr.top + dr.bottom) / 2, workMid = (mi.rcWork.top + mi.rcWork.bottom) / 2;
            // Рабочая область могла ещё меняться (прошлый раздел снимал и возвращал резервы — Проводник применяет их не
            // сразу): тогда Dock встанет посередине по её смене (Dock::workAreaChanged) — проверим чуть позже
            *offCentre = std::abs(mid - workMid) > 2;
            if (!*offCentre) check(true, "…in the middle of the work area (under the menu bar)");
            else note("not centred yet: Dock middle " + std::to_string(mid) + ", work area middle " + std::to_string(workMid) + " — checking again");
            shoot(L"dock-" + name, "d");
        }});
        S.push_back({1200, [=]() mutable {
            const RECT dr = dock_.platterScreenRect();
            MONITORINFO mi{sizeof(mi)};
            GetMonitorInfoW(dockMonitor_.handle, &mi);
            const LONG mid = (dr.top + dr.bottom) / 2, workMid = (mi.rcWork.top + mi.rcWork.bottom) / 2;
            if (*offCentre) {
                note("after the work area settled: Dock middle " + std::to_string(mid) + ", work area middle " + std::to_string(workMid));
                check(std::abs(mid - workMid) <= 2, "…in the middle of the work area (under the menu bar), once it settles");
            }
            dock_.testMouse(WM_MOUSEMOVE, 0.3f);
        }});
        S.push_back({500, [=]() mutable {
            auto t = info("side hover");
            check(t.magnify > 0.95f && t.hoverIndex >= 0, "…magnifies under the cursor");
            const auto& dk = cfg_.theme().dock;
            if (t.hoverIndex >= 0 && dk.magnification && dk.magnifiedSize > dk.iconSize + 2) {
                // Увеличенный значок растёт от края экрана: ближний край на месте, дальний — дальше, чем у значка в покое
                const RectF& ic = t.icons[t.hoverIndex];
                const RectF& rest = t.icons[t.hoverIndex < (int)t.icons.size() / 2 ? t.icons.size() - 1 : 0];
                check(left ? ic.right() > rest.right() + 1 && std::abs(ic.x - rest.x) < 1.5f
                           : ic.x < rest.x - 1 && std::abs(ic.right() - rest.right()) < 1.5f,
                      "…the magnified icon grows away from the edge");
            }
            check(!t.tooltip.empty() && t.tooltip == t.hoverName, "…the label shows the name");
            shoot(L"dock-" + name + L"-hover", "d");
            dock_.testMouse(WM_RBUTTONUP, 0.3f);
        }});
        S.push_back({450, [=]() mutable {
            check(menus_.depth() == 1, "…the context menu opens");
            if (auto* p = menus_.panelAt(0)) {
                const RECT c = p->contentRect();
                const RECT dr = dock_.platterScreenRect();
                check(left ? c.left >= dr.right : c.right <= dr.left, "…the menu stands beside the Dock, not on it");
            }
            shoot(L"dock-" + name + L"-menu", "dm");
            menus_.testKey(VK_ESCAPE);
            dock_.testMouse(WM_MOUSELEAVE, 0);
        }});
        // Стопка «Загрузки» — сбоку от Dock, по середине своей иконки
        S.push_back({300, [=]() mutable {
            auto t = dock_.testInfo();
            for (size_t k = 0; k < t.names.size(); ++k)
                if (t.names[k] == L"Загрузки" && t.platter.h > 0) {
                    const float f = (t.icons[k].cy() - t.platter.y) / t.platter.h;
                    dock_.testMouse(WM_LBUTTONDOWN, f);
                    dock_.testMouse(WM_LBUTTONUP, f);
                }
        }});
        S.push_back({1000, [=]() mutable {
            if (!stack_.isOpen()) {
                note("side dock: the Downloads stack did not open (no stack in the Dock?)");
                return;
            }
            const RECT sc = stack_.contentRect();
            const RECT dr = dock_.platterScreenRect();
            check(left ? sc.left >= dr.right : sc.right <= dr.left, "…the Downloads stack opens beside the Dock");
            stack_.requestSnapshot(dir + L"stack-" + name + L".png", nullptr);
            requestFrame();
        }});
        S.push_back({400, [=]() mutable { stack_.hide(); }});
    }
    S.push_back({300, [=]() mutable {
        cfg_.setDockEdgeForTest(DockEdge::Bottom);
        dock_.applyConfig();
    }});
    S.push_back({500, [=]() mutable {
        auto t = info("dock bottom again");
        check(t.platter.w > t.platter.h * 2 && dock_.platterTop() > 0, "the Dock returns to the bottom");
    }});
    // Край Dock: курсор стоит на крайнем пикселе плашки (слева и справа) — Dock увеличивается один раз и стоит спокойно,
    // без «дрожи» (увеличение не уводит край из-под курсора). Курсор не двигается: те же WM_MOUSEMOVE в одну точку,
    // как система шлёт их при смене формы окна под курсором
    for (int end = 0; end < 2; ++end) {
        auto at = std::make_shared<POINT>();
        auto samples = std::make_shared<std::vector<std::pair<float, float>>>(); // (край плашки под курсором, увеличение)
        const char* side = end == 0 ? "left" : "right";
        S.push_back({100, [=]() mutable {
            dock_.testMouse(WM_MOUSELEAVE, 0);
        }});
        S.push_back({1500, [=]() mutable { // Dock только что вернулся вниз — значки ещё расходятся по местам
            const auto t = dock_.testInfo();
            const float cy = t.platter.y + t.platter.h * 0.5f;
            *at = end == 0 ? POINT{(LONG)std::ceil(t.platter.x), (LONG)cy} : POINT{(LONG)std::ceil(t.platter.right()) - 1, (LONG)cy};
            samples->clear();
            dock_.testMousePx(WM_MOUSEMOVE, at->x, at->y);
        }});
        for (int k = 0; k < 14; ++k)
            S.push_back({40, [=]() mutable {
                dock_.testMousePx(WM_MOUSEMOVE, at->x, at->y);
                const auto t = dock_.testInfo();
                samples->push_back({end == 0 ? t.platter.x : t.platter.right(), t.magnify});
            }});
        S.push_back({20, [=]() mutable {
            bool under = true, rising = true;
            float lo = 1e9f, hi = -1e9f;
            for (size_t i = 0; i < samples->size(); ++i) {
                const float e = (*samples)[i].first;
                lo = std::min(lo, e);
                hi = std::max(hi, e);
                under &= end == 0 ? e <= (float)at->x + 0.5f : e >= (float)at->x + 0.5f;
                if (i > 0) rising &= (*samples)[i].second >= (*samples)[i - 1].second - 0.001f;
            }
            std::string seq;
            for (auto& [e, m] : *samples) seq += " " + std::to_string((int)std::lround(e)) + "/" + std::to_string((int)std::lround(m * 100));
            note(std::string("dock ") + side + " edge pixel " + std::to_string(at->x) + ": edge/magnify%" + seq);
            check(under, std::string("cursor on the ") + side + " edge pixel stays over the Dock while it magnifies");
            check(rising && !samples->empty() && samples->back().second > 0.9f,
                  std::string("…magnification on the ") + side + " edge pixel grows once and holds (no jitter)");
            check(hi - lo <= 1.0f, std::string("…the ") + side + " end of the Dock stays put under the cursor");
            dock_.testMouse(WM_MOUSELEAVE, 0);
        }});
    }
    section("dock-size");
    // 4в''. Размер Dock — за разделитель [M]: само нажатие размер не меняет (окно на время растёт — значки не прыгают),
    // курсор от края экрана — значки больше
    {
        auto orig = std::make_shared<float>(0.0f);
        S.push_back({100, [=]() mutable {
            auto t = dock_.testInfo();
            *orig = cfg_.theme().dock.iconSize;
            for (size_t k = 0; k < t.names.size(); ++k) {
                if (t.names[k] != L"|" || t.platter.w <= 0) continue;
                const float f = (t.icons[k].cx() - t.platter.x) / t.platter.w;
                dock_.testMouse(WM_LBUTTONDOWN, f);
                dock_.testMouse(WM_MOUSEMOVE, f);
                check(std::abs(cfg_.theme().dock.iconSize - *orig) < 0.6f, "Dock resize: pressing the separator does not change the size");
                dock_.testMouse(WM_MOUSEMOVE, f, 12);
                check(cfg_.theme().dock.iconSize > *orig + 3, "Dock resize: dragging the separator away from the edge makes icons bigger");
                dock_.testMouse(WM_LBUTTONUP, f, 12);
                break;
            }
        }});
        S.push_back({300, [=]() mutable {
            cfg_.setDockIconSizeLive(*orig);
            dock_.applyConfig();
        }});
    }

    section("control-center");
    // 4г. Пункт управления и индикатор громкости (громкость/яркость/тему не трогаем)
    S.push_back({200, [=]() mutable {
        if (!bars_.empty()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({800, [=]() mutable {
        check(cc_.isOpen(), "Control Center opens from menu bar icon");
        cc_.requestSnapshot(dir + L"cc.png", nullptr);
        if (!bars_.empty()) bars_.front()->requestSnapshot(dir + L"cc-bar.png", nullptr);
        requestFrame();
    }});
    // Свечение изнутри: под курсором и при нажатии (отпускаем мимо модулей — ничего не включается)
    S.push_back({100, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        cc_.testMouse(WM_MOUSEMOVE, c.cell * 1.3f, c.cell * 0.45f);
    }});
    S.push_back({450, [=]() mutable {
        check(cc_.testHoverGlow() > 0.5f, "module under the pointer glows");
        cc_.requestSnapshot(dir + L"cc-hover.png", nullptr);
        requestFrame();
    }});
    // Ползунок «Звука» — общая логика ui/Slider.h [M] (в самопроверке громкость системы не трогается): под курсором —
    // ручка у конца заливки и «›»; взятая за ручку не своей серединой — не прыгает к курсору и идёт за ним с тем же
    // смещением, рисуется там, куда тянут (а не по громкости системы); зажатая — стекло, плитка не «вдавливается»;
    // отпущенная — снова таблетка; нажатие на полосу вдали от ручки ставит её центром под курсор
    auto sl = std::make_shared<std::array<float, 4>>(); // ход центра ручки x0, x1 (pt), высота полосы, громкость сейчас
    S.push_back({100, [=]() mutable {
        auto& [x0, x1, y, t0] = *sl;
        check(cc_.testSliderTrack(ControlCenter::Id::Sound, x0, x1, y), "Control Center has the Sound slider");
        t0 = cc_.testSliderShown(ControlCenter::Id::Sound);
        cc_.testMouse(WM_MOUSEMOVE, x0 + (x1 - x0) * t0, y - 8);
    }});
    S.push_back({450, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-hover-slider.png", nullptr);
        requestFrame();
    }});
    S.push_back({100, [=]() mutable {
        const auto& [x0, x1, y, t0] = *sl;
        const float kx = x0 + (x1 - x0) * t0, dx = t0 > 0.5f ? -20.0f : 20.0f;
        cc_.testMouse(WM_MOUSEMOVE, kx + 4, y);
        cc_.testMouse(WM_LBUTTONDOWN, kx + 4, y); // за ручку, правее её середины на 4 pt
        check(std::abs(cc_.testSliderShown(ControlCenter::Id::Sound) - t0) < 0.01f, "slider: the knob taken off-centre does not jump to the pointer");
        cc_.testMouse(WM_MOUSEMOVE, kx + 4 + dx, y);
        const float want = std::clamp(t0 + dx / std::max(1.0f, x1 - x0), 0.0f, 1.0f);
        check(std::abs(cc_.testSliderShown(ControlCenter::Id::Sound) - want) < 0.01f,
              "slider: the held knob follows the pointer with the same offset (drawn where dragged, not at the system value)");
    }});
    S.push_back({300, [=]() mutable {
        check(cc_.testSliderGlass(ControlCenter::Id::Sound) > 0.95f, "slider: the held knob turns into glass");
        cc_.requestSnapshot(dir + L"cc-press-slider.png", nullptr);
        requestFrame();
    }});
    S.push_back({100, [=]() mutable {
        const auto& [x0, x1, y, t0] = *sl;
        cc_.testMouse(WM_LBUTTONUP, x0 + (x1 - x0) * t0, y);
    }});
    S.push_back({400, [=]() mutable {
        check(cc_.testSliderGlass(ControlCenter::Id::Sound) < 0.05f, "slider: the released knob is a pill again");
        check(std::abs(cc_.testSliderShown(ControlCenter::Id::Sound) - (*sl)[3]) < 0.01f, "slider: the released knob shows the system value again");
        cc_.requestSnapshot(dir + L"cc-release-slider.png", nullptr);
        requestFrame();
    }});
    S.push_back({100, [=]() mutable {
        const auto& [x0, x1, y, t0] = *sl;
        const float t = t0 > 0.5f ? 0.2f : 0.8f, x = x0 + (x1 - x0) * t;
        cc_.testMouse(WM_MOUSEMOVE, x, y);
        cc_.testMouse(WM_LBUTTONDOWN, x, y);
        check(std::abs(cc_.testSliderShown(ControlCenter::Id::Sound) - t) < 0.01f, "slider: pressing the track puts the knob under the pointer");
        cc_.testMouse(WM_LBUTTONUP, x, y);
        cc_.testMouse(WM_MOUSELEAVE, -40, -40);
    }});
    S.push_back({200, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        const float x = 2 * (c.cell + c.gap) + c.cell * 0.5f, y = 2 * (c.cell + c.gap) + c.cell * 0.5f;
        cc_.testMouse(WM_MOUSEMOVE, x, y);
        cc_.testMouse(WM_LBUTTONDOWN, x, y);
    }});
    S.push_back({220, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-press.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        cc_.testMouse(WM_LBUTTONUP, -40, -40);
        cc_.testMouse(WM_MOUSELEAVE, -40, -40);
    }});
    S.push_back({900, [=]() mutable { check(cc_.testHoverGlow() < 0.05f, "glow fades after the pointer leaves"); }});
    // Подробные панели (только смотрим — ничего не переключаем)
    for (auto [id, name] : {std::pair{ControlCenter::Id::WiFi, L"wifi"}, std::pair{ControlCenter::Id::Sound, L"sound"},
                            std::pair{ControlCenter::Id::Display, L"display"}, std::pair{ControlCenter::Id::Bluetooth, L"bluetooth"}}) {
        S.push_back({150, [=]() mutable { cc_.testOpenDetail(id); }});
        S.push_back({1500, [=]() mutable {
            check(cc_.detailOpen(), "Control Center detail opens: " + narrow(name));
            cc_.requestSnapshot(dir + L"cc-detail-" + name + L".png", nullptr);
            requestFrame();
        }});
        S.push_back({200, [=]() mutable { cc_.testOpenDetail(ControlCenter::Id::None); }});
        S.push_back({600, [=]() mutable { check(!cc_.detailOpen(), "detail closes back to grid: " + narrow(name)); }});
    }
    // [M] «Звук» в строке меню — своё меню под значком (как у macOS), а не Пункт управления: панель сразу готовая, без
    // сетки, левый край — под значком; снова по значку — закрыто. Потом Пункт управления — снова для шагов ниже
    auto menuIcon = std::make_shared<RECT>();
    S.push_back({150, [=]() mutable {
        if (bars_.empty()) return;
        MenuBar* b = bars_.front().get();
        const RECT& m = b->monitor().rect;
        const LONG x = (m.left + m.right) / 2;
        *menuIcon = RECT{x, m.top, x + 24, b->screenBottom()};
        menuBarControl(b, ControlId::Sound, *menuIcon);
    }});
    S.push_back({120, [=]() mutable {
        check(cc_.isOpen() && cc_.menuId() == ControlId::Sound && cc_.detailOpen(), "Sound in the menu bar opens its own menu, not Control Center");
        const RECT& r = cc_.contentRect();
        check(std::abs((r.left + r.right) / 2 - (menuIcon->left + menuIcon->right) / 2) <= 1, "Sound menu: centred under the icon");
        check(r.bottom - r.top < (LONG)(cc_.sizePt().cy * cc_.scale()), "Sound menu: the window is the panel's height, not the grid's");
        cc_.requestSnapshot(dir + L"cc-menu-sound.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        if (!bars_.empty()) menuBarControl(bars_.front().get(), ControlId::Sound, *menuIcon);
    }});
    S.push_back({500, [=]() mutable {
        check(!cc_.isOpen(), "Sound menu: clicking the icon again closes it");
        if (!bars_.empty()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({600, [=]() mutable { check(cc_.isOpen() && !cc_.menuMode(), "Control Center opens normally after the Sound menu"); }});
    // «Система»: плитка 2×1 и 2×2 с показаниями (датчики опрашиваются, пока плитка видна) и своё меню под элементом строки меню
    S.push_back({100, [=]() mutable { check(cc_.addControl(ControlId::SystemStats, ControlSize::Medium), "System stats tile goes into Control Center"); }});
    S.push_back({1200, [=]() mutable {
        const SystemStatsSample s = stats_.sample();
        check(s.cpuLoad >= 0, "System stats: CPU load is measured while the tile is visible");
        check(s.memTotal > 0, "System stats: memory is measured");
        cc_.requestSnapshot(dir + L"cc-stats-medium.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable { cc_.setModuleSize(ControlId::SystemStats, ControlSize::Large); }});
    S.push_back({900, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-stats-large.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        cc_.removeControl(ControlId::SystemStats);
        if (!bars_.empty()) menuBarControl(bars_.front().get(), ControlId::SystemStats, *menuIcon);
    }});
    S.push_back({600, [=]() mutable {
        check(cc_.menuId() == ControlId::SystemStats && cc_.detailOpen(), "System stats in the menu bar opens its own menu");
        cc_.requestSnapshot(dir + L"cc-menu-stats.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        cc_.hide(false);
        setMenuBarControl(ControlId::SystemStats, true); // элемент в строке меню: текст с показаниями
    }});
    S.push_back({1200, [=]() mutable {
        if (!bars_.empty()) bars_.front()->requestSnapshot(dir + L"bar-stats.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        setMenuBarControl(ControlId::SystemStats, false);
        if (!bars_.empty()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({600, [=]() mutable { check(cc_.isOpen() && !cc_.contains(ControlId::SystemStats), "Control Center is back without the System stats tile"); }});
    // Подскок значка на конце ползунка [M]: ручку дотягиваем до правого края и снимаем через ~0.23 с (пик)
    S.push_back({200, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        const float x = c.cell * 2.0f, y = 4 * (c.cell + c.gap) + c.trackY;
        cc_.testMouse(WM_MOUSEMOVE, x, y);
        cc_.testMouse(WM_LBUTTONDOWN, x, y);
    }});
    S.push_back({120, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        cc_.testMouse(WM_MOUSEMOVE, 4 * (c.cell + c.gap) - 10, 4 * (c.cell + c.gap) + c.trackY);
    }});
    S.push_back({230, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-slider-end.png", nullptr);
        requestFrame();
    }});
    S.push_back({150, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        cc_.testMouse(WM_LBUTTONUP, 4 * (c.cell + c.gap) - 10, 4 * (c.cell + c.gap) + c.trackY);
        cc_.testMouse(WM_MOUSELEAVE, -40, -40);
    }});
    // Ползунок подробной панели «Звук» — та же общая логика: таблетка под курсором, стекло при зажатии, ручка идёт за
    // курсором (рисуется там, куда тянут) [M]
    auto dsl = std::make_shared<float>(0);
    S.push_back({300, [=]() mutable { cc_.testOpenDetail(ControlCenter::Id::Sound); }});
    S.push_back({900, [=]() mutable { cc_.testDetailSlider(WM_MOUSEMOVE, 0.6f); }});
    S.push_back({300, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-detail-slider-hover.png", nullptr);
        requestFrame();
    }});
    S.push_back({100, [=]() mutable {
        cc_.testDetailSlider(WM_LBUTTONDOWN, 0.6f);
        *dsl = cc_.testDetailSliderShown();
        cc_.testDetailSlider(WM_MOUSEMOVE, 0.3f);
        const float d = cc_.testDetailSliderShown() - *dsl; // ход ручки чуть больше хода курсора (полоса длиннее хода центра)
        check(d < -0.29f && d > -0.36f, "detail slider: the held knob follows the pointer (" + std::to_string(d) + ")");
    }});
    S.push_back({300, [=]() mutable {
        check(cc_.testDetailSliderGlass() > 0.95f, "detail slider: the held knob turns into glass");
        cc_.requestSnapshot(dir + L"cc-detail-slider-press.png", nullptr);
        requestFrame();
    }});
    S.push_back({100, [=]() mutable { cc_.testDetailSlider(WM_LBUTTONUP, 0.3f); }});
    S.push_back({400, [=]() mutable { check(cc_.testDetailSliderGlass() < 0.05f, "detail slider: the released knob is a pill again"); }});
    // «Громкость программ»: у каждой программы со звуком — тот же ползунок (за ручку, стекло, идёт за курсором)
    S.push_back({100, [=]() mutable {
        note("app volume rows: " + std::to_string(cc_.testAppCount()));
        if (!cc_.testAppSlider(WM_LBUTTONDOWN, 0.7f)) return note("no apps with sound — app volume check skipped");
        *dsl = cc_.testAppSliderShown();
        cc_.testAppSlider(WM_MOUSEMOVE, 0.2f);
        const float d = cc_.testAppSliderShown() - *dsl;
        check(d < -0.45f && d > -0.7f, "app volume: the held knob follows the pointer (" + std::to_string(d) + ")");
    }});
    S.push_back({300, [=]() mutable {
        if (cc_.testAppCount() == 0) return;
        check(cc_.testDetailSliderGlass() > 0.95f, "app volume: the held knob turns into glass");
        cc_.requestSnapshot(dir + L"cc-app-volume-press.png", nullptr);
        requestFrame();
    }});
    S.push_back({100, [=]() mutable { cc_.testAppSlider(WM_LBUTTONUP, 0.2f); }});
    S.push_back({400, [=]() mutable {
        if (cc_.testAppCount() > 0) check(cc_.testDetailSliderGlass() < 0.05f, "app volume: the released knob is a pill again");
        // Ход ползунка программы ровный: громкость ставится быстро (та же громкость — на слух ничего не меняется)
        const auto apps = audio_.apps();
        if (apps.empty()) return;
        LARGE_INTEGER f, t0, t1;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t0);
        for (int k = 0; k < 20; ++k) audio_.setAppVolume(apps.front().key, apps.front().volume);
        QueryPerformanceCounter(&t1);
        const double ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart / 20;
        char buf[96];
        snprintf(buf, sizeof(buf), "app volume: one change takes %.2f ms", ms);
        check(ms < 2.0, buf);
    }});
    // Значок Пункта управления из подробной панели возвращает к сетке, а не закрывает [M]
    S.push_back({300, [=]() mutable {
        check(cc_.detailOpen(), "detail is open before pressing the Control Center icon");
        if (!bars_.empty()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({90, [=]() mutable { // середина возврата: панель сжимается, плитка-источник уже с содержимым
        cc_.requestSnapshot(dir + L"cc-back-mid.png", nullptr);
        requestFrame();
    }});
    S.push_back({700, [=]() mutable {
        check(cc_.isOpen() && !cc_.detailOpen(), "Control Center icon returns from detail to grid");
        cc_.requestSnapshot(dir + L"cc-back.png", nullptr);
        requestFrame();
    }});
    // Свой набор модулей (без записи в user.json): раскладываются только они, панель становится ниже
    S.push_back({300, [=]() mutable {
        const SIZE full = cc_.sizePt();
        cc_.testSetModules(std::vector<std::string>{"wifi", "bluetooth", "focus", "sound"});
        check(cc_.testModuleCount() == 4, "Control Center lays out only the chosen modules");
        check(cc_.sizePt().cy < full.cy, "Control Center gets shorter without hidden modules");
        if (!bars_.empty() && cc_.isOpen()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({500, [=]() mutable {
        if (!bars_.empty() && !cc_.isOpen()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({800, [=]() mutable {
        check(cc_.isOpen(), "Control Center opens with a custom set of modules");
        cc_.requestSnapshot(dir + L"cc-custom.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        cc_.testSetModules(std::nullopt);
        if (!bars_.empty() && cc_.isOpen()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({400, [=]() mutable {
        // Настоящий щелчок мышью мог уже закрыть панель (клик мимо) — тогда сначала открываем снова
        if (!bars_.empty() && !cc_.isOpen()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({400, [=]() mutable {
        if (!bars_.empty()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({500, [=]() mutable {
        check(!cc_.isOpen(), "Control Center closes on second click");
        // Индикатор громкости Mac (у Пункта управления): «Остров» громкость не забирает — только в памяти
        cfg_.islandForTest().hudVolume = false;
        showVolumeHud();
    }});
    S.push_back({500, [=]() mutable {
        check(hud_.isOpen(), "volume HUD shows");
        hud_.requestSnapshot(dir + L"hud.png", nullptr);
        requestFrame();
    }});
    S.push_back({2000, [=]() mutable {
        check(!hud_.isOpen(), "volume HUD hides by itself");
        cfg_.islandForTest().hudVolume = true;
        showVolumeHud(); // теперь — в «Острове»
    }});
    S.push_back({400, [=]() mutable {
        check(!hud_.isOpen() && (!cfg_.theme().island.enabled || island_.view() == Island::View::Hud), "with the island, volume shows inside it");
        island_.testReset();
    }});

    section("tray");
    // 4г+. Полоса скрытых значков: наше окно трея — первое, шеврон, подсказка, закрепление (только в памяти —
    // user.json не трогаем). Клики по значкам не проверяем: они ушли бы настоящим программам пользователя
    S.push_back({200, [=]() mutable {
        trayCheck();
        check(!trayHost_.ensureFirst(), "our tray window is the one apps send their icons to");
        if (!bars_.empty()) toggleTrayPopup(bars_.front().get());
    }});
    S.push_back({900, [=]() mutable {
        check(trayPopup_.isOpen(), "chevron opens the hidden icons bar");
        int pinned = 0, hidden = 0;
        for (const TrayIcon& i : trayHost_.icons())
            if (i.shown()) ++(trayPins_.isPinned(i) ? pinned : hidden);
        note("tray icons: pinned " + std::to_string(pinned) + ", hidden " + std::to_string(hidden));
        for (const TrayIcon& i : trayHost_.icons())
            note("  " + narrow(i.key.substr(i.key.find_last_of(L'\\') + 1)) + "  '" + narrow(i.tip.substr(0, i.tip.find_first_of(L"\r\n"))) +
                 "'" + (i.hidden ? "  hidden-by-app" : "") + (!i.icon ? "  no-image" : i.standIn ? "  image-from-windows" : "") +
                 (trayPins_.isPinned(i) ? "  PINNED" : ""));
        check(trayPopup_.count() == hidden, "the bar shows exactly the hidden icons");
        trayPopup_.requestSnapshot(dir + L"tray-popup.png", nullptr);
        float x = 0, y = 0;
        if (trayPopup_.testCellCenter(0, x, y)) trayPopup_.testMouse(WM_MOUSEMOVE, x, y);
        requestFrame();
    }});
    S.push_back({1100, [=]() mutable {
        if (trayPopup_.count() > 0) {
            check(trayPopup_.testTooltipShown(), "hovering an icon shows its tooltip");
            trayPopup_.requestSnapshot(dir + L"tray-popup-tip.png", nullptr);
        }
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        // Ctrl+клик закрепляет: клавишу Ctrl самопроверке не нажать — вызываем то же действие напрямую
        if (trayPopup_.count() == 0) {
            note("tray: no hidden icons, pin check skipped");
            return;
        }
        const uint64_t uid = trayPopup_.testCellUid(0);
        const TrayIcon* icon = trayHost_.find(uid);
        if (!icon || !trayPopup_.onPin) return;
        const int before = trayPopup_.count();
        trayPopup_.onPin(*icon);
        check(trayPopup_.count() == before - 1, "Ctrl+click moves the icon into the menu bar");
        if (const TrayIcon* i = trayHost_.find(uid)) {
            trayPins_.setPinned(*i, false);
            trayLayoutChanged();
        }
        check(trayPopup_.count() == before, "unpinning puts it back into the bar");
    }});
    // Клик по значку трея доходит до программы: пробуем на значке самого TahoeShell (его меню), не трогая чужие
    S.push_back({300, [=]() mutable {
        for (int i = 0; i < trayPopup_.count(); ++i) {
            const TrayIcon* icon = trayHost_.find(trayPopup_.testCellUid(i));
            if (!icon || icon->pid != GetCurrentProcessId()) continue;
            float x = 0, y = 0;
            trayPopup_.testCellCenter(i, x, y);
            trayPopup_.testMouse(WM_LBUTTONDOWN, x, y);
            trayPopup_.testMouse(WM_LBUTTONUP, x, y);
            return;
        }
        note("tray: TahoeShell's own icon is not in the bar, click check skipped");
    }});
    S.push_back({500, [=]() mutable {
        bool ours = false;
        for (int i = 0; i < trayPopup_.count(); ++i)
            if (const TrayIcon* icon = trayHost_.find(trayPopup_.testCellUid(i)); icon && icon->pid == GetCurrentProcessId()) ours = true;
        if (ours) check(menus_.tracking(), "clicking a tray icon in the bar reaches its program (TahoeShell's menu opens)");
        menus_.closeAll(false);
    }});
    S.push_back({200, [=]() mutable {
        if (!bars_.empty()) toggleTrayPopup(bars_.front().get());
    }});
    S.push_back({600, [=]() mutable { check(!trayPopup_.isOpen(), "the bar closes on second chevron click"); }});

    section("tray-menu");
    // 4г++. Меню значка трея — нашим стеклом (platform/NativeMenus). «Программа» со значками в трее — отдельный процесс
    // (--test-tray-app, src/app/TestTrayApp.cpp): правый щелчок — её меню Win32 в нашем меню, выбор доходит до неё (её же
    // командой), Esc закрывает и её меню, пункт подменю, значок без меню — наше меню. Чужие программы не трогаем
    auto trayApp = std::make_shared<PROCESS_INFORMATION>();
    const std::wstring trayLog = dir + L"tray-app.log";
    auto readTrayLog = [trayLog]() {
        std::string s;
        FILE* f = nullptr;
        if (_wfopen_s(&f, trayLog.c_str(), L"r") == 0 && f) {
            char b[256];
            while (fgets(b, (int)sizeof(b), f)) s += b;
            fclose(f);
        }
        return s;
    };
    auto trayAppIcon = [this, trayApp](UINT id) -> const TrayIcon* {
        for (const TrayIcon& i : trayHost_.icons())
            if (trayApp->dwProcessId && i.pid == trayApp->dwProcessId && i.id == id) return &i;
        return nullptr;
    };
    // Как строка меню: нажатие и отпускание правой кнопки по значку справа вверху основного монитора
    auto rightClickTrayApp = [this, trayAppIcon](UINT id) {
        const TrayIcon* icon = trayAppIcon(id);
        if (!icon) return false;
        const RECT& m = dockMonitor_.rect;
        const RECT r{m.right - 320, m.top, m.right - 296, m.top + 24};
        const POINT at{(r.left + r.right) / 2, r.bottom};
        trayPress(bars_.empty() ? nullptr : bars_.front().get(), false, *icon, true, r);
        trayHost_.mouse(*icon, WM_RBUTTONDOWN, at);
        trayHost_.mouse(*icon, WM_RBUTTONUP, at);
        trayRelease(*icon, true);
        return true;
    };
    auto isPinItem = [](const MenuItem& m) { return m.title == L"Убрать из строки меню" || m.title == L"Показать в строке меню"; };
    S.push_back({200, [=]() mutable {
        wchar_t exe[MAX_PATH * 2] = {};
        GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --test-tray-app \"" + trayLog + L"\"";
        STARTUPINFOW si{sizeof(si)};
        check(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, trayApp.get()) != FALSE,
              "test tray app started (separate process, like a real program)");
    }});
    S.push_back({1500, [=]() mutable {
        check(trayAppIcon(1) && trayAppIcon(2) && trayAppIcon(3), "its three icons reached our tray");
        check(rightClickTrayApp(1), "right click on its icon");
    }});
    S.push_back({900, [=]() mutable {
        MenuPanel* p = menus_.panelAt(0);
        check(menus_.tracking() && p, "right click shows the app's own menu in our glass menu");
        const bool full = p && p->count() >= 9;
        if (p) {
            std::string titles;
            for (int i = 0; i < p->count(); ++i) {
                const MenuItem& it = p->item(i);
                titles += (it.separator ? std::string("—") : narrow(it.title)) + (it.enabled ? "" : " (grey)") + (it.checked ? " (✓)" : "") + " | ";
            }
            note("items: " + titles);
        }
        check(full && p->item(0).title == L"Открыть окно" && !p->item(0).shortcut.empty(),
              "…first item with its shortcut, without the & mnemonic");
        if (full) note("shortcut shown as: " + narrow(p->item(0).shortcut));
        check(full && !p->item(1).enabled && p->item(2).separator, "…grey item stays grey, separators where the app put them");
        check(full && p->item(3).children.size() == 2, "…submenu filled the way the app fills it (WM_INITMENUPOPUP)");
        check(full && p->item(4).checked && p->item(6).title == L"Выход…", "…checkmark and the one-character ellipsis");
        check(full && p->item(p->count() - 2).separator && isPinItem(p->item(p->count() - 1)), "…and our item to take the icon out of the menu bar");
        shoot(L"tray-menu", "m");
    }});
    S.push_back({400, [=]() mutable {
        menus_.testKey(VK_DOWN);
        menus_.testKey(VK_RETURN);
    }});
    S.push_back({1000, [=]() mutable {
        check(readTrayLog().find("returned 101") != std::string::npos, "choosing an item runs the app's own command (TrackPopupMenu returned it)");
        check(!menus_.tracking(), "…and our menu closes");
        rightClickTrayApp(1);
    }});
    S.push_back({900, [=]() mutable {
        check(menus_.tracking(), "the next right click opens it again");
        menus_.testKey(VK_ESCAPE);
    }});
    S.push_back({800, [=]() mutable {
        check(readTrayLog().find("returned 0") != std::string::npos, "Esc closes the app's hidden menu too (nothing chosen)");
        rightClickTrayApp(1);
    }});
    // Подменю: ↓ — первый пункт, ↓ — «Подменю» (серый пункт и разделитель пропускаются), → — открыть, ↓ — «Под-два»
    S.push_back({900, [=]() mutable {
        for (DWORD vk : {(DWORD)VK_DOWN, (DWORD)VK_DOWN, (DWORD)VK_RIGHT}) menus_.testKey(vk);
    }});
    S.push_back({500, [=]() mutable {
        check(menus_.depth() == 2, "its submenu opens in our menu");
        shoot(L"tray-submenu", "ms");
        menus_.testKey(VK_DOWN);
        menus_.testKey(VK_RETURN);
    }});
    S.push_back({1300, [=]() mutable {
        check(readTrayLog().find("returned 202") != std::string::npos, "an item of a submenu runs the app's command (its own submenu opened on the way)");
        rightClickTrayApp(2);
    }});
    S.push_back({1400, [=]() mutable {
        MenuPanel* p = menus_.panelAt(0);
        check(menus_.tracking() && p && p->count() == 3 && isPinItem(p->item(2)),
              "an icon whose app shows no menu gets our own (open the app, take the icon out)");
        if (p && p->count() > 0) note("first item: " + narrow(p->item(0).title));
        shoot(L"tray-menu-silent", "m");
        menus_.closeAll(false);
    }});
    // Правый щелчок в полосе под шевроном. [M] Пользователь: «закрывает раскрытый трей и остаётся менюшка с функциями
    // приложений» — меню программ отдают фокус прежнему окну (браузеру), полоса закрывалась от смены активного окна.
    // Теперь полоса держится, пока открыто меню значка, и закрывается вместе с ним
    auto countIn = [](const std::string& s, const char* what) {
        int n = 0;
        for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + 1)) ++n;
        return n;
    };
    auto returned101 = std::make_shared<int>(0);
    auto rightClickInBar = [this, trayAppIcon](UINT id) {
        const TrayIcon* icon = trayAppIcon(id);
        if (!icon || bars_.empty()) return false;
        if (!trayPopup_.isOpen()) toggleTrayPopup(bars_.front().get());
        const RECT c = trayPopup_.contentRect();
        const RECT r{c.left + 8, c.top + 4, c.left + 32, c.top + 28};
        const POINT at{(r.left + r.right) / 2, r.bottom};
        trayPress(nullptr, true, *icon, true, r);
        trayHost_.mouse(*icon, WM_RBUTTONDOWN, at);
        trayHost_.mouse(*icon, WM_RBUTTONUP, at);
        trayRelease(*icon, true);
        return true;
    };
    S.push_back({300, [=]() mutable {
        *returned101 = countIn(readTrayLog(), "returned 101");
        check(rightClickInBar(1), "right click on its icon in the hidden icons bar");
    }});
    S.push_back({900, [=]() mutable {
        check(menus_.tracking() && trayPopup_.isOpen(), "the bar: its menu shows as ours, the bar stays open");
        // Как меню программы, вернувшее фокус браузеру: активным стало обычное окно другой программы
        const RECT& mr = dockMonitor_.rect;
        HWND other = CreateWindowExW(WS_EX_NOACTIVATE, L"TahoeShell.TestWindow", L"Другое окно", WS_OVERLAPPEDWINDOW, mr.left + 300,
                                     mr.top + 300, 400, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ShowWindow(other, SW_SHOWNOACTIVATE);
        if (tracker_.onForeground) tracker_.onForeground(other);
        check(trayPopup_.isOpen() && menus_.tracking(), "…another window becoming active closes neither the bar nor the menu");
        shoot(L"tray-bar-menu", "m");
        DestroyWindow(other);
        menus_.testKey(VK_DOWN);
        menus_.testKey(VK_RETURN);
    }});
    S.push_back({1000, [=]() mutable {
        check(countIn(readTrayLog(), "returned 101") > *returned101, "…choosing an item runs the app's command");
        check(!menus_.tracking() && !trayPopup_.isOpen(), "…and the bar closes together with the menu");
        check(rightClickInBar(3), "an old-protocol icon (no NIM_SETVERSION, menu without SetForegroundWindow) in the bar");
    }});
    S.push_back({900, [=]() mutable {
        MenuPanel* p = menus_.panelAt(0);
        check(menus_.tracking() && p && p->count() >= 9 && p->item(0).title == L"Открыть окно",
              "…its menu (WM_RBUTTONUP, old format) shows as ours with all items");
        trayPopup_.hide();
    }});
    S.push_back({900, [=]() mutable {
        check(!menus_.tracking(), "…the bar closing closes its icon menu too");
        check(readTrayLog().find("returned3 0") != std::string::npos, "…and the app's hidden menu (nothing chosen)");
        if (HWND w = FindWindowW(L"TahoeShell.TestTrayApp", nullptr)) PostMessageW(w, WM_CLOSE, 0, 0);
    }});
    S.push_back({900, [=]() mutable {
        if (trayApp->hProcess) {
            WaitForSingleObject(trayApp->hProcess, 2000);
            CloseHandle(trayApp->hProcess);
            CloseHandle(trayApp->hThread);
            trayApp->hProcess = nullptr;
        }
        trayCheck();
        check(!trayAppIcon(1) && !trayAppIcon(2) && !trayAppIcon(3), "the app's icons leave with it");
    }});

    section("tray-foreign");
    // 4г+++. Меню не Win32 настоящих программ (platform/ForeignMenu): Discord (Electron), Steam (CEF), EarTrumpet (WPF) —
    // если они запущены. Их меню — нашим стеклом, своё на экране не появляется и закрывается, пустая область с окна их
    // меню снимается; у Steam выбирается «Friends» (окно друзей и так открыто — только выходит вперёд). Остальное не жмём
    auto foreignIcon = [this](const wchar_t* exe) -> const TrayIcon* {
        for (const TrayIcon& i : trayHost_.icons()) {
            const size_t slash = i.exePath.find_last_of(L'\\');
            if (i.shown() && i.callback && _wcsicmp(i.exePath.c_str() + (slash == std::wstring::npos ? 0 : slash + 1), exe) == 0) return &i;
        }
        return nullptr;
    };
    auto rightClickIcon = [this](const TrayIcon& icon) {
        const RECT& m = dockMonitor_.rect;
        const RECT r{m.right - 320, m.top, m.right - 296, m.top + 24};
        const POINT at{(r.left + r.right) / 2, r.bottom};
        trayPress(bars_.empty() ? nullptr : bars_.front().get(), false, icon, true, r);
        trayHost_.mouse(icon, WM_RBUTTONDOWN, at);
        trayHost_.mouse(icon, WM_RBUTTONUP, at);
        trayRelease(icon, true);
    };
    auto foreignShown = std::make_shared<int>(0);
    for (const wchar_t* exe : {L"discord.exe", L"steam.exe", L"eartrumpet.exe"}) {
        const std::string name = narrow(exe);
        S.push_back({300, [=]() mutable {
            menus_.closeAll(false);
            if (const TrayIcon* icon = foreignIcon(exe)) rightClickIcon(*icon);
            else note(name + " is not running — skipped");
        }});
        S.push_back({1500, [=]() mutable {
            if (!foreignIcon(exe)) return;
            MenuPanel* p = menus_.panelAt(0);
            std::string titles;
            for (int i = 0; p && i < p->count(); ++i) {
                const MenuItem& it = p->item(i);
                titles += (it.separator ? std::string("—") : narrow(it.title)) + (it.enabled ? "" : " (grey)") + (it.checked ? " (✓)" : "") + " | ";
            }
            note(name + " items: " + titles);
            check(menus_.tracking() && p && p->count() >= 3, name + ": its menu shows as our glass menu");
            ++*foreignShown;
            shoot(L"tray-foreign-" + std::wstring(exe), "m");
        }});
        S.push_back({100, [=]() mutable {
            if (!foreignIcon(exe) || !menus_.tracking()) return;
            // Steam: «Friends» — стрелками до него и Enter, как с клавиатуры
            MenuPanel* p = menus_.panelAt(0);
            int downs = 0, at = -1;
            for (int i = 0; p && i < p->count() && at < 0; ++i) {
                if (p->item(i).selectable()) ++downs;
                if (p->item(i).title == L"Friends") at = i;
            }
            if (name == "steam.exe" && at >= 0) {
                for (int i = 0; i < downs; ++i) menus_.testKey(VK_DOWN);
                menus_.testKey(VK_RETURN);
            } else {
                menus_.testKey(VK_ESCAPE);
            }
        }});
        S.push_back({1600, [=]() mutable {
            if (!foreignIcon(exe)) return;
            check(!menus_.tracking(), name + ": our menu closes");
            check(nativeMenus_.testConcealed() == 0, name + ": its own menu is closed and visible again for the next time (region removed)");
            if (name == "steam.exe") check(nativeMenus_.testChosen() > 0, "steam.exe: choosing «Friends» runs Steam's own item (menu reopened hidden, Invoke)");
        }});
    }
    S.push_back({100, [=]() mutable { note("apps with a non-Win32 tray menu checked: " + std::to_string(*foreignShown)); }});
    // Все остальные значки трея этого ПК (пользователь: «на некоторых программах правая кнопка не показывает меню»):
    // правый щелчок из полосы под шевроном, что показалось — в журнал; меню закрывается Esc (наше — нашей клавишей,
    // меню программы, показанное как есть, — Esc его окну). Пункты не выбираются, программы не закрываются
    auto survey = std::make_shared<std::vector<uint64_t>>();
    auto surveyIcon = [this](uint64_t uid) { return trayHost_.find(uid); };
    S.push_back({200, [=]() mutable {
        survey->clear();
        for (const TrayIcon& i : trayHost_.icons()) {
            const size_t slash = i.exePath.find_last_of(L'\\');
            const std::wstring exe = i.exePath.substr(slash == std::wstring::npos ? 0 : slash + 1);
            if (!i.shown() || i.pid == GetCurrentProcessId() || exe == L"tahoeshell.exe" || exe == L"discord.exe" ||
                exe == L"steam.exe" || exe == L"eartrumpet.exe")
                continue;
            survey->push_back(i.uid);
        }
        note("other tray icons to right-click: " + std::to_string(survey->size()));
    }});
    constexpr int kSurveyMax = 16;
    auto surveyMenus = std::make_shared<int>(0);
    for (int k = 0; k < kSurveyMax; ++k) {
        S.push_back({300, [=]() mutable {
            if (k >= (int)survey->size() || bars_.empty()) return;
            const TrayIcon* icon = surveyIcon((*survey)[k]);
            if (!icon) return;
            menus_.closeAll(false);
            if (!trayPopup_.isOpen()) toggleTrayPopup(bars_.front().get());
            const RECT c = trayPopup_.contentRect();
            const RECT r{c.left + 8, c.top + 4, c.left + 32, c.top + 28};
            const POINT at{(r.left + r.right) / 2, r.bottom};
            trayPress(nullptr, true, *icon, true, r);
            trayHost_.mouse(*icon, WM_RBUTTONDOWN, at);
            trayHost_.mouse(*icon, WM_RBUTTONUP, at);
            trayRelease(*icon, true);
        }});
        S.push_back({1500, [=]() mutable {
            if (k >= (int)survey->size()) return;
            const TrayIcon* icon = surveyIcon((*survey)[k]);
            if (!icon) return;
            const size_t slash = icon->exePath.find_last_of(L'\\');
            const std::string name = narrow(icon->exePath.substr(slash == std::wstring::npos ? 0 : slash + 1)) + " '" +
                                     narrow(icon->tip.substr(0, icon->tip.find_first_of(L"\r\n"))) + "'";
            MenuPanel* p = menus_.panelAt(0);
            if (menus_.tracking() && p) {
                std::string titles;
                for (int i = 0; i < p->count(); ++i) {
                    const MenuItem& it = p->item(i);
                    titles += (it.separator ? std::string("—") : narrow(it.title)) + (it.enabled ? "" : " (grey)") + " | ";
                }
                note(name + ": our menu — " + titles);
                ++*surveyMenus;
                check(trayPopup_.isOpen(), name + ": the bar stays open while its menu is open");
                menus_.testKey(VK_ESCAPE);
                return;
            }
            // Меню программы как есть (нарисовано ей, от администратора, Qt) — Esc его окну
            HWND fg = GetForegroundWindow();
            DWORD pid = 0;
            if (fg) GetWindowThreadProcessId(fg, &pid);
            HWND menu = FindWindowW(L"#32768", nullptr);
            DWORD menuPid = 0;
            if (menu) GetWindowThreadProcessId(menu, &menuPid);
            if (menu && IsWindowVisible(menu) && menuPid == icon->pid) {
                note(name + ": its own Win32 menu shown as is");
                PostMessageW(menu, WM_KEYDOWN, VK_ESCAPE, 0);
                PostMessageW(menu, WM_KEYUP, VK_ESCAPE, 0);
            } else if (fg && pid == icon->pid) {
                wchar_t cls[64] = L"";
                GetClassNameW(fg, cls, 64);
                note(name + ": its own window/menu is active [" + narrow(cls) + "]");
                const LONG st = GetWindowLongW(fg, GWL_STYLE);
                if ((st & WS_POPUP) && (st & WS_CAPTION) != WS_CAPTION) {
                    PostMessageW(fg, WM_KEYDOWN, VK_ESCAPE, 0);
                    PostMessageW(fg, WM_KEYUP, VK_ESCAPE, 0);
                }
            } else {
                note(name + ": no menu seen (app quiet, elevated or its menu is elsewhere)");
            }
        }});
        S.push_back({700, [=]() mutable {
            if (k >= (int)survey->size()) return;
            check(!menus_.tracking(), "survey " + std::to_string(k) + ": our menu closes");
        }});
    }
    S.push_back({1600, [=]() mutable {
        if (trayPopup_.isOpen()) trayPopup_.hide();
        note("other tray icons whose menu showed as ours: " + std::to_string(*surveyMenus) + " of " + std::to_string(survey->size()));
        check(nativeMenus_.testConcealed() == 0, "after the survey no app menu stays hidden (regions removed)");
    }});

    section("taskbar");
    // [M] Бета-тестер: Windows «откатывает» автоскрытие панели задач — спрятанная панель снова держит место внизу, и
    // строка меню и Dock ломаются. Выключаем его, как «Параметры» Windows, — оболочка должна сразу включить его снова,
    // и рабочая область — вернуться
    auto workBefore = std::make_shared<RECT>();
    S.push_back({200, [=]() mutable {
        if (!taskbar_.hidden()) {
            note("the taskbar is not hidden by this instance - skipped");
            return;
        }
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(dockMonitor_.handle, &mi);
        *workBefore = mi.rcWork;
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = TrayHost::explorerTray();
        abd.lParam = ABS_ALWAYSONTOP;
        SHAppBarMessage(ABM_SETSTATE, &abd);
    }});
    S.push_back({1500, [=]() mutable {
        if (!taskbar_.hidden()) return;
        APPBARDATA abd{sizeof(abd)};
        const bool on = (SHAppBarMessage(ABM_GETSTATE, &abd) & ABS_AUTOHIDE) != 0;
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(dockMonitor_.handle, &mi);
        note("work area bottom: before " + std::to_string(workBefore->bottom) + ", now " + std::to_string(mi.rcWork.bottom));
        check(on, "Windows turned taskbar auto-hide off - the shell turns it on again");
        check(mi.rcWork.bottom == workBefore->bottom, "…and the hidden taskbar holds no space at the bottom again");
        if (!on) { // не вышло — вернуть как было, не оставлять пользователю панель без автоскрытия
            abd.hWnd = TrayHost::explorerTray();
            abd.lParam = ABS_AUTOHIDE;
            SHAppBarMessage(ABM_SETSTATE, &abd);
        }
    }});

    section("appbar");
    // 4г+++. Резерв места строки меню у Проводника (AppBar). [M] Второй ПК пользователя: «окна открываются до края
    // экрана, а не до строки меню — браузер не свернуть, вкладки не нажать». Резерв живёт в Проводнике и пропадает после
    // его перезапуска. Здесь его отнимаем сами (ABM_REMOVE за Проводник), разворачиваем окно во весь экран — и оболочка
    // должна встать обратно и подвинуть развёрнутое окно под строку меню
    auto workTop = [this]() -> LONG {
        MONITORINFO mi{sizeof(mi)};
        return !bars_.empty() && GetMonitorInfoW(bars_.front()->monitor().handle, &mi) ? mi.rcWork.top - mi.rcMonitor.top : -1;
    };
    auto barHeight = [this]() -> LONG { return bars_.empty() ? 0 : bars_.front()->screenBottom() - bars_.front()->monitor().rect.top; };
    S.push_back({300, [=]() mutable {
        if (bars_.empty()) return;
        // Каждый монитор: строка меню держит своё место (второй монитор тоже — там Проводник «принимал» резерв молча)
        for (auto& b : bars_) {
            MONITORINFO mi{sizeof(mi)};
            GetMonitorInfoW(b->monitor().handle, &mi);
            const LONG top = mi.rcWork.top - mi.rcMonitor.top, h = b->screenBottom() - b->monitor().rect.top;
            note("monitor " + narrow(b->monitor().device) + ": work area top " + std::to_string(top) + ", bar " + std::to_string(h) +
                 ", bottom " + std::to_string(mi.rcMonitor.bottom - mi.rcWork.bottom));
            check(top >= h, "the work area starts below the menu bar on " + narrow(b->monitor().device));
        }
        AppBar::suspendVerifyForTest(true);
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = bars_.front()->testAppBarWindow();
        // Как в AppBar::remove, на время запроса первым должно быть окно трея Проводника.
        // Иначе снятие резерва иногда ещё не применено к моменту замера rcWork.
        check(IsWindow(abd.hWnd), "the reservation is attached to a live AppBar window");
        TrayHost::ExplorerFirst explorerFirst;
        SHAppBarMessage(ABM_REMOVE, &abd); // результат проверяем ниже по рабочей области
    }});
    S.push_back({500, [=]() mutable {
        if (bars_.empty()) return;
        const auto top = workTop();
        note("work area top after explorer forgot the bar: " + std::to_string(top));
        check(top >= 0 && top < barHeight(), "…without the reservation windows would reach the top edge (the reported bug)");
        const RECT& mr = bars_.front()->monitor().rect;
        testWindow_ = CreateWindowExW(0, L"TahoeShell.TestWindow", L"Тестовое окно TahoeShell", WS_OVERLAPPEDWINDOW, mr.left + 200,
                                      mr.top + 200, 600, 400, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ShowWindow(testWindow_, SW_SHOWMAXIMIZED);
    }});
    S.push_back({400, [=]() mutable {
        RECT r{};
        if (testWindow_) GetWindowRect(testWindow_, &r);
        note("maximized window top (no reservation): " + std::to_string(r.top - (bars_.empty() ? 0 : bars_.front()->monitor().rect.top)));
        AppBar::suspendVerifyForTest(false);
        AppBar::verifyAll("self-test");
    }});
    S.push_back({900, [=]() mutable {
        if (bars_.empty()) return;
        check(workTop() >= barHeight(), "the shell notices and takes its strip back");
        RECT r{}, vis{};
        if (testWindow_) {
            GetWindowRect(testWindow_, &r);
            if (FAILED(DwmGetWindowAttribute(testWindow_, DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis)))) vis = r;
        }
        const LONG top = vis.top - bars_.front()->monitor().rect.top;
        note("maximized window visible top after repair: " + std::to_string(top));
        check(testWindow_ && IsZoomed(testWindow_) && top >= barHeight(), "…and the already maximized window moves below the menu bar");
        if (testWindow_) DestroyWindow(testWindow_);
        testWindow_ = nullptr;
    }});

    section("window-fit");
    // 4г++++. Окна программ не заходят под строку меню (platform/WindowFit). [M] «Не на моём ПК: программа во весь экран
    // заходит за верхнюю панель — не навестись и не закрыть». Окно отдельного процесса (--test-window, как настоящая
    // программа): открылось под строкой — сдвигается вниз; разворачивается на весь монитор мимо рабочей области (как окна
    // WPF без рамки Windows) — встаёт под строку
    auto fitApp = std::make_shared<PROCESS_INFORMATION>();
    auto fitWindow = [fitApp]() -> HWND {
        HWND h = nullptr;
        while ((h = FindWindowExW(nullptr, h, L"TahoeShell.FitTestWindow", nullptr)) != nullptr) {
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == fitApp->dwProcessId) return h;
        }
        return nullptr;
    };
    auto visibleTop = [this](HWND h) -> LONG {
        RECT vis{};
        if (!h || FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis)))) return -1000;
        return bars_.empty() ? vis.top : vis.top - bars_.front()->monitor().rect.top;
    };
    S.push_back({200, [=]() mutable {
        if (bars_.empty()) return;
        const RECT& mr = bars_.front()->monitor().rect;
        wchar_t exe[MAX_PATH * 2] = {};
        GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --test-window " + std::to_wstring(mr.left + 260) + L" " + std::to_wstring(mr.top + 2) +
                           L" 640 420 fullmax";
        STARTUPINFOW si{sizeof(si)};
        check(CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, fitApp.get()) != FALSE,
              "test window app started (separate process)");
    }});
    S.push_back({1200, [=]() mutable {
        HWND h = fitWindow();
        note("window opened at the top edge, visible top now " + std::to_string(visibleTop(h)) + ", bar " + std::to_string(barHeight()));
        check(h && visibleTop(h) >= barHeight(), "a window that opened under the menu bar moves below it");
        if (h) ShowWindowAsync(h, SW_MAXIMIZE);
    }});
    S.push_back({1000, [=]() mutable {
        HWND h = fitWindow();
        RECT r{};
        if (h) GetWindowRect(h, &r);
        note("maximized over the whole monitor: visible top " + std::to_string(visibleTop(h)) + ", zoomed " + std::to_string(h && IsZoomed(h)));
        check(h && IsZoomed(h) && visibleTop(h) >= barHeight(), "a window maximized over the whole monitor is fitted below the menu bar");
        if (h) PostMessageW(h, WM_CLOSE, 0, 0);
    }});
    S.push_back({400, [=]() mutable {
        if (fitApp->hProcess) {
            if (WaitForSingleObject(fitApp->hProcess, 500) != WAIT_OBJECT_0) TerminateProcess(fitApp->hProcess, 0);
            CloseHandle(fitApp->hProcess);
            CloseHandle(fitApp->hThread);
            fitApp->hProcess = nullptr;
        }
    }});

    section("jumplist");
    // 4в++. Списки переходов программ (platform/JumpLists) — пункты программы в меню её значка в Dock. Тестовый список
    // создаёт сам Windows — так же, как программы (ICustomDestinationList: задачи и свой раздел), читаем его своим
    // разбором (сумма имени файла, формат, ярлыки) и удаляем
    S.push_back({200, [=]() mutable {
        const wchar_t* appId = L"TahoeShell.SelfTest.JumpList";
        wchar_t exe[MAX_PATH * 2] = {};
        GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
        ComPtr<ICustomDestinationList> list;
        ComPtr<IObjectCollection> tasks, links;
        bool made = SUCCEEDED(CoCreateInstance(CLSID_DestinationList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&list))) &&
                    SUCCEEDED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&tasks))) &&
                    SUCCEEDED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&links)));
        auto link = [&](const wchar_t* title, const wchar_t* args) -> ComPtr<IShellLinkW> {
            ComPtr<IShellLinkW> l;
            ComPtr<IPropertyStore> ps;
            if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&l))) || FAILED(l.As(&ps))) return nullptr;
            l->SetPath(exe);
            l->SetArguments(args);
            PROPVARIANT v;
            InitPropVariantFromString(title, &v);
            ps->SetValue(PKEY_Title, v);
            PropVariantClear(&v);
            ps->Commit();
            return l;
        };
        if (made) {
            list->SetAppID(appId);
            UINT slots = 0;
            ComPtr<IObjectArray> removed;
            made = SUCCEEDED(list->BeginList(&slots, IID_PPV_ARGS(&removed)));
            for (auto [t, a] : {std::pair{L"Новое окно", L"--jump new"}, std::pair{L"Новое тестовое окно...", L"--jump private"}})
                if (auto l = link(t, a)) tasks->AddObject(l.Get());
            if (auto l = link(L"Пример раздела", L"--jump section")) links->AddObject(l.Get());
            ComPtr<IObjectArray> ta, la;
            tasks.As(&ta);
            links.As(&la);
            made = made && SUCCEEDED(list->AddUserTasks(ta.Get())) && SUCCEEDED(list->AppendCategory(L"Тестовый раздел", la.Get())) &&
                   SUCCEEDED(list->CommitList());
        }
        check(made, "Windows writes a test jump list (ICustomDestinationList, as programs do)");
        const JumpList jl = jumplist::read({appId}, L"");
        note("file " + narrow(jumplist::fileNameFor(appId)) + ": tasks " + std::to_string(jl.tasks.size()) + ", sections " +
             std::to_string(jl.categories.size()));
        check(jl.tasks.size() == 2 && jl.tasks[0].title == L"Новое окно" && jl.tasks[0].args == L"--jump new" &&
                  _wcsicmp(jl.tasks[0].path.c_str(), exe) == 0,
              "…we find it by the app id and read its tasks: title, program, arguments");
        check(jl.categories.size() == 1 && jl.categories[0].title == L"Тестовый раздел" && jl.categories[0].items.size() == 1 &&
                  jl.categories[0].items[0].title == L"Пример раздела",
              "…and the program's own section");
        if (list) list->DeleteList(appId);
        check(jumplist::read({appId}, L"").empty(), "…and it is gone once the program deletes it");
        // Меню значка настоящей программы с таким списком (Chrome, Zen, Claude, Discord…) — снимок, если она есть в Dock
        auto t = dock_.testInfo();
        for (size_t k = 0; k < t.names.size(); ++k)
            for (const wchar_t* name : {L"Zen", L"Google Chrome", L"Chrome", L"Claude", L"Discord"})
                if (t.names[k] == name) {
                    dock_.testMouse(WM_RBUTTONUP, (t.icons[k].cx() - t.platter.x) / t.platter.w);
                    note("opened the Dock menu of " + narrow(name));
                    return;
                }
    }});
    S.push_back({500, [=]() mutable {
        if (MenuPanel* p = menus_.panelAt(0)) {
            std::string titles;
            for (int i = 0; i < p->count(); ++i) titles += (p->item(i).separator ? std::string("—") : narrow(p->item(i).title)) +
                                                           (p->item(i).hasSubmenu() ? " ›" : "") + " | ";
            note("its menu: " + titles);
            shoot(L"dock-jumplist", "m");
        }
    }});
    S.push_back({300, [=]() mutable { menus_.closeAll(false); }});

    section("dock-settings-menu");
    // 4в+. Меню Dock: правый клик по разделителю
    S.push_back({200, [=]() mutable {
        auto t = dock_.testInfo();
        for (size_t k = 0; k < t.names.size(); ++k)
            if (t.names[k] == L"|") dock_.testMouse(WM_RBUTTONUP, (t.icons[k].cx() - t.platter.x) / t.platter.w);
    }});
    S.push_back({500, [=]() mutable {
        check(menus_.tracking(), "right click on the separator opens the Dock menu");
        shoot(L"dock-settings-menu", "m");
    }});
    S.push_back({300, [=]() mutable { menus_.closeAll(false); }});

    section("dock-adopt");
    // Окно, свёрнутое мимо Dock (здесь — показано сразу свёрнутым, как главное окно Steam из трея): через App::kAdoptMs —
    // миниатюра без кадра (карточка со значком программы); развернули — миниатюра уходит. [M] Пользователь: у Steam
    // главное окно свёрнуто, открыт список друзей — «программу через Dock не открыть»
    auto adoptBase = std::make_shared<int>(0);
    S.push_back({200, [=]() mutable {
        const RECT& mr = dockMonitor_.rect;
        *adoptBase = dock_.testInfo().windowItems;
        testWindow_ = CreateWindowExW(0, L"TahoeShell.TestWindow", L"Тестовое окно TahoeShell", WS_OVERLAPPEDWINDOW, mr.left + 300,
                                      mr.top + 200, 720, 450, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ShowWindow(testWindow_, SW_SHOWMINNOACTIVE);
    }});
    S.push_back({2300, [=]() mutable {
        note("window thumbnails: " + std::to_string(*adoptBase) + " -> " + std::to_string(dock_.testInfo().windowItems));
        // Не меньше одной: свёрнутые окна пользователя получают карточки тем же порядком
        check(testWindow_ && IsIconic(testWindow_) && dock_.ownsWindow(testWindow_) && dock_.testInfo().windowItems >= *adoptBase + 1,
              "a window minimized past the Dock gets its thumbnail (no picture: a window card with the app icon)");
        shoot(L"dock-adopted", "d");
        activateWindow(testWindow_);
    }});
    S.push_back({1200, [=]() mutable {
        check(testWindow_ && !IsIconic(testWindow_), "clicking it restores the window");
        check(!dock_.ownsWindow(testWindow_), "…and the thumbnail leaves the Dock");
        if (testWindow_) DestroyWindow(testWindow_);
        testWindow_ = nullptr;
    }});
    // [M] Программа просит внимания из фона (FlashWindowEx — так мигает и запрос UAC, оставшийся позади): значок подпрыгивает,
    // даже если окно мигнуло сразу, как появилось (его ещё нет в Dock), и перестаёт, когда окно вышло вперёд
    auto flashItem = [this](HWND w) {
        const int i = dock_.testItemWithWindow(w, false);
        const auto t = dock_.testInfo();
        return std::pair{i, i >= 0 && i < (int)t.attention.size() && t.attention[(size_t)i]};
    };
    S.push_back({200, [=]() mutable {
        const RECT& mr = dockMonitor_.rect;
        testWindow_ = CreateWindowExW(0, L"TahoeShell.TestWindow", L"Тестовое окно TahoeShell", WS_OVERLAPPEDWINDOW, mr.left + 300,
                                      mr.top + 200, 720, 450, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ShowWindow(testWindow_, SW_SHOWNOACTIVATE);
        FLASHWINFO fi{sizeof(fi), testWindow_, FLASHW_ALL | FLASHW_TIMERNOFG, 0, 0};
        FlashWindowEx(&fi);
    }});
    S.push_back({700, [=]() mutable {
        const auto [i, bouncing] = flashItem(testWindow_);
        note("flashing window: item " + std::to_string(i) + (GetForegroundWindow() == testWindow_ ? " (it is in front!)" : ""));
        check(i >= 0, "a window flashing from the background is in the Dock");
        check(bouncing, "…its icon bounces for attention (flashed right as it appeared)");
        activateWindow(testWindow_);
    }});
    S.push_back({1500, [=]() mutable {
        check(!flashItem(testWindow_).second, "…and stops bouncing once the window is in front");
        if (testWindow_) DestroyWindow(testWindow_);
        testWindow_ = nullptr;
    }});

    section("genie");
    // 4г+. Сворачивание окна «в Dock»: своё тестовое окно → миниатюра справа → развернуть → миниатюра исчезла
    S.push_back({200, [=]() mutable {
        HINSTANCE inst = GetModuleHandleW(nullptr);
        // Окно частично под Dock: стекло должно показать его сквозь себя (составной фон)
        const RECT& mr = dockMonitor_.rect;
        testWindow_ = CreateWindowExW(0, L"TahoeShell.TestWindow", L"Тестовое окно TahoeShell", WS_OVERLAPPEDWINDOW,
                                      (mr.left + mr.right) / 2 - 420, mr.bottom - 330, 640, 420, nullptr, nullptr, inst, nullptr);
        ShowWindow(testWindow_, SW_SHOW);
        UpdateWindow(testWindow_);
    }});
    // Миниатюры уже свёрнутых окон пользователя — точка отсчёта (проверяем, что добавилась ровно одна и ушла)
    auto baseThumbs = std::make_shared<int>(0);
    S.push_back({900, [=]() mutable {
        *baseThumbs = dock_.testInfo().windowItems;
        note("window thumbnails before minimizing: " + std::to_string(*baseThumbs));
        shoot(L"window-under-dock", "d");
    }});
    // [M] Dock (и «Джинн» сразу под ним) выпал из слоя «поверх всех» под обычные окна — «Джинн» играл за окнами (запись
    // пользователя 27.10.2026). Смена активного окна и начало «Джинна» возвращают его наверх (Dock::keepOnTop)
    S.push_back({200, [=]() mutable {
        auto aboveNormal = [](HWND h) {
            for (HWND p = GetWindow(h, GW_HWNDPREV); p; p = GetWindow(p, GW_HWNDPREV))
                if (IsWindowVisible(p) && !(GetWindowLongW(p, GWL_EXSTYLE) & WS_EX_TOPMOST)) return false;
            return true;
        };
        const HWND v = dock_.visualWindow();
        SetWindowPos(v, testWindow_, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        check(!aboveNormal(v), "Dock pushed under an ordinary window (as something outside did)");
        check(dock_.keepOnTop() && aboveNormal(v), "…keepOnTop puts it back above ordinary windows");
        check(!dock_.keepOnTop(), "…and does nothing when the Dock is already on top");
    }});
    // Кадр окна под Dock будит стекло сразу (прокрутка и видео под ним — без задержки). Кадры рабочего стола (живые
    // обои отдают весь экран каждый кадр) будят его, только если под стеклом правда что-то изменилось: тестовое окно
    // на время сверяется, как рабочий стол, — тот же рисунок стекло не будит, другой цвет — перерисовывает. Окно на это
    // время — во всю ширину под Dock: под стеклом нет ни обоев, ни других окон, и отпечаток меняет только оно. Считаются
    // сверки области Dock: перерисовки стекла от других окон (они тоже обновляются) на них не влияют
    const bool noCaptures = Backdrop::wallpaperOverridden();
    auto dockRenders = std::make_shared<unsigned>(0);
    auto sig = std::make_shared<Backdrop::RegionStats>();
    auto dockSig = [this] {
        Backdrop* b = backdropFor(dockMonitor_.handle);
        return b ? b->regionStats(dock_.testInfo().backdropRegion) : Backdrop::RegionStats{};
    };
    S.push_back({300, [=]() mutable {
        *dockRenders = g_stats.dockRenders.load();
        RedrawWindow(testWindow_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    }});
    S.push_back({150, [=]() mutable {
        if (noCaptures) note("window frames under the Dock: skipped with --backdrop (no window captures)");
        else check(g_stats.dockRenders.load() > *dockRenders, "a new frame of a window under the Dock redraws the glass right away");
        const RECT& mr = dockMonitor_.rect;
        SetWindowPos(testWindow_, nullptr, mr.left - 40, mr.bottom - 330, mr.right - mr.left + 80, 420, SWP_NOZORDER | SWP_NOACTIVATE);
        Backdrop::setAmbientWindowForTest(testWindow_);
    }});
    // Захват окна нового размера отдаёт верный кадр только со следующей перерисовкой — она до точки отсчёта
    S.push_back({300, [=]() mutable { RedrawWindow(testWindow_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW); }});
    S.push_back({400, [=]() mutable {
        *sig = dockSig();
        RedrawWindow(testWindow_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    }});
    for (int k = 0; k < 3; ++k)
        S.push_back({120, [=]() mutable { RedrawWindow(testWindow_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW); }});
    S.push_back({400, [=]() mutable {
        const Backdrop::RegionStats now = dockSig();
        const unsigned checks = now.checks - sig->checks, changes = now.changes - sig->changes;
        note("4 desktop-like repaints with the same picture under the Dock: " + std::to_string(checks) + " deferred checks, " +
             std::to_string(changes) + " found a change");
        if (noCaptures) note("desktop frames under the Dock: skipped with --backdrop");
        else check(checks >= 2 && changes == 0, "desktop frames that change nothing under the Dock (live wallpaper elsewhere) do not wake the glass");
        *sig = now;
        *dockRenders = g_stats.dockRenders.load();
        g_testWindowInner = RGB(200, 205, 215);
        RedrawWindow(testWindow_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    }});
    S.push_back({200, [=]() mutable {
        if (noCaptures) note("desktop frames with a visible change: skipped with --backdrop");
        else check(dockSig().changes > sig->changes && g_stats.dockRenders.load() > *dockRenders,
                   "…a desktop frame with a visible change under the Dock does redraw it");
        Backdrop::setAmbientWindowForTest(nullptr);
        g_testWindowInner = RGB(250, 250, 250);
        const RECT& mr = dockMonitor_.rect;
        SetWindowPos(testWindow_, nullptr, (mr.left + mr.right) / 2 - 420, mr.bottom - 330, 640, 420, SWP_NOZORDER | SWP_NOACTIVATE);
        RedrawWindow(testWindow_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    }});
    S.push_back({400, [=]() mutable {
        cfg_.setMinimizeForTest();
        minimizeWindow(testWindow_); // как «Скрыть»: анимация Windows выключается до сворачивания
    }});
    // С --backdrop кадров экрана нет: картинка окна — только из его захвата, а первый кадр к этому мигу может ещё
    // не прийти. Тогда нет ни «джинна», ни миниатюры — это не ошибка, Dock проверяем в обычном прогоне
    const bool noScreen = Backdrop::wallpaperOverridden();
    S.push_back({150, [=]() mutable {
        if (noScreen) note("genie: skipped with --backdrop (no screen frames)");
        else {
            check(dock_.testInfo().genie, "genie effect plays while the window minimizes");
            check(dock_.testInfo().geniePrepared, "…with Windows' own minimize animation off beforehand (no fading ghost of the window)");
        }
        saveScreenPng(dev_, dockMonitor_.rect, dir + L"genie-150ms-screen.png");
    }});
    S.push_back({150, [=]() mutable { saveScreenPng(dev_, dockMonitor_.rect, dir + L"genie-300ms-screen.png"); }});
    S.push_back({1050, [=]() mutable {
        auto t = dock_.testInfo();
        check(!t.genie, "genie effect finishes");
        if (noScreen) note("minimized thumbnail: skipped with --backdrop");
        else check(t.windowItems == *baseThumbs + 1, "minimized window appears in the Dock as a thumbnail");
        check(IsIconic(testWindow_) != FALSE, "test window is minimized");
        shoot(L"minimized", "d");
    }});
    // Разворачивание из Dock (как щелчок по миниатюре) — обратный «Джинн»: окно вытекает из миниатюры и разворачивается
    // в самом конце, под последним кадром
    S.push_back({400, [=]() mutable { activateWindow(testWindow_); }});
    S.push_back({150, [=]() mutable {
        if (noScreen) note("genie backwards: skipped with --backdrop (no screen frames)");
        else check(dock_.testInfo().genie && IsIconic(testWindow_), "restoring from the Dock plays the genie backwards (the window waits minimized)");
        saveScreenPng(dev_, dockMonitor_.rect, dir + L"genie-restore-150ms-screen.png");
    }});
    S.push_back({1050, [=]() mutable {
        check(!dock_.testInfo().genie && !IsIconic(testWindow_), "…and the window is back when it ends");
        check(dock_.testInfo().windowItems == *baseThumbs, "restoring the window removes the thumbnail");
    }});
    // [M] «Сворачивать окна в значок программы» — тоже «Джинн» (был только масштаб Windows — пользователь): воронка к значку
    // программы окна, миниатюры нет; обратно — из значка. Окно самопроверки — нашей же программы, её значка в Dock нет:
    // значок — подменный недавний с тем же exe (только в памяти)
    S.push_back({300, [=]() mutable {
        PinnedEntry e;
        e.name = L"Программа окна самопроверки";
        e.exe = identifyWindow(testWindow_).exePath;
        e.launch = e.exe;
        cfg_.setShowRecentsForTest(true);
        dock_.testSetRecents({e});
        cfg_.setMinimizeForTest(true);
    }});
    S.push_back({900, [=]() mutable { minimizeWindow(testWindow_); }});
    S.push_back({150, [=]() mutable {
        if (noScreen) return;
        const auto t = dock_.testInfo();
        check(t.genie && t.genieToIcon, "with \"minimize windows into application icon\" the window minimizes with the genie into its app icon");
    }});
    S.push_back({1050, [=]() mutable {
        const auto t = dock_.testInfo();
        check(!t.genie && IsIconic(testWindow_) && t.windowItems == *baseThumbs, "…and no thumbnail appears in the Dock");
        activateWindow(testWindow_);
    }});
    S.push_back({150, [=]() mutable {
        if (noScreen) return;
        check(dock_.testInfo().genie && IsIconic(testWindow_), "…and restoring it plays the genie backwards out of the app icon");
    }});
    S.push_back({1300, [=]() mutable {
        check(!dock_.testInfo().genie && !IsIconic(testWindow_), "…and the window is back when it ends");
        cfg_.setMinimizeForTest(false);
        cfg_.setShowRecentsForTest(false);
        dock_.testSetRecents({});
        dock_.applyConfig();
    }});
    // [M] Сворачивание без предупреждения — так Discord и Steam сворачиваются кнопками, которые рисуют сами (WM_NCHITTEST
    // там — HTCLIENT), так сворачивается программа сама. Анимации Windows у активного окна выключены заранее, его картинка
    // нарисована наготове (Dock::armMinimize, GenieEffect::standBy). Запись экрана по кадрам композитора: окно исчезает
    // через 8–10 мс, и ни в одном кадре середина окна не должна остаться без окна и без его картинки (мигание);
    // «призрак» (растворение Windows) проверяет --genie-lab. Окно самопроверки — в потоке самой оболочки: пока оно
    // сворачивается, поток занят, и события разбираются позже, чем у настоящей программы (кадр без окна — у проверки, не у
    // оболочки). Поэтому — «чужое» окно в своём потоке (ForeignWindow), сплошного цвета
    S.push_back({100, [=]() mutable { clickForForeground(); }}); // право вывести «чужое» окно вперёд (замок переднего плана)
    S.push_back({300, [=]() mutable {
        DestroyWindow(testWindow_);
        testWindow_ = nullptr;
        const RECT& mr = dockMonitor_.rect;
        const RECT r{(mr.left + mr.right) / 2 - 330, mr.top + 160, (mr.left + mr.right) / 2 + 330, mr.top + 600};
        // Без системной рамки, как Steam: у таких окон нет и невидимых рамок по краям
        if (g_foreign.start(r, RGB(230, 30, 200), ForeignWindow::Frame::None)) activateWindowNow(g_foreign.hwnd());
    }});
    // Своё окно о смене активного окна WindowTracker не сообщает (WINEVENT_SKIPOWNPROCESS) — чужие Dock берёт под защиту
    // сам (onForeground → armMinimize); захват — как у активного окна
    S.push_back({500, [=]() mutable {
        captures_.want(g_foreign.hwnd(), 0);
        dock_.armMinimize(g_foreign.hwnd());
        RedrawWindow(g_foreign.hwnd(), nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW); // новый кадр — картинка наготове
    }});
    S.push_back({400, [=]() mutable {
        captures_.want(g_foreign.hwnd(), 0);
        if (noScreen) return;
        RECT r{};
        GetWindowRect(g_foreign.hwnd(), &r);
        g_testProbe.start(dockMonitor_.handle, r, 2);
    }});
    // Свернули своей кнопкой программы: нажатие у правого верхнего угла окна (как от хука мыши) — и сразу сворачивание
    auto pressAt = [] {
        RECT r{};
        GetWindowRect(g_foreign.hwnd(), &r);
        return MAKELPARAM((SHORT)(r.right - 60), (SHORT)(r.top + 60)); // ниже заголовка — HTCLIENT, как у Discord и Steam
    };
    // Точку нажатия закрывает чужое окно «поверх всех» (у пользователя — окно Claude): нажатие ушло бы ему, проверять нечего
    auto coveredBy = std::make_shared<std::string>();
    S.push_back({150, [=]() mutable {
        captures_.want(g_foreign.hwnd(), 0);
        const LPARAM at = pressAt();
        const POINT p{GET_X_LPARAM(at), GET_Y_LPARAM(at)};
        HWND w = WindowFromPoint(p);
        HWND root = w ? GetAncestor(w, GA_ROOT) : nullptr;
        coveredBy->clear();
        if (root && root != g_foreign.hwnd()) {
            *coveredBy = narrow(exeOf(root));
            note("the test window's corner is covered by an always-on-top window of " + *coveredBy + " — press checks skipped");
        }
        minimizeSoon(0, at);
    }});
    S.push_back({60, [=]() mutable {
        // [M] Подкладка: Windows убирает окно с экрана раньше, чем сообщает о сворачивании, — картинка, показанная по
        // событию, в каждом 5–10-м сворачивании опаздывала на кадр (самопроверка, --genie-lab); лежащая под окном — нет
        if (!noScreen && coveredBy->empty())
            check(dock_.testInfo().genieUnderlay, "pressing near the top right of the window lays its picture under it (in case it minimizes now)");
        minimizeSoon(2, pressAt());
        if (!noScreen) g_foreign.minimize();
    }});
    S.push_back({400, [=]() mutable {
        if (noScreen) {
            note("minimize without warning: skipped with --backdrop (no window captures)");
            return;
        }
        g_testProbe.stop();
        const auto t = dock_.testInfo();
        check(t.genie && t.genieStandIn, "a window minimized without warning (its own button, the app itself) still plays the genie");
        check(t.genieStandBy, "…from its picture drawn beforehand");
        // Середина окна: «Джинн» первые ~100 мс стоит на месте окна (уходит низ)
        WINDOWPLACEMENT wp{sizeof(wp)};
        GetWindowPlacement(g_foreign.hwnd(), &wp);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(dockMonitor_.handle, &mi);
        RECT r = wp.rcNormalPosition;
        OffsetRect(&r, mi.rcWork.left, mi.rcWork.top);
        const POINT mid{(r.left + r.right) / 2, r.top + 100};
        const double at = g_testProbe.msAtQpc(g_foreign.actionQpc());
        int frames = 0, gaps = 0;
        std::string detail;
        for (const auto& f : g_testProbe.frames()) {
            const double ms = f.ms - at;
            if (ms < 0 || ms > 60) continue;
            ++frames;
            const uint32_t c = g_testProbe.colorAt(f, mid);
            const bool gap = std::abs((int)((c >> 16) & 255) - 230) > 40 || std::abs((int)((c >> 8) & 255) - 30) > 40 ||
                             std::abs((int)(c & 255) - 200) > 40;
            if (gap) ++gaps;
            char b[48];
            snprintf(b, sizeof(b), " %.1f%s", ms, gap ? "!" : "");
            detail += b;
        }
        note("frames (ms after the minimize, ! — no window in the middle):" + detail);
        if (coveredBy->empty()) check(frames >= 3 && gaps == 0, "…and no screen frame without the window or its picture (no blink)");
    }});
    S.push_back({1000, [=]() mutable {
        check(!dock_.testInfo().genie && IsIconic(g_foreign.hwnd()), "…and it finishes with the window minimized");
        if (!noScreen) activateWindow(g_foreign.hwnd()); // из миниатюры — обратный «Джинн»
    }});
    // [M] Своя кнопка программы: первое сворачивание без предупреждения запомнило, где её нажали, — следующее нажатие там
    // готовит «Джинна» заранее, как HTMINBUTTON (Steam закрашивает окно чёрным, едва её нажали, — раньше события Windows)
    S.push_back({1300, [=]() mutable {
        // [M] Обратный «Джинн» кончается ровно на месте окна: у окна без рамки (Steam) картинка выходила на 16 px уже и на 8
        // ниже — угаданные невидимые рамки, — и в конце содержимое прыгало (видео пользователя)
        if (!noScreen) {
            RECT vis{};
            DwmGetWindowAttribute(g_foreign.hwnd(), DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis));
            const RECT to = dock_.testInfo().reverseTo;
            char buf[160];
            snprintf(buf, sizeof(buf), "reverse genie ended at %ld,%ld-%ld,%ld, the window is at %ld,%ld-%ld,%ld", to.left, to.top, to.right, to.bottom,
                     vis.left, vis.top, vis.right, vis.bottom);
            note(buf);
            check(std::abs(to.left - vis.left) <= 1 && std::abs(to.top - vis.top) <= 1 && std::abs(to.right - vis.right) <= 1 &&
                      std::abs(to.bottom - vis.bottom) <= 1,
                  "the reverse genie ends exactly where the window appears (a window without a system frame, like Steam)");
        }
        captures_.want(g_foreign.hwnd(), 0);
        dock_.armMinimize(g_foreign.hwnd());
    }});
    S.push_back({400, [=]() mutable {
        captures_.want(g_foreign.hwnd(), 0);
        minimizeSoon(0, pressAt());
    }});
    S.push_back({60, [=]() mutable {
        minimizeSoon(2, pressAt());
        if (!noScreen) g_foreign.minimize();
    }});
    S.push_back({300, [=]() mutable {
        if (noScreen) return;
        const auto t = dock_.testInfo();
        if (coveredBy->empty())
            check(t.genie && t.geniePrepared && !t.genieStandIn,
                  "…and the next press of that button prepares the genie in advance, like a standard minimize button");
    }});
    // [M] Подкладка не остаётся на виду, если окно не свернулось: нажали не по «Свернуть» (её убирают после отпускания),
    // окно сдвинулось само, спряталось само (как закрытое) — сторож убирает её сразу. Нажатие — не там, где запомненная
    // кнопка. На записи экрана в месте, откуда окно ушло, его цвет — не дольше кадра после того, как оно ушло
    auto pressElse = [] {
        RECT r{};
        GetWindowRect(g_foreign.hwnd(), &r);
        return MAKELPARAM((SHORT)(r.right - 150), (SHORT)(r.top + 60));
    };
    auto rearm = [=]() mutable {
        captures_.want(g_foreign.hwnd(), 0);
        activateWindowNow(g_foreign.hwnd());
        dock_.armMinimize(g_foreign.hwnd());
        RedrawWindow(g_foreign.hwnd(), nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    };
    // Сколько кадров после того, как окно ушло само, в точке p ещё его цвет — и последний когда (мс)
    auto leftBehind = [](POINT p, double& last) {
        const double at = g_testProbe.msAtQpc(g_foreign.actionQpc());
        int n = 0;
        last = -1;
        for (const auto& f : g_testProbe.frames()) {
            const double ms = f.ms - at;
            if (ms < 0 || ms > 250) continue;
            const uint32_t c = g_testProbe.colorAt(f, p);
            if (std::abs((int)((c >> 16) & 255) - 230) <= 40 && std::abs((int)((c >> 8) & 255) - 30) <= 40 && std::abs((int)(c & 255) - 200) <= 40) {
                ++n;
                last = ms;
            }
        }
        return n;
    };
    S.push_back({1000, [=]() mutable {
        if (!noScreen) activateWindow(g_foreign.hwnd()); // из миниатюры — обратный «Джинн»
    }});
    S.push_back({1300, rearm});
    S.push_back({500, [=]() mutable {
        if (noScreen) return;
        minimizeSoon(0, pressElse());
        if (coveredBy->empty()) check(dock_.testInfo().genieUnderlay, "…a press elsewhere in that corner lays it under the window too");
        minimizeSoon(2, pressElse());
    }});
    S.push_back({500, [=]() mutable {
        if (noScreen) return;
        check(!dock_.testInfo().genieUnderlay && !IsIconic(g_foreign.hwnd()), "…and takes it away when the window did not minimize");
        RECT r{};
        GetWindowRect(g_foreign.hwnd(), &r);
        g_testProbe.start(dockMonitor_.handle, r, 2);
    }});
    S.push_back({200, [=]() mutable {
        if (noScreen) return;
        minimizeSoon(0, pressElse());
    }});
    S.push_back({60, [=]() mutable {
        if (noScreen) return;
        minimizeSoon(2, pressElse());
        g_foreign.moveBy(300);
    }});
    S.push_back({300, [=]() mutable {
        if (noScreen) return;
        g_testProbe.stop();
        RECT r{};
        GetWindowRect(g_foreign.hwnd(), &r);
        double last = -1;
        const int n = leftBehind(POINT{r.left - 300 + 40, r.bottom - 40}, last);
        char b[128];
        snprintf(b, sizeof(b), "window moved itself: its color stayed where it was in %d frames (last %.1f ms after)", n, last);
        note(b);
        check(n <= 2 && last < 9, "…a window that moved itself leaves no picture of itself behind");
        g_foreign.moveBy(-300);
    }});
    S.push_back({400, rearm});
    S.push_back({500, [=]() mutable {
        if (noScreen) return;
        RECT r{};
        GetWindowRect(g_foreign.hwnd(), &r);
        g_testProbe.start(dockMonitor_.handle, r, 2);
    }});
    S.push_back({200, [=]() mutable {
        if (noScreen) return;
        minimizeSoon(0, pressElse());
    }});
    S.push_back({60, [=]() mutable {
        if (noScreen) return;
        minimizeSoon(2, pressElse());
        g_foreign.hide();
    }});
    S.push_back({300, [=]() mutable {
        if (noScreen) return;
        g_testProbe.stop();
        RECT r{};
        GetWindowRect(g_foreign.hwnd(), &r);
        double last = -1;
        const int n = leftBehind(POINT{(r.left + r.right) / 2, r.top + 100}, last);
        char b[128];
        snprintf(b, sizeof(b), "window hid itself: its color stayed in %d frames (last %.1f ms after)", n, last);
        note(b);
        check(n <= 2 && last < 9, "…and one that closed itself leaves no picture of itself behind");
    }});
    S.push_back({1000, [=]() mutable { g_foreign.stop(); }});
    // «Джинн» к Dock слева: воронка течёт влево, к месту миниатюры (снимок экрана на середине); потом Dock — снова внизу
    S.push_back({200, [=]() mutable {
        cfg_.setDockEdgeForTest(DockEdge::Left);
        dock_.applyConfig();
        const RECT& mr = dockMonitor_.rect;
        testWindow_ = CreateWindowExW(0, L"TahoeShell.TestWindow", L"Тестовое окно TahoeShell", WS_OVERLAPPEDWINDOW, mr.left + 480,
                                      (mr.top + mr.bottom) / 2 - 210, 640, 420, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ShowWindow(testWindow_, SW_SHOW);
        UpdateWindow(testWindow_);
        captures_.want(testWindow_, 0); // как у активного окна: его кадр нужен «Джинну» (окно не под стеклом)
    }});
    S.push_back({900, [=]() mutable { minimizeWindow(testWindow_); }});
    S.push_back({150, [=]() mutable {
        if (!noScreen) check(dock_.testInfo().genie, "genie toward the Dock on the left plays");
        saveScreenPng(dev_, dockMonitor_.rect, dir + L"genie-left-150ms-screen.png");
    }});
    S.push_back({1200, [=]() mutable {
        check(!dock_.testInfo().genie, "…and finishes");
        ShowWindow(testWindow_, SW_RESTORE);
    }});
    S.push_back({1200, [=]() mutable {
        DestroyWindow(testWindow_);
        testWindow_ = nullptr;
        cfg_.setDockEdgeForTest(DockEdge::Bottom);
        dock_.applyConfig();
    }});
    // Окно уничтожено, пока его захватывают: закрытие захвата (вызов в систему, который у такого окна может не
    // вернуться) не должно останавливать поток окон — раньше на этом месте самопроверка зависала навсегда
    auto destroyedAt = std::make_shared<ULONGLONG>(0);
    S.push_back({300, [=]() mutable {
        const RECT& mr = dockMonitor_.rect;
        testWindow_ = CreateWindowExW(0, L"TahoeShell.TestWindow", L"Тестовое окно TahoeShell", WS_OVERLAPPEDWINDOW,
                                      (mr.left + mr.right) / 2 - 320, mr.top + 200, 640, 420, nullptr, nullptr, GetModuleHandleW(nullptr),
                                      nullptr);
        ShowWindow(testWindow_, SW_SHOWNOACTIVATE);
        captures_.want(testWindow_, 0);
    }});
    S.push_back({900, [=]() mutable {
        check(captures_.get(testWindow_) != nullptr, "test window is being captured");
        DestroyWindow(testWindow_);
        testWindow_ = nullptr;
        *destroyedAt = GetTickCount64();
    }});
    S.push_back({300, [=]() mutable {
        check(GetTickCount64() - *destroyedAt < 2500, "destroying a captured window does not block the UI thread");
    }});

    section("minimize-hook");
    // [M] Крючок сворачивания (hook/, MinimizeGate): окно сворачивают пунктом «Свернуть» меню заголовка (WM_SYSCOMMAND,
    // SC_MINIMIZE — без нажатия, о котором знает хук мыши; так же — Win+D и программа сама) — Windows спрашивает оболочку
    // до сворачивания, и картинка окна уже на месте, когда окно исчезает (без крючка — только по событию, когда окна уже
    // нет). «Чужое» окно в своём потоке — на крючке, как поток настоящей программы (TahoeHookHost ставит его так же)
    auto gateBefore = std::make_shared<int>(0);
    auto hookItems = std::make_shared<int>(0);
    S.push_back({100, [=]() mutable { clickForForeground(); }});
    S.push_back({300, [=]() mutable {
        const RECT& mr = dockMonitor_.rect;
        const RECT r{mr.left + 260, mr.top + 180, mr.left + 860, mr.top + 600};
        if (g_foreign.start(r, RGB(60, 90, 200))) {
            check(gate_.hookThread(GetWindowThreadProcessId(g_foreign.hwnd(), nullptr)), "the minimize hook (TahoeHook.dll) is set on the window's thread");
            activateWindowNow(g_foreign.hwnd());
        }
    }});
    S.push_back({900, [=]() mutable { // кадр захвата окна успел прийти — картинке есть из чего взяться
        *gateBefore = gatePictures_;
        *hookItems = dock_.testInfo().windowItems;
        PostMessageW(g_foreign.hwnd(), WM_SYSCOMMAND, SC_MINIMIZE, 0);
    }});
    S.push_back({1000, [=]() mutable {
        HWND w = g_foreign.hwnd();
        check(gatePictures_ == *gateBefore + 1, "the title menu's Minimize asks TahoeShell first: the window's picture is up before it disappears");
        const auto info = dock_.testInfo();
        // Остальные окна рабочего стола могут развернуться или закрыться параллельно тесту.
        // Проверяем именно миниатюру нашего HWND, а не общее число на меняющемся рабочем столе.
        const int thumb = dock_.testItemWithWindow(w, true);
        note("minimize-hook: iconic=" + std::to_string(IsIconic(w)) + " own thumbnail=" + std::to_string(thumb) +
             " total=" + std::to_string(*hookItems) + " -> " + std::to_string(info.windowItems));
        check(IsIconic(w) && thumb >= 0, "…the window goes into its Dock thumbnail");
        check(!info.genieStandIn, "…from the picture put up beforehand, not one shown after the window had gone");
        gate_.unhookThread(GetWindowThreadProcessId(w, nullptr));
        g_foreign.stop();
    }});

    section("window-transition");
    // [M] Открытие и закрытие окон, как у Mac (ui/WindowTransition, hook/MinimizeHook.cpp): окно прячется в своём процессе, на
    // его месте — живая картинка. «Чужое» окно на крючке закрывается в трей и появляется снова; запись экрана по кадрам
    // показывает то же, что пользователь: окно гаснет постепенно и появляется чуть меньше своего размера, сразу непрозрачным
    auto wtPlayed = std::make_shared<int>(0);
    auto wtRect = std::make_shared<RECT>();
    auto wtHide = std::make_shared<double>(0.0);
    auto wtShow = std::make_shared<double>(0.0);
    constexpr COLORREF kWtColor = RGB(230, 30, 200);
    S.push_back({100, [=]() mutable { clickForForeground(); }});
    S.push_back({300, [=]() mutable {
        const RECT& mr = dockMonitor_.rect;
        *wtRect = RECT{mr.left + 300, mr.top + 160, mr.left + 900, mr.top + 560};
        if (g_foreign.start(*wtRect, kWtColor)) {
            check(gate_.hookThread(GetWindowThreadProcessId(g_foreign.hwnd(), nullptr)), "the window's thread is on the hook");
            activateWindowNow(g_foreign.hwnd());
        }
    }});
    S.push_back({700, [=]() mutable {
        *wtPlayed = transition_.played();
        g_testProbe.start(dockMonitor_.handle, *wtRect, 2);
        *wtHide = g_testProbe.nowMs();
        g_foreign.hide();
    }});
    S.push_back({70, [=]() mutable {
        check(transition_.overlayOf(g_foreign.hwnd()) != nullptr, "closing: the window's live picture stands in its place");
        DWORD cloaked = 0;
        DwmGetWindowAttribute(g_foreign.hwnd(), DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
        check(cloaked != 0, "…and the window itself is hidden for that moment");
    }});
    S.push_back({500, [=]() mutable {
        HWND w = g_foreign.hwnd();
        check(!IsWindowVisible(w), "…the window went away");
        DWORD cloaked = 1;
        DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
        check(cloaked == 0, "…and it is not left hidden: showing it again would show nothing");
        check(transition_.played() == *wtPlayed + 1 && !transition_.active(), "…the animation played to its end");
        *wtShow = g_testProbe.nowMs();
        g_foreign.show();
    }});
    S.push_back({110, [=]() mutable { check(transition_.overlayOf(g_foreign.hwnd()) != nullptr, "opening: the live picture stands in the window's place"); }});
    S.push_back({500, [=]() mutable {
        g_testProbe.stop();
        HWND w = g_foreign.hwnd();
        DWORD cloaked = 1;
        DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
        check(IsWindowVisible(w) && cloaked == 0, "…the window is back on the screen");
        check(transition_.played() == *wtPlayed + 2 && !transition_.active(), "…the animation played to its end");
        const RECT r = *wtRect;
        const POINT mid{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        const uint32_t want = (uint32_t)((GetRValue(kWtColor) << 16) | (GetGValue(kWtColor) << 8) | GetBValue(kWtColor));
        auto close = [](uint32_t a, uint32_t b, int tol) {
            return std::abs((int)((a >> 16) & 255) - (int)((b >> 16) & 255)) + std::abs((int)((a >> 8) & 255) - (int)((b >> 8) & 255)) +
                       std::abs((int)(a & 255) - (int)(b & 255)) <= tol;
        };
        // Закрытие: между окном и фоном — кадры с промежуточным цветом, а не один скачок
        const auto frames = g_testProbe.frames();
        uint32_t back = 0;
        for (const auto& f : frames)
            if (f.ms > *wtShow - 40 && f.ms < *wtShow) back = g_testProbe.colorAt(f, mid);
        int between = 0;
        for (const auto& f : frames) {
            const uint32_t c = g_testProbe.colorAt(f, mid);
            if (f.ms > *wtHide && f.ms < *wtShow && !close(c, want, 24) && !close(c, back, 24)) ++between;
        }
        check(between >= 5, "closing: the window fades over several frames (" + std::to_string(between) + " in between)");
        // Открытие: в первом кадре окно уже непрозрачное и меньше своего размера, а дальше дорастает
        RECT vis = r; // край окна на экране: у окна с рамкой он внутри GetWindowRect (невидимая рамка)
        DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis));
        bool first = true, opaque = false, smaller = false, grown = false;
        for (const auto& f : frames) {
            if (f.ms < *wtShow) continue;
            const uint32_t c = g_testProbe.colorAt(f, mid);
            if (close(c, back, 24)) continue;
            const uint32_t rim = g_testProbe.colorAt(f, POINT{vis.left + 2, mid.y});
            if (first) {
                first = false;
                opaque = close(c, want, 24);
                smaller = !close(rim, want, 60);
            }
            grown = close(rim, want, 60);
        }
        check(opaque, "opening: the first frame of the window is fully opaque");
        check(smaller, "…a little smaller than the window");
        check(grown, "…and it grows to the window's size");
        gate_.unhookThread(GetWindowThreadProcessId(w, nullptr));
        g_foreign.stop();
    }});

    section("window-shadow");
    // [M] Тень окна рисует композитор, в захват окна она не попадает: фон стекла рисует её сам (Backdrop::drawShadow). Окно над Dock
    // до плашки не достаёт — на неё падает только тень, и по кадрам экрана плашка темнеет
    auto wsPoint = std::make_shared<POINT>();
    auto wsWindow = std::make_shared<RECT>();
    S.push_back({100, [=]() mutable { clickForForeground(); }});
    S.push_back({300, [=]() mutable {
        const RECT pr = dock_.platterScreenRect();
        *wsPoint = POINT{(pr.left + pr.right) / 2, pr.top + 6};
        *wsWindow = RECT{pr.left + 40, pr.top - 330, pr.right - 40, pr.top - 4};
        g_testProbe.start(dockMonitor_.handle, dockMonitor_.rect, 2);
    }});
    S.push_back({300, [=]() mutable {
        if (g_foreign.start(*wsWindow, RGB(120, 120, 120))) activateWindowNow(g_foreign.hwnd());
    }});
    S.push_back({900, [=]() mutable {
        g_testProbe.stop();
        const auto frames = g_testProbe.frames();
        if (Backdrop::wallpaperOverridden()) {
            note("window shadow under the Dock: skipped with --backdrop (no window captures)");
        } else if (frames.size() >= 2) {
            auto sum = [&](const ScreenProbe::Frame& f) {
                const uint32_t c = g_testProbe.colorAt(f, *wsPoint);
                return (int)((c >> 16) & 255) + (int)((c >> 8) & 255) + (int)(c & 255);
            };
            const int before = sum(frames.front()), after = sum(frames.back());
            note("glass at the top of the Dock: " + std::to_string(before) + " without a window above it, " + std::to_string(after) + " in its shadow");
            check(after < before * 0.95, "a window's shadow darkens the Dock glass under it");
        }
        g_foreign.stop();
    }});
    S.push_back({400, [=]() mutable { requestFrame(); }});

    section("dock-hide");
    // «Скрыть» [M] (⌘H у Mac): окна программы исчезают без миниатюр в Dock, щелчок по значку возвращает их. «Чужое» окно
    // в своём потоке — как настоящая программа
    auto hideItems = std::make_shared<int>(0);
    S.push_back({100, [=]() mutable { clickForForeground(); }}); // право вывести «чужое» окно вперёд (замок переднего плана)
    S.push_back({300, [=]() mutable {
        const RECT& mr = dockMonitor_.rect;
        const RECT r{mr.left + 200, mr.top + 160, mr.left + 760, mr.top + 560};
        if (g_foreign.start(r, RGB(40, 160, 90))) activateWindowNow(g_foreign.hwnd());
    }});
    S.push_back({500, [=]() mutable {
        *hideItems = dock_.testInfo().windowItems;
        check(!isElevatedWindow(g_foreign.hwnd()), "a window of our own rights is not taken for an administrator's window");
        hideWindows({g_foreign.hwnd()});
    }});
    S.push_back({700, [=]() mutable {
        HWND w = g_foreign.hwnd();
        check(IsIconic(w) && dock_.isHidden(w), "Hide takes the window off the screen");
        check(dock_.testInfo().windowItems == *hideItems, "…without a thumbnail in the Dock (unlike minimizing)");
        dock_.showHidden({w});
    }});
    S.push_back({700, [=]() mutable {
        HWND w = g_foreign.hwnd();
        check(!IsIconic(w) && !dock_.isHidden(w), "a click on the app icon brings hidden windows back");
        g_foreign.stop();
        // Свой разделитель: «Добавить разделитель» в меню Dock — в конце закреплённых
        auto count = [this] {
            int n = 0;
            for (auto& name : dock_.testInfo().names) n += name == L"|";
            return n;
        };
        const int before = count();
        dock_.addDivider(-1);
        check(count() == before + 1, "Add Divider puts one more divider in the Dock");
        dock_.reloadPinned(); // самопроверка dock.json не пишет — перечитанный список прежний
        check(count() == before, "…and the test leaves the user's Dock as it was");
    }});
    section("switcher");
    // 4ж. Переключатель программ (Alt+Tab ≈ Cmd+Tab) [M] rec23: клавиши — через логику хука (testKey), программы — свои
    // три (значок Finder из Dock, у двух — тестовые окна); выбор только записывается — настоящие окна не трогаем
    auto swWins = std::make_shared<std::vector<HWND>>();
    S.push_back({200, [=]() mutable {
        HINSTANCE inst = GetModuleHandleW(nullptr);
        const RECT& mr = dockMonitor_.rect;
        for (int k = 0; k < 2; ++k) {
            HWND w = CreateWindowExW(0, L"TahoeShell.TestWindow", L"Тестовое окно переключателя", WS_OVERLAPPEDWINDOW, mr.left + 100 + k * 60,
                                     mr.top + 120 + k * 60, 420, 300, nullptr, nullptr, inst, nullptr);
            ShowWindow(w, SW_SHOWNOACTIVATE);
            swWins->push_back(w);
        }
        ComPtr<ID2D1Bitmap1> tile;
        bool finder = false;
        for (auto& a : switcherApps(dockMonitor_))
            if (a.finder) {
                tile = a.tile;
                finder = true;
            }
        check(finder, "app switcher: Finder is always there (even without windows)");
        switcherTestApps_ = [swWins, tile] {
            std::vector<AppSwitcher::App> apps;
            const wchar_t* names[] = {L"Alpha", L"Beta", L"Gamma"};
            for (int k = 0; k < 3; ++k) {
                AppSwitcher::App a;
                a.name = names[k];
                a.tile = tile;
                if (k < 2 && IsWindow((*swWins)[k])) a.windows = {(*swWins)[k]};
                apps.push_back(a);
            }
            return apps;
        };
        switcherLog_.clear();
        check(InputHooks::get().testKey(WM_SYSKEYDOWN, VK_TAB, true), "Alt+Tab is ours (the Windows switcher does not open)");
    }});
    S.push_back({0, [=]() mutable { check(switcher_.choosing() && !switcher_.panelShown(), "right after Alt+Tab: no panel yet (quick switches do not flash)"); }});
    S.push_back({250, [=]() mutable {
        check(switcher_.panelShown() && switcher_.selection() == 1, "the panel appears with the next app selected");
        const RECT c = switcher_.contentRect();
        const float s = switcher_.scale();
        check(std::abs((c.right - c.left) / s - 444) < 2 && std::abs((c.bottom - c.top) / s - 176) < 2, "3 apps: panel 444 × 176 pt, like the Mac");
        const RECT& mr = dockMonitor_.rect;
        check(std::abs((c.left + c.right) / 2 - (mr.left + mr.right) / 2) <= 1 && std::abs((c.top + c.bottom) / 2 - (mr.top + mr.bottom) / 2) <= 1,
              "the panel is centered on the screen");
        InputHooks::get().testKey(WM_KEYUP, VK_TAB, true);
        InputHooks::get().testKey(WM_SYSKEYDOWN, VK_TAB, true);
    }});
    S.push_back({120, [=]() mutable {
        check(switcher_.selection() == 2, "Tab moves to the next app");
        InputHooks::get().testKey(WM_SYSKEYDOWN, VK_TAB, true);
    }});
    S.push_back({120, [=]() mutable {
        check(switcher_.selection() == 0, "…and wraps around");
        InputHooks::get().testKey(WM_SYSKEYDOWN, VK_LEFT, true);
    }});
    S.push_back({120, [=]() mutable {
        check(switcher_.selection() == 2, "← goes back");
        switcher_.requestSnapshot(dir + L"app-switcher.png", nullptr);
        check(InputHooks::get().testKey(WM_SYSKEYDOWN, 'X', true), "other keys while Alt is held belong to nobody (like ⌘ on the Mac)");
    }});
    S.push_back({250, [=]() mutable {
        const RectF r1 = switcher_.testCellRect(1);
        switcher_.testMouse(WM_MOUSEMOVE, r1.cx(), r1.cy());
        check(switcher_.selection() == 1, "hovering an icon selects it");
        InputHooks::get().testKey(WM_SYSKEYDOWN, 'H', true);
    }});
    S.push_back({500, [=]() mutable {
        check(IsIconic((*swWins)[1]) != FALSE, "H hides the selected app (its windows go to the Dock)");
        check(!InputHooks::get().testKey(WM_KEYUP, VK_LMENU), "releasing Alt goes on to Windows (only the choice is ours)");
    }});
    S.push_back({150, [=]() mutable {
        check(!switcher_.choosing() && switcherLog_ == "activate Beta\n", "releasing Alt opens the selected app");
        check(switcher_.visible() && switcher_.panelOpacity() < 1.0f, "the panel fades out after the choice");
    }});
    S.push_back({300, [=]() mutable {
        check(!switcher_.visible(), "…and is gone after ~0.2 s");
        // Быстрое Alt+Tab: Alt отпустили раньше, чем панель показалась, — переключение без панели
        switcherLog_.clear();
        InputHooks::get().testKey(WM_SYSKEYDOWN, VK_TAB, true);
        InputHooks::get().testKey(WM_KEYUP, VK_TAB, true);
        InputHooks::get().testKey(WM_KEYUP, VK_LMENU);
    }});
    S.push_back({250, [=]() mutable {
        check(switcherLog_ == "activate Beta\n" && !switcher_.visible(), "a quick Alt+Tab switches without showing the panel");
        switcherLog_.clear();
        InputHooks::get().testKey(WM_SYSKEYDOWN, VK_TAB, true);
    }});
    S.push_back({200, [=]() mutable { InputHooks::get().testKey(WM_SYSKEYDOWN, VK_ESCAPE, true); }});
    S.push_back({100, [=]() mutable { InputHooks::get().testKey(WM_KEYUP, VK_LMENU); }});
    S.push_back({300, [=]() mutable {
        check(switcherLog_.empty() && !switcher_.choosing(), "Esc cancels: nothing opens");
        InputHooks::get().testKey(WM_SYSKEYDOWN, VK_TAB, true);
    }});
    S.push_back({250, [=]() mutable {
        const RectF r0 = switcher_.testCellRect(0);
        switcher_.testMouse(WM_LBUTTONDOWN, r0.cx(), r0.cy());
        switcher_.testMouse(WM_LBUTTONUP, r0.cx(), r0.cy());
        check(switcherLog_ == "activate Alpha\n", "clicking an icon opens that app");
        InputHooks::get().testKey(WM_KEYUP, VK_LMENU);
    }});
    S.push_back({400, [=]() mutable {
        check(switcherLog_ == "activate Alpha\n", "…and releasing Alt afterwards changes nothing");
        switcherTestApps_ = nullptr;
        for (HWND w : *swWins) DestroyWindow(w);
        swWins->clear();
    }});

    section("expose");
    // «Показать все окна» [M] A5, A6: три тестовых окна и одно свёрнутое — раскладка, стрелки, Esc, щелчок по окну, ↓ в
    // переключателе. Картинка экрана — отдельным процессом (--grab-screen) → expose.png
    auto exWins = std::make_shared<std::vector<HWND>>();
    auto exBefore = std::make_shared<HWND>(nullptr);
    auto exOpen = [this, exWins] {
        std::vector<HWND> open(exWins->begin(), exWins->begin() + 3);
        return expose_.open(open, {(*exWins)[3]}, dockMonitor_, dock_.platterScreenRect(), dock_.visualWindow(), dock_.hitWindow());
    };
    S.push_back({100, [=]() mutable { clickForForeground(); }}); // право вывести окно вперёд (замок переднего плана)
    S.push_back({300, [=]() mutable {
        HINSTANCE inst = GetModuleHandleW(nullptr);
        const RECT& mr = dockMonitor_.rect;
        const RECT rects[4] = {{120, 100, 900, 640}, {500, 220, 1100, 620}, {980, 140, 1700, 860}, {300, 300, 1000, 800}};
        for (int k = 0; k < 4; ++k) {
            const RECT& r = rects[k];
            const wchar_t* titles[4] = {L"Expose One", L"Expose Two", L"Expose Three", L"Expose Minimized"};
            HWND w = CreateWindowExW(0, L"TahoeShell.TestWindow", titles[k], WS_OVERLAPPEDWINDOW | (k == 3 ? WS_MINIMIZE : 0),
                                     mr.left + r.left, mr.top + r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
            if (k < 3) ShowWindow(w, SW_SHOWNOACTIVATE);
            exWins->push_back(w);
        }
        activateWindowNow((*exWins)[0]);
        for (int k = 0; k < 3; ++k) captures_.want((*exWins)[k]);
    }});
    S.push_back({500, [=]() mutable {
        *exBefore = GetForegroundWindow();
        check(IsIconic((*exWins)[3]) != FALSE, "App Exposé: the test has a minimized window");
        check(exOpen(), "App Exposé opens for three windows and a minimized one");
    }});
    S.push_back({800, [=]() mutable {
        const AppExpose::TestInfo ti = expose_.testInfo();
        check(ti.shown && ti.items == 4 && ti.minimized == 1, "…all four windows are in it, one in the minimized strip");
        check(GetForegroundWindow() == expose_.window(), "…and it takes the keyboard (Esc, arrows, Return)");
        const RECT& mr = dockMonitor_.rect;
        const RECT dock = dock_.platterScreenRect();
        bool inside = true, apart = true;
        for (size_t i = 0; i < ti.rects.size(); ++i) {
            const RECT& r = ti.rects[i];
            inside &= r.left >= mr.left && r.right <= mr.right && r.top >= mr.top && (IsRectEmpty(&dock) || r.bottom <= dock.top);
            for (size_t j = i + 1; j < ti.rects.size(); ++j) {
                RECT x;
                apart &= !IntersectRect(&x, &r, &ti.rects[j]);
            }
        }
        check(inside, "…every window is on the screen and above the Dock");
        check(apart, "…and none of them overlap");
        // Окна одной строки — одной высоты (у Mac строки ровные), если сами окна не меньше её
        std::string sizes;
        for (const RECT& r : ti.rects) sizes += std::to_string(r.right - r.left) + "x" + std::to_string(r.bottom - r.top) + " @" +
                                                std::to_string(r.left - mr.left) + "," + std::to_string(r.top - mr.top) + "  ";
        note("layout: " + sizes);
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --grab-screen \"" + dir + L"expose.png\"";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        expose_.testKey(VK_RIGHT);
    }});
    S.push_back({1500, [=]() mutable {
        const int first = expose_.testInfo().selected;
        check(first >= 0, "the first arrow selects a window");
        expose_.testKey(VK_RIGHT);
        const AppExpose::TestInfo ti = expose_.testInfo();
        check(first >= 0 && ti.selected >= 0 && ti.selected != first && ti.rects[ti.selected].left > ti.rects[first].left,
              "→ moves the selection to the window on the right");
        expose_.testKey(VK_ESCAPE);
    }});
    S.push_back({500, [=]() mutable {
        check(!expose_.isOpen(), "Esc closes App Exposé");
        check(GetForegroundWindow() == *exBefore, "…and the window that was in front is in front again");
        check(exOpen(), "App Exposé opens again");
    }});
    S.push_back({800, [=]() mutable {
        // Порядок элементов — как передали: первые три — открытые окна, второй — «Expose Two»
        const AppExpose::TestInfo ti = expose_.testInfo();
        check(ti.shown && ti.rects.size() == 4, "…a click on a window chooses it");
        if (ti.shown && ti.rects.size() == 4) {
            const RECT& r = ti.rects[1];
            expose_.testClick(POINT{(r.left + r.right) / 2, (r.top + r.bottom) / 2});
        }
    }});
    S.push_back({600, [=]() mutable {
        check(!expose_.isOpen() && GetForegroundWindow() == (*exWins)[1], "…the chosen window is in front after the close");
        check(!IsIconic((*exWins)[0]) && !IsIconic((*exWins)[2]), "…the other windows stay where they were");
        check(exOpen(), "App Exposé opens a third time");
    }});
    S.push_back({800, [=]() mutable {
        const AppExpose::TestInfo ti = expose_.testInfo();
        if (ti.shown && ti.rects.size() == 4) {
            const RECT& r = ti.rects[3];
            expose_.testClick(POINT{(r.left + r.right) / 2, (r.top + r.bottom) / 2});
        }
    }});
    S.push_back({1200, [=]() mutable {
        check(!expose_.isOpen() && !IsIconic((*exWins)[3]), "a click on a minimized window brings it back");
        // ↓ в переключателе (Alt+Tab): переключатель закрывается, окна выбранной программы — «Показать все окна»
        switcherTestApps_ = [exWins] {
            AppSwitcher::App a, b;
            a.name = L"Alpha";
            b.name = L"Beta";
            b.windows = {(*exWins)[0], (*exWins)[1]};
            return std::vector<AppSwitcher::App>{a, b};
        };
        switcherLog_.clear();
        InputHooks::get().testKey(WM_SYSKEYDOWN, VK_TAB, true);
    }});
    S.push_back({200, [=]() mutable { InputHooks::get().testKey(WM_SYSKEYDOWN, VK_DOWN, true); }});
    S.push_back({300, [=]() mutable {
        check(switcherLog_ == "windows 2\n" && !switcher_.choosing(), "↓ in the app switcher shows the windows of the selected app");
        check(!InputHooks::get().testKey(WM_KEYUP, VK_LMENU), "…and releasing Alt then is not a choice");
        switcherTestApps_ = nullptr;
        for (HWND w : *exWins) DestroyWindow(w);
        exWins->clear();
    }});

    section("dock-spring");
    // «Пружинящие» значки [M]: файл держат над значком — окно программы выходит вперёд. Без настоящей мыши: файл над
    // значком — Dock::testFileOver (как DragOver Проводника), над окном в «Показать все окна» — AppExpose::testFileOver.
    // Окна — свои тестовые (значок у них — программа TahoeShell)
    auto spWins = std::make_shared<std::vector<HWND>>();
    auto spIdx = std::make_shared<int>(-1);
    const auto& springCfg = cfg_.motion().dock.springLoad;
    const int springMs = (int)((springCfg.delay + springCfg.blinks * springCfg.blinkPeriod) * 1000);
    auto spCenter = [](const RECT& r) { return POINT{(r.left + r.right) / 2, (r.top + r.bottom) / 2}; };
    S.push_back({100, [=]() mutable { clickForForeground(); }}); // право вывести окно вперёд (замок переднего плана)
    S.push_back({300, [=]() mutable {
        HINSTANCE inst = GetModuleHandleW(nullptr);
        const RECT& mr = dockMonitor_.rect;
        const RECT rects[2] = {{160, 120, 900, 640}, {700, 200, 1400, 700}};
        const wchar_t* titles[2] = {L"Spring One", L"Spring Two"};
        for (int k = 0; k < 2; ++k) {
            const RECT& r = rects[k];
            HWND w = CreateWindowExW(0, L"TahoeShell.TestWindow", titles[k], WS_OVERLAPPEDWINDOW, mr.left + r.left, mr.top + r.top,
                                     r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
            ShowWindow(w, SW_SHOWNOACTIVATE);
            spWins->push_back(w);
            captures_.want(w);
        }
        activateWindowNow((*spWins)[0]); // второе окно — позади первого
    }});
    S.push_back({700, [=]() mutable {
        *spIdx = dock_.testItemWithWindow((*spWins)[0], false);
        check(*spIdx >= 0, "spring-loading: the test windows have an app icon in the Dock");
        if (*spIdx >= 0) note("app icon: " + narrow(dock_.testInfo().names[(size_t)*spIdx]));
        dock_.testFileOver(*spIdx);
    }});
    S.push_back({150, [=]() mutable {
        const auto t = dock_.testInfo();
        check(*spIdx >= 0 && t.springIndex == *spIdx && !t.springFired && !expose_.isOpen(),
              "a file held over an app icon waits before springing (not at once)");
        dock_.testFileOver(*spIdx); // Проводник повторяет DragOver
    }});
    S.push_back({springMs + 150, [=]() mutable {
        check(dock_.testInfo().springFired, "…and springs after the delay");
        check(expose_.isOpen(), "…an app with several windows shows them all (App Exposé, as on the Mac)");
        dock_.testFileLeave(); // курсор ушёл с Dock на окна
    }});
    S.push_back({700, [=]() mutable {
        const AppExpose::TestInfo ti = expose_.testInfo();
        int k = -1;
        for (size_t i = 0; i < ti.hwnds.size(); ++i)
            if (ti.hwnds[i] == (*spWins)[1]) k = (int)i;
        check(ti.shown && k >= 0, "…the window behind is in App Exposé");
        if (k >= 0) {
            expose_.testFileOver(spCenter(ti.rects[(size_t)k]));
            *spIdx = k;
        }
    }});
    S.push_back({150, [=]() mutable {
        const AppExpose::TestInfo ti = expose_.testInfo();
        check(ti.shown && ti.selected == *spIdx, "a file held over a window in App Exposé selects it and waits");
        if (ti.shown && *spIdx >= 0 && *spIdx < (int)ti.rects.size()) expose_.testFileOver(spCenter(ti.rects[(size_t)*spIdx]));
    }});
    S.push_back({springMs + 500, [=]() mutable {
        check(!expose_.isOpen() && GetForegroundWindow() == (*spWins)[1], "…then that window comes to the front");
        expose_.testFileLeave();
        // Одно окно, и оно свёрнуто: значок программы разворачивает его
        DestroyWindow((*spWins)[0]);
        ShowWindow((*spWins)[1], SW_MINIMIZE);
    }});
    S.push_back({1500, [=]() mutable {
        check(IsIconic((*spWins)[1]) != FALSE, "spring-loading: the window is minimized");
        *spIdx = dock_.testItemWithWindow((*spWins)[1], false);
        check(*spIdx >= 0, "…its app icon is still in the Dock");
        dock_.testFileOver(*spIdx);
    }});
    S.push_back({springMs + 1000, [=]() mutable {
        check(!IsIconic((*spWins)[1]) && GetForegroundWindow() == (*spWins)[1],
              "a file held over the icon of an app with one minimized window brings it back to the front");
        check(!expose_.isOpen(), "…without App Exposé (one window)");
        dock_.testFileLeave();
        ShowWindow((*spWins)[1], SW_MINIMIZE);
    }});
    S.push_back({1500, [=]() mutable {
        *spIdx = dock_.testItemWithWindow((*spWins)[1], true);
        check(*spIdx >= 0, "spring-loading: the minimized window has a thumbnail in the Dock");
        check(dock_.testFileOver(*spIdx) == DROPEFFECT_NONE, "…the thumbnail takes no file (it only waits)");
    }});
    S.push_back({150, [=]() mutable { dock_.testFileLeave(); }}); // ушли раньше срока
    S.push_back({springMs + 300, [=]() mutable {
        check(IsIconic((*spWins)[1]) != FALSE, "leaving the thumbnail before the delay does nothing");
        const size_t before = dock_.testInfo().names.size();
        dock_.testFileOver(*spIdx, true); // бросили на миниатюру
        check(dock_.testInfo().names.size() == before && IsIconic((*spWins)[1]), "a file dropped on a thumbnail changes nothing");
        dock_.testFileOver(*spIdx);
    }});
    S.push_back({springMs + 1000, [=]() mutable {
        check(!IsIconic((*spWins)[1]) && GetForegroundWindow() == (*spWins)[1], "a file held over the thumbnail brings the window back");
        dock_.testFileLeave();
        for (HWND w : *spWins)
            if (IsWindow(w)) DestroyWindow(w);
        spWins->clear();
    }});

    section("stacks");
    // 4д. Стопка «Загрузки» (если пользователь убрал её из Dock — сетка открывается напрямую)
    S.push_back({100, [=]() mutable {
        auto t = dock_.testInfo();
        int idx = -1;
        for (size_t k = 0; k < t.names.size(); ++k)
            if (t.names[k] == L"Загрузки") idx = (int)k;
        if (idx >= 0) {
            dock_.testMouse(WM_LBUTTONDOWN, (t.icons[idx].cx() - t.platter.x) / t.platter.w);
            dock_.testMouse(WM_LBUTTONUP, (t.icons[idx].cx() - t.platter.x) / t.platter.w);
            return;
        }
        note("Downloads stack: not in this Dock (the user removed it) — opening the grid directly");
        PWSTR downloads = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &downloads))) {
            stack_.open(downloads, L"Загрузки", POINT{dockMonitor_.rect.right - 200, dockMonitor_.rect.bottom - 120}, dockMonitor_,
                        backdropFor(dockMonitor_.handle), DockEdge::Bottom, "added");
            CoTaskMemFree(downloads);
        }
    }});
    S.push_back({1200, [=]() mutable {
        check(stack_.isOpen(), "clicking the stack opens the grid");
        note("stack items: " + std::to_string(stack_.itemCount()));
        stack_.requestSnapshot(dir + L"stack.png", nullptr);
        requestFrame();
    }});
    S.push_back({400, [=]() mutable { stack_.hide(); }});
    // Порядок файлов стопки («Сортировать» в её меню, как у Mac): по имени, по типу, по дате изменения
    S.push_back({200, [=]() mutable {
        const std::wstring folder = dir + L"stack-sort";
        CreateDirectoryW(folder.c_str(), nullptr);
        for (auto [file, minutes] : {std::pair{L"a.txt", 3}, std::pair{L"b.png", 1}, std::pair{L"c.txt", 2}}) {
            HANDLE h = CreateFileW((folder + L"\\" + file).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            FILETIME ft;
            GetSystemTimeAsFileTime(&ft);
            ULARGE_INTEGER u{{ft.dwLowDateTime, ft.dwHighDateTime}};
            u.QuadPart -= (ULONGLONG)minutes * 60 * 10000000;
            ft = FILETIME{u.LowPart, u.HighPart};
            SetFileTime(h, nullptr, nullptr, &ft);
            CloseHandle(h);
        }
        auto order = [&](const std::string& sort) {
            stack_.open(folder, L"Stack", POINT{dockMonitor_.rect.left + 700, dockMonitor_.rect.bottom - 120}, dockMonitor_,
                        backdropFor(dockMonitor_.handle), DockEdge::Bottom, sort);
            std::wstring names;
            for (int i = 0; i < stack_.itemCount(); ++i) names += stack_.itemName(i) + L" ";
            stack_.hide(false);
            return names;
        };
        check(order("name") == L"a.txt b.png c.txt ", "stack sorted by name");
        check(order("kind") == L"b.png a.txt c.txt ", "stack sorted by kind");
        check(order("modified") == L"b.png c.txt a.txt ", "stack sorted by date modified, newest first");
        for (const wchar_t* file : {L"a.txt", L"b.png", L"c.txt"}) DeleteFileW((folder + L"\\" + file).c_str());
        RemoveDirectoryW(folder.c_str());
    }});

    section("settings-app");
    // 4е. «Системные настройки» — отдельное приложение (--app settings, src/settings): ссылки ms-settings ведут в него,
    // его собственная самопроверка проходит целиком (её строки — ниже, «settings app: …»), окно видно в Dock под своим
    // именем. user.json не трогается: приложение в режиме самопроверки только смотрит.
    // Окна прошлых разделов — окна самой оболочки (её события WindowTracker не слышит): их значок «Tahoeshell» мог ещё
    // стоять в Dock и забирать себе «Параметры» Windows — сначала список окон заново, и пусть значок уйдёт
    S.push_back({150, [=]() mutable { tracker_.testRescan(); }});
    S.push_back({700, [=]() mutable {
        check(prefs::pageForUri(L"ms-settings:network-wifi") == "wifi", "ms-settings:network-wifi opens our Wi-Fi pane");
        check(prefs::pageForUri(L"ms-settings:sound") == "sound", "ms-settings:sound opens our Sound pane");
        check(prefs::pageForUri(L"ms-settings:") == "general", "ms-settings: opens System Settings");
        check(prefs::pageForUri(L"ms-settings:holographic").empty(), "pages we do not have stay with Windows Settings");
        check(settingsAppArgs().find(L"--app settings") != std::wstring::npos, "System Settings have a launch command");
        check(!settingsAppIconPath(dev_).empty(), "System Settings icon is drawn for the Dock");
        // «Параметры» Windows — окна тех же «Системных настроек»: один значок в Dock и одно имя в строке меню (как у Mac)
        {
            AppIdentity ws;
            ws.aumid = L"windows.immersivecontrolpanel_cw5n1h2txyewy!microsoft.windows.immersivecontrolpanel";
            ws.exePath = L"c:\\windows\\immersivecontrolpanel\\systemsettings.exe";
            check(dock_.appNameFor(ws) == lang::tr(L"Системные настройки"), "Windows Settings windows belong to System Settings in the Dock");
            AppIdentity other;
            other.exePath = L"c:\\test\\tahoe-test-7d1f.exe";
            check(dock_.appNameFor(other).empty(), "other apps are not taken into System Settings");
        }
        // Рамки UWP (ApplicationFrameWindow): пустая служебная — не окно приложения (раньше её опознавал любой CoreWindow —
        // так в Dock появлялись «Параметры»); рамка, куда приложение ещё не загрузилось, — по своему AUMID, без exe рамки
        {
            HINSTANCE inst = GetModuleHandleW(nullptr);
            WNDCLASSW wc{};
            wc.lpfnWndProc = DefWindowProcW;
            wc.hInstance = inst;
            wc.lpszClassName = L"ApplicationFrameWindow";
            RegisterClassW(&wc);
            if (HWND f = CreateWindowExW(0, wc.lpszClassName, L"", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, inst, nullptr)) {
                check(identifyWindow(f).empty(), "UWP frames: an empty frame is not an app window");
                ComPtr<IPropertyStore> store;
                PROPVARIANT pv;
                if (SUCCEEDED(SHGetPropertyStoreForWindow(f, IID_PPV_ARGS(&store))) && SUCCEEDED(InitPropVariantFromString(L"TahoeShell.TestFrame", &pv))) {
                    store->SetValue(PKEY_AppUserModel_ID, pv);
                    PropVariantClear(&pv);
                    const AppIdentity id = identifyWindow(f);
                    check(id.aumid == L"TahoeShell.TestFrame" && id.exePath.empty(), "UWP frames: a frame still loading its app is known by its AUMID");
                    PropVariantInit(&pv);
                    store->SetValue(PKEY_AppUserModel_ID, pv); // убрать свойство до уничтожения окна
                }
                DestroyWindow(f);
            }
            UnregisterClassW(wc.lpszClassName, inst);
        }
        // Значки Apple из выгрузки с Mac (если она есть на этом компьютере): Проводник — Finder, Корзина, программа без
        // двойника на Mac — со своим значком, значок Настроек 20 pt — холст 24 px, как рисует Mac
        if (appleicons::available()) {
            using appleicons::Style;
            const std::wstring finder = appleicons::forWindowsApp(L"Проводник", L"C:\\Windows\\explorer.exe", L"", Style::Default, 256);
            check(finder.find(L"\\Finder.app\\icon@256.png") != std::wstring::npos, "Apple icons: File Explorer gets the Finder icon");
            check(!appleicons::trash(false, Style::Default, 256).empty() && !appleicons::trash(true, Style::Default, 256).empty(),
                  "Apple icons: empty and full Trash");
            check(appleicons::forWindowsApp(L"TahoeShell Test 7d1f", L"C:\\Test\\tahoe-test-7d1f.exe", L"", Style::Default, 256).empty(),
                  "Apple icons: an app without a Mac twin keeps its own icon");
            float canvas = 0;
            check(!appleicons::settingsIcon(L"Wi-Fi.appex", Style::Default, 20, &canvas).empty() && std::fabs(canvas - 24) < 0.01f,
                  "Apple icons: a 20 pt Settings icon is the 24 px canvas, like on the Mac");
        } else {
            note("Apple icons: no export from a Mac on this computer, skipped");
        }
        // Значки программ этого ПК с их Mac-версий (platform/MacIcons) — всё в папке проверки, выгрузка не трогается:
        // скрипт для Mac получает список; архив как с Mac принимается, а папка «..» из чужого архива — нет
        {
            namespace fs = std::filesystem;
            auto readAll = [](const fs::path& p) {
                std::ifstream f(p, std::ios::binary);
                return std::string(std::istreambuf_iterator<char>(f), {});
            };
            auto writeAll = [](const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; };
            const fs::path script = fs::path(dir) / L"mac-icons-script.js";
            const bool made = !macicons::writeMacScript(opts_.configDir, {{L"TahoeShell Test 7d1f", L"tahoe-test-7d1f.exe"}}, script.wstring()).empty();
            const std::string body = readAll(script);
            check(made && body.find("TahoeShell Test 7d1f") != std::string::npos && body.find("/*TAHOESHELL_LIST*/") == std::string::npos,
                  "Mac icons: the Mac script gets this PC's list of apps");
            // Распаковка deflate: сжатое своим же deflate (повторы, случайные байты, длинные совпадения) — обратно байт в байт
            {
                std::vector<uint8_t> raw(300000);
                uint32_t seed = 12345;
                for (size_t i = 0; i < raw.size(); ++i) {
                    seed = seed * 1103515245u + 12345u;
                    raw[i] = i % 7000 < 3000 ? (uint8_t)(seed >> 24) : (uint8_t)("TahoeShell "[i % 11]);
                }
                const std::vector<uint8_t> packed = zip::deflate(raw.data(), raw.size());
                std::vector<uint8_t> back;
                check(zip::inflate(packed.data(), packed.size(), back, raw.size()) && back == raw && !zip::inflate(packed.data(), packed.size() / 2, back, raw.size()),
                      "zip: what deflate packs, inflate unpacks byte for byte; a cut stream is refused");
            }
            std::error_code ec;
            // Архив — в папке с русскими буквами: tar.exe Windows такие пути не открывал
            const fs::path src = fs::path(dir) / L"mac-icons-src", dest = fs::path(dir) / L"mac-icons-dest", archive = fs::path(dir) / L"значки с Mac.zip";
            fs::remove_all(src, ec);
            fs::remove_all(dest, ec);
            fs::remove(archive, ec);
            std::string png("\x89PNG\r\n\x1a\n", 8);
            for (int i = 0; i < 4000; ++i) png += (char)(i % 13 == 0 ? i * 7 : 'a' + i % 5);
            for (const wchar_t* style : {L"Default", L"Dark"}) {
                fs::create_directories(src / L"TahoeIcons4" / style / L"apps" / L"TahoeTest.app", ec);
                writeAll(src / L"TahoeIcons4" / style / L"apps" / L"TahoeTest.app" / L"icon@32.png", png);
                writeAll(src / L"TahoeIcons4" / style / L"apps" / L"TahoeTest.app" / L"notes.txt", "not an icon");
            }
            writeAll(src / L"TahoeIcons4" / L"apps.json",
                     R"([{"windows": "TahoeShell Test 7d1f", "exe": "tahoe-test-7d1f.exe", "folder": "TahoeTest.app", "name": "TahoeTest"},)"
                     R"( {"windows": "Escape", "folder": "..", "name": "Escape"}])");
            std::wstring error;
            zip::create(archive.wstring(), {(src / L"TahoeIcons4").wstring()}, {}, error);
            const int added = macicons::importArchive(archive.wstring(), &error, dest.wstring());
            check(added == 1 && readAll(dest / L"Dark" / L"apps" / L"TahoeTest.app" / L"icon@32.png") == png &&
                      !fs::exists(dest / L"Dark" / L"apps" / L"TahoeTest.app" / L"notes.txt") &&
                      readAll(dest / L"index-extra.json").find("TahoeShell Test 7d1f") != std::string::npos,
                  "Mac icons: an archive from the Mac is taken in, only its PNG icons (" + std::to_string(added) + " apps " + narrow(error) + ")");
            fs::remove_all(src, ec);
            fs::remove_all(dest, ec);
            fs::remove(archive, ec);
            // Подбор Mac-версии: названия сравниваются без разрядности и версии, издатель — по идентификаторам (Valve —
            // com.valvesoftware.steam, у ByteDance — её марка Lemon); одноимённая чужая программа не подходит
            check(macicons::appKey(L"REAPER (x64)") == macicons::appKey(L"Reaper") &&
                      macicons::appKey(L"FL Studio 21") == macicons::appKey(L"FL Studio") &&
                      macicons::appKey(L"Telegram Desktop") == macicons::appKey(L"Telegram"),
                  "Mac icons: app names are compared without bitness, version and Desktop");
            check(macicons::samePublisher(L"Valve Corporation", L"steam store.steampowered.com com.valvesoftware.steam") &&
                      macicons::samePublisher(L"ByteDance Pte. Ltd.", L"capcut capcut.com com.lemon.lvoverseas") &&
                      !macicons::samePublisher(L"Microsoft", L"copilot-money copilot.money com.copilot.production") &&
                      !macicons::samePublisher(L"Waves Audio Ltd.", L"element element.io im.riot.app") && macicons::samePublisher(L"", L"anything"),
                  "Mac icons: the publisher tells apart programs with the same name");
            // Ответ поиска App Store (заготовленный, без сети): Microsoft Copilot подходит Copilot от Microsoft, а
            // Copilot Money (и программа для iPhone) — нет
            const Json money = Json::parse(R"({"kind": "software", "trackName": "Copilot: Track & Budget Money", "artistName": "Copilot Money, Inc.",
                                                "sellerName": "Copilot Money, Inc.", "bundleId": "com.copilot.production", "artworkUrl512": "https://x/a.png/512x512bb.jpg"})");
            const Json money2 = Json::parse(R"({"kind": "mac-software", "trackName": "Copilot", "artistName": "Copilot Money, Inc.",
                                                 "sellerName": "Copilot Money, Inc.", "bundleId": "com.copilot.production", "artworkUrl512": "https://x/a.png/512x512bb.png"})");
            const Json ms = Json::parse(R"({"kind": "mac-software", "trackName": "Microsoft Copilot", "artistName": "Microsoft Corporation",
                                             "sellerName": "Microsoft Corporation", "bundleId": "com.microsoft.copilot-mac", "artworkUrl512": "https://x/a.png/512x512bb.png"})");
            const macicons::WantedApp copilot{L"Copilot", L"", L"Microsoft"};
            check(appstore::fits(copilot, ms) && !appstore::fits(copilot, money) && !appstore::fits(copilot, money2),
                  "App Store icons: Microsoft Copilot for Copilot by Microsoft, not Copilot Money");
            // Переименованная пользователем программа (FL Studio в Dock — «Logic Pro»): верим названию, а не издателю exe
            const Json logic = Json::parse(R"({"kind": "mac-software", "trackName": "Logic Pro", "artistName": "Apple", "sellerName": "Apple Inc.",
                                                "bundleId": "com.apple.logic10", "artworkUrl512": "https://x/a.png/512x512bb.png"})");
            check(appstore::fits(macicons::WantedApp{L"Logic Pro", L"", L"", true}, logic) &&
                      !appstore::fits(macicons::WantedApp{L"Logic Pro", L"FL64.exe", L"Image-Line"}, logic),
                  "App Store icons: a Dock item renamed by the user gets the icon of its name");
        }
        const std::wstring sdir = dir + L"settings-app";
        CreateDirectoryW(sdir.c_str(), nullptr);
        DeleteFileW((sdir + L"\\settings-selftest.log").c_str());
        std::wstring cmd = L"\"" + settingsAppExe() + L"\" " + settingsAppArgs() + L" --self-test \"" + sdir + L"\"";
        if (lang::en()) cmd += L" --lang en"; // английская самопроверка — и у приложения Настроек
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        prefsTest_ = nullptr;
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            prefsTest_ = pi.hProcess;
        }
        check(prefsTest_ != nullptr, "System Settings self-test starts");
        prefsWaits_ = 0;
        dockSawSettings_ = false;
    }});
    S.push_back({1000, [=]() mutable {
        // Ждём конца самопроверки приложения (до 5 минут); пока ждём — его окно должно появиться в Dock
        if (!dockSawSettings_) dockSawSettings_ = dock_.testHasItem(L"Системные настройки");
        if (prefsTest_ && WaitForSingleObject(prefsTest_, 0) == WAIT_TIMEOUT && ++prefsWaits_ < 300) {
            --testIndex_;
            return;
        }
        if (prefsTest_) {
            CloseHandle(prefsTest_);
            prefsTest_ = nullptr;
        }
        check(dockSawSettings_, "System Settings show in the Dock under their own name");
        bool ok = false;
        const std::string log = readFileUtf8(dir + L"settings-app\\settings-selftest.log", &ok);
        check(ok, "System Settings self-test wrote its log");
        size_t pos = 0;
        while (ok && pos < log.size()) {
            size_t end = log.find('\n', pos);
            if (end == std::string::npos) end = log.size();
            const std::string line = log.substr(pos, end - pos);
            pos = end + 1;
            if (line.rfind("[PASS] ", 0) == 0) check(true, "settings app: " + line.substr(7));
            else if (line.rfind("[FAIL] ", 0) == 0) check(false, "settings app: " + line.substr(7));
        }
    }});

    section("cc-elements");
    // 4ж. Элементы управления: все элементы в Пункте управления, галерея «Изменить элементы управления», режим правки
    // (добавить, убрать, перетащить из галереи), элемент в строке меню. Всё — только в памяти (user.json не трогаем)
    auto shotBefore = std::make_shared<std::pair<int, int>>(-1, -1);  // «Снимок экрана» до «Размер → Средний»
    auto focusBefore = std::make_shared<std::pair<int, int>>(-1, -1); // и «Фокусирование» (сосед в стандартной раскладке)
    S.push_back({200, [=]() mutable {
        std::vector<ModuleSlot> all;
        for (const ControlInfo& c : controlCatalog()) all.push_back(ModuleSlot{c.key, sizeKey(c.gallerySize)});
        cc_.testSetModules(std::optional<std::vector<ModuleSlot>>(all));
        if (!bars_.empty() && !cc_.isOpen()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({800, [=]() mutable {
        check(cc_.isOpen() && cc_.testModuleCount() == (int)controlCatalog().size(), "Control Center lays out every control");
        cc_.requestSnapshot(dir + L"cc-all.png", nullptr);
        requestFrame();
    }});
    S.push_back({400, [=]() mutable {
        // Кнопки — квадратами 2×2 и плитками 2×1
        std::vector<ModuleSlot> big;
        for (const char* k : {"lockScreen", "screenSaver", "quickNote", "tileLeftRight", "recordScreen", "printCenter"})
            big.push_back(ModuleSlot{k, "large"});
        for (const char* k : {"alarm", "voiceMemos", "magnifier", "liveCaptions", "battery", "autohideDock"}) big.push_back(ModuleSlot{k, "medium"});
        for (const char* k : {"wifi", "bluetooth", "focus", "battery", "appearance"}) big.push_back(ModuleSlot{k, "small"});
        big.push_back(ModuleSlot{"sound", "medium"});
        big.push_back(ModuleSlot{"display", "medium"});
        cc_.testSetModules(std::optional<std::vector<ModuleSlot>>(big));
    }});
    S.push_back({500, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-sizes.png", nullptr);
        requestFrame();
    }});
    // Каждый элемент в каждом своём размере — снимки для проверки вида (cc-size-<размер>-<n>.png)
    for (ControlSize size : {ControlSize::Small, ControlSize::Medium, ControlSize::Large}) {
        std::vector<std::string> keys;
        for (const ControlInfo& ci : controlCatalog())
            if (sizeAllowed(ci, size)) keys.push_back(ci.key);
        const size_t per = size == ControlSize::Small ? 16 : size == ControlSize::Medium ? 12 : 8;
        for (size_t start = 0, n = 1; start < keys.size(); start += per, ++n) {
            std::vector<ModuleSlot> group;
            for (size_t i = start; i < std::min(keys.size(), start + per); ++i) group.push_back(ModuleSlot{keys[i], sizeKey(size)});
            const std::wstring name = dir + L"cc-size-" + widen(sizeKey(size)) + L"-" + std::to_wstring(n) + L".png";
            S.push_back({250, [=]() mutable { cc_.testSetModules(std::optional<std::vector<ModuleSlot>>(group)); }});
            S.push_back({400, [=]() mutable {
                cc_.requestSnapshot(name, nullptr);
                requestFrame();
            }});
        }
    }
    S.push_back({300, [=]() mutable {
        cc_.testSetModules(std::nullopt);
        startEditingControls();
    }});
    S.push_back({100, [=]() mutable {
        // Сравнение с кадрами Mac (--backdrop): окно галереи — ровно там же, где на Mac пользователя (592, 46)
        if (!opts_.backdropImage.empty() && gallery_.isOpen()) {
            const RECT cr = gallery_.contentRect();
            gallery_.moveBy(592 - cr.left, 46 - cr.top);
        }
        // [M] rec15/16: окно галереи не двигается — тянуть за пустое место бесполезно
        const RECT before = gallery_.testRect();
        gallery_.testMouse(WM_LBUTTONDOWN, 400, 860);
        gallery_.testMouse(WM_MOUSEMOVE, 300, 700);
        gallery_.testMouse(WM_LBUTTONUP, 300, 700);
        const RECT after = gallery_.testRect();
        check(EqualRect(&before, &after) != FALSE, "the gallery window stays put when dragged by empty space");
    }});
    S.push_back({400, [=]() mutable {
        check(gallery_.isOpen(), "«Edit Controls» opens the gallery window");
        check(cc_.isOpen() && cc_.editing(), "Control Center switches to edit mode");
        note("gallery: " + std::to_string(gallery_.testSectionCount()) + " sections, " + std::to_string(gallery_.testItemCount()) + " items");
        check(gallery_.testSectionCount() >= 15, "gallery lists the suggestions and every category");
        gallery_.requestSnapshot(dir + L"gallery.png", nullptr);
        cc_.requestSnapshot(dir + L"cc-edit-badges.png", nullptr);
        requestFrame();
    }});
    S.push_back({1100, [=]() mutable {
        check(cc_.editDim() > 0.05f, "edit mode dims the screen behind the panels");
        cc_.requestSnapshot(dir + L"cc-edit.png", nullptr);
        saveScreenPng(dev_, bars_.empty() ? dockMonitor_.rect : bars_.front()->monitor().rect, dir + L"edit-screen.png");
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        const int n = gallery_.testSearch(L"окна");
        check(n >= 3 && n < gallery_.testItemCount() + 100, "gallery search filters controls (" + std::to_string(n) + " for «окна»)");
        gallery_.requestSnapshot(dir + L"gallery-search.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        check(gallery_.testSearch(L"zzzz") == 0, "gallery search with no matches is empty");
        gallery_.testSearch(L"");
        int desktop = 0;
        for (size_t i = 0; i < controlCategories().size(); ++i)
            if (std::string_view(controlCategories()[i].key) == "desktop") desktop = (int)i;
        gallery_.testSelectCategory(desktop);
    }});
    S.push_back({300, [=]() mutable {
        check(gallery_.testSectionCount() == 1, "choosing a category shows only its controls");
        gallery_.requestSnapshot(dir + L"gallery-category.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        gallery_.testSelectCategory(-1);
        gallery_.testWheel(-WHEEL_DELTA * 3); // три щелчка колеса к себе
        check(gallery_.testScrollTarget() > 1 && gallery_.testScrollShown() < gallery_.testScrollTarget() - 1,
              "wheel scrolling in the gallery is animated, not a jump");
    }});
    S.push_back({700, [=]() mutable {
        check(std::abs(gallery_.testScrollShown() - gallery_.testScrollTarget()) < 1, "smooth scrolling comes to rest at the target");
        gallery_.testScroll(700);
    }});
    S.push_back({300, [=]() mutable {
        gallery_.requestSnapshot(dir + L"gallery-scrolled.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        gallery_.testScroll(-2000);
        float x = 0, y = 0;
        if (gallery_.testItemCenter(ControlId::Battery, x, y)) gallery_.testMouse(WM_MOUSEMOVE, x, y);
    }});
    S.push_back({500, [=]() mutable {
        gallery_.requestSnapshot(dir + L"gallery-hover.png", nullptr);
        requestFrame();
    }});
    auto before = std::make_shared<int>(0);
    S.push_back({200, [=]() mutable {
        *before = cc_.testModuleCount();
        check(!cc_.contains(ControlId::Battery), "battery is not in Control Center yet");
        cc_.addControl(ControlId::Battery, ControlSize::Medium);
    }});
    S.push_back({500, [=]() mutable {
        check(cc_.contains(ControlId::Battery) && cc_.testModuleCount() == *before + 1, "«Add to Control Center» puts the control in");
        cc_.requestSnapshot(dir + L"cc-edit-added.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable { check(cc_.testRemoveBadge(ControlId::Battery), "battery has a remove badge"); }});
    S.push_back({500, [=]() mutable {
        check(!cc_.contains(ControlId::Battery) && cc_.testModuleCount() == *before, "the «−» badge removes the control");
        // Перетаскивание из галереи: «Заблокировать экран» — в пустую ячейку внизу Пункта управления
        const RECT cr = cc_.contentRect();
        const float s = cc_.scale();
        const auto& c = cfg_.theme().controlCenter;
        const int rows = (int)std::round((cr.bottom - cr.top) / s / (c.cell + c.gap));
        const POINT drop{cr.left + (LONG)std::round((c.cell * 0.5f) * s), cr.top + (LONG)std::round(((rows - 1) * (c.cell + c.gap) + c.cell * 0.5f) * s)};
        galleryDrag(ControlGallery::Drag::Begin, ControlId::LockScreen, ControlSize::Small, POINT{drop.x - 300, drop.y});
        galleryDrag(ControlGallery::Drag::Move, ControlId::LockScreen, ControlSize::Small, drop);
    }});
    S.push_back({300, [=]() mutable {
        check(ghost_.isOpen(), "the dragged control follows the pointer");
        cc_.requestSnapshot(dir + L"cc-edit-drop-target.png", nullptr);
        saveScreenPng(dev_, bars_.empty() ? dockMonitor_.rect : bars_.front()->monitor().rect, dir + L"edit-drag-screen.png");
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        const RECT cr = cc_.contentRect();
        const float s = cc_.scale();
        const auto& c = cfg_.theme().controlCenter;
        const int rows = (int)std::round((cr.bottom - cr.top) / s / (c.cell + c.gap));
        galleryDrag(ControlGallery::Drag::Drop, ControlId::LockScreen, ControlSize::Small,
                    POINT{cr.left + (LONG)std::round((c.cell * 0.5f) * s), cr.top + (LONG)std::round(((rows - 1) * (c.cell + c.gap) + c.cell * 0.5f) * s)});
    }});
    S.push_back({500, [=]() mutable {
        check(cc_.contains(ControlId::LockScreen), "dropping a control from the gallery puts it in Control Center");
        cc_.testRemoveBadge(ControlId::LockScreen);
    }});
    // Перестановка в самом Пункте управления: «Калькулятор» тянут мышью в пустую ячейку (ряд 6, колонка 3)
    S.push_back({400, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        float x = 0, y = 0;
        check(cc_.testModuleCenter(ControlId::Calculator, x, y), "calculator is in Control Center");
        const float tx = (c.cell + c.gap) * 3 + c.cell * 0.5f, ty = (c.cell + c.gap) * 6 + c.cell * 0.5f;
        cc_.testMouse(WM_LBUTTONDOWN, x, y);
        cc_.testMouse(WM_MOUSEMOVE, x + 8, y + 8);
        cc_.testMouse(WM_MOUSEMOVE, (x + tx) * 0.5f, (y + ty) * 0.5f);
        cc_.testMouse(WM_MOUSEMOVE, tx, ty);
    }});
    S.push_back({250, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-edit-moving.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        cc_.testMouse(WM_LBUTTONUP, (c.cell + c.gap) * 3 + c.cell * 0.5f, (c.cell + c.gap) * 6 + c.cell * 0.5f);
    }});
    S.push_back({600, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        float x = 0, y = 0;
        cc_.testModuleCenter(ControlId::Calculator, x, y);
        const float tx = (c.cell + c.gap) * 3 + c.cell * 0.5f, ty = (c.cell + c.gap) * 6 + c.cell * 0.5f;
        check(std::abs(x - tx) < 1 && std::abs(y - ty) < 1, "a module dragged inside Control Center lands in the empty cell");
        cc_.requestSnapshot(dir + L"cc-edit-moved.png", nullptr);
        // [M] rec16: модуль кладут на занятое место — тот, кого он накрыл, съезжает вниз (и сталкивает тех, кто ниже).
        // «Калькулятор» — на ряд «Дисплея» (ряд 4): «Дисплей» → ряд 5, «Звук» → ряд 6
        float cx = 0, cy = 0;
        cc_.testModuleCenter(ControlId::Calculator, cx, cy);
        const float tx2 = c.cell * 0.5f, ty2 = (c.cell + c.gap) * 4 + c.cell * 0.5f;
        cc_.testMouse(WM_LBUTTONDOWN, cx, cy);
        cc_.testMouse(WM_MOUSEMOVE, cx - 8, cy - 8);
        cc_.testMouse(WM_MOUSEMOVE, tx2, ty2);
    }});
    S.push_back({350, [=]() mutable {
        int col = -1, row = -1;
        cc_.testModuleCell(ControlId::Display, col, row);
        check(row == 5, "while dragging, the module under the drop place already moves down (preview)");
        cc_.requestSnapshot(dir + L"cc-edit-pushing.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        const auto& c = cfg_.theme().controlCenter;
        cc_.testMouse(WM_LBUTTONUP, c.cell * 0.5f, (c.cell + c.gap) * 4 + c.cell * 0.5f);
    }});
    S.push_back({600, [=]() mutable {
        int col = -1, row = -1, dRow = -1, sRow = -1, dc = 0;
        cc_.testModuleCell(ControlId::Calculator, col, row);
        cc_.testModuleCell(ControlId::Display, dc, dRow);
        cc_.testModuleCell(ControlId::Sound, dc, sRow);
        check(col == 0 && row == 4 && dRow == 5 && sRow == 6, "dropping on an occupied place pushes the modules below down");
        cc_.requestSnapshot(dir + L"cc-edit-pushed.png", nullptr);
        // Меню «Размер»: «Снимок экрана» 1×1 → 2×1 — растёт вправо (у правого края — влево), то, что он накрыл, съезжает вниз.
        // Раскладка — пользователя (самопроверка читает его Пункт управления): где элемент и сосед — запоминаем
        cc_.testModuleCell(ControlId::Screenshot, shotBefore->first, shotBefore->second);
        cc_.testModuleCell(ControlId::Focus, focusBefore->first, focusBefore->second);
        cc_.setModuleSize(ControlId::Screenshot, ControlSize::Medium);
    }});
    S.push_back({110, [=]() mutable {
        cc_.requestSnapshot(dir + L"cc-resize-mid.png", nullptr);
        requestFrame();
    }});
    S.push_back({600, [=]() mutable {
        int col = -1, row = -1, fc = -1, fr = -1;
        ControlSize size = ControlSize::Small;
        cc_.testModuleCell(ControlId::Screenshot, col, row, &size);
        cc_.testModuleCell(ControlId::Focus, fc, fr);
        const int was = shotBefore->first, wasRow = shotBefore->second;
        note("screenshot was at " + std::to_string(was) + "," + std::to_string(wasRow) + ", now " + std::to_string(col) + "," +
             std::to_string(row) + "; focus was at " + std::to_string(focusBefore->first) + "," + std::to_string(focusBefore->second) +
             ", now " + std::to_string(fc) + "," + std::to_string(fr));
        check(size == ControlSize::Medium && row == wasRow && (col == was || (was == 3 && col == 2)),
              "«Size → Medium» makes the control 2×1 in place (towards the free side at the right edge)");
        // Сосед, на чьё место он вырос (стандартная раскладка: «Фокусирование» справа), — ниже; не было соседа — проверять нечего
        const bool covered = focusBefore->second == wasRow && focusBefore->first == (col == was ? was + 1 : was - 1);
        if (covered) check(fr > wasRow && fc == focusBefore->first, "a resized control pushes the module it covers down");
        else note("nothing stood where it grew — no module to push down");
        cc_.requestSnapshot(dir + L"cc-resize-medium.png", nullptr);
        cc_.setModuleSize(ControlId::Screenshot, ControlSize::Large);
    }});
    S.push_back({600, [=]() mutable {
        ControlSize size = ControlSize::Small;
        int col = -1, row = -1;
        cc_.testModuleCell(ControlId::Screenshot, col, row, &size);
        check(size == ControlSize::Large, "«Size → Large» makes the control 2×2");
        cc_.requestSnapshot(dir + L"cc-resize-large.png", nullptr);
        cc_.setModuleSize(ControlId::Screenshot, ControlSize::Small);
        cc_.testRightClick(ControlId::Calculator); // правая кнопка — меню модуля
    }});
    S.push_back({300, [=]() mutable {
        MenuPanel* p = menus_.panelAt(0);
        const bool ok = p && p->count() == 8 && p->item(0).header && p->item(0).title == L"Размер" && p->item(1).checked &&
                        p->item(1).title == L"Мелкий" && p->item(3).title == L"Крупный" && p->item(5).title == L"Скопировать в строку меню" &&
                        p->item(7).title == L"Удалить";
        check(ok, "right click on a module opens «Size · Copy to menu bar · Remove»");
        menus_.requestSnapshot(dir + L"cc-module-menu.png", nullptr, 0);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        menus_.closeAll(false);
        cc_.testRightClick(ControlId::WiFi);
    }});
    S.push_back({250, [=]() mutable {
        MenuPanel* p = menus_.panelAt(0);
        bool large = false;
        for (int i = 0; p && i < p->count(); ++i) large |= p->item(i).title == L"Крупный";
        check(p && !large && p->count() == 7, "Wi-Fi offers only the small and the medium size");
        menus_.closeAll(false);
        // «−» у «Калькулятора»: его ячейка стоит пустой ~1 с, потом в ней появляется круг [M] rec16
        cc_.testRemoveBadge(ControlId::Calculator);
    }});
    S.push_back({150, [=]() mutable { check(!cc_.testSlotVisible(0, 4), "a removed module leaves its cells blank for a moment"); }});
    S.push_back({1300, [=]() mutable {
        check(cc_.testSlotVisible(0, 4), "then an empty slot appears in its place");
        cc_.requestSnapshot(dir + L"cc-edit-after-remove.png", nullptr);
        // Элемент в строке меню
        setMenuBarControl(ControlId::Stopwatch, true);
    }});
    S.push_back({400, [=]() mutable {
        const auto& list = cfg_.theme().menuBar.controls;
        check(std::find(list.begin(), list.end(), "stopwatch") != list.end(), "«Add to menu bar» puts the control in the menu bar");
        if (!bars_.empty()) bars_.front()->requestSnapshot(dir + L"bar-control.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        setMenuBarControl(ControlId::Stopwatch, false);
        // Перетаскивание из галереи на строку меню (мимо Пункта управления): «Таймер» встаёт в строку меню
        if (bars_.empty()) return;
        const RECT r = bars_.front()->monitor().rect;
        const POINT drop{(r.left + r.right) / 2, r.top + 6};
        galleryDrag(ControlGallery::Drag::Begin, ControlId::Timer, ControlSize::Small, POINT{drop.x, drop.y + 300});
        galleryDrag(ControlGallery::Drag::Move, ControlId::Timer, ControlSize::Small, drop);
        galleryDrag(ControlGallery::Drag::Drop, ControlId::Timer, ControlSize::Small, drop);
    }});
    S.push_back({400, [=]() mutable {
        const auto& list = cfg_.theme().menuBar.controls;
        check(std::find(list.begin(), list.end(), "timer") != list.end() && !ghost_.isOpen(),
              "dropping a control from the gallery on the menu bar puts it there");
        setMenuBarControl(ControlId::Timer, false);
        if (gallery_.onDone) gallery_.onDone(); // «Готово»
    }});
    S.push_back({600, [=]() mutable {
        check(!gallery_.isOpen() && cc_.isOpen() && !cc_.editing(), "«Done» closes the gallery and keeps Control Center open");
        check(cc_.editDim() < 0.02f, "the screen is no longer dimmed after «Done»");
        cc_.requestSnapshot(dir + L"cc-after-edit.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        if (!bars_.empty() && cc_.isOpen()) toggleControlCenter(bars_.front().get());
        cc_.testSetModules(std::nullopt);
        // «Показывать во время использования» [M] s8: «Дисплей» в строке меню — только при втором экране; «Всегда» — всегда
        setMenuBarControl(ControlId::Display, true);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        if (bars_.empty()) return;
        const RECT cc = bars_.front()->statusScreenRect(MenuBar::Status::ControlCenter);
        const RECT d = bars_.front()->controlScreenRect(ControlId::Display);
        check((GetSystemMetrics(SM_CMONITORS) > 1) == !EqualRect(&cc, &d), "menu bar «when active»: Display shows only with a second screen");
        cfg_.setMenuBarControlModeForTest("display", "always");
        for (auto& b : bars_) b->controlsChanged();
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        if (bars_.empty()) return;
        const RECT cc = bars_.front()->statusScreenRect(MenuBar::Status::ControlCenter);
        const RECT d = bars_.front()->controlScreenRect(ControlId::Display);
        check(!EqualRect(&cc, &d), "menu bar «always»: Display stays in the menu bar");
        cfg_.setMenuBarControlModeForTest("display", "active");
        setMenuBarControl(ControlId::Display, false);
    }});
    section("cc-edit");
    // Режим правки по кадрам экрана: галерея и затемнение приходят плавно и вместе, «Готово» не обрезает пустые ячейки
    auto ceTall = std::make_shared<LONG>(0);
    auto ceWall = std::make_shared<POINT>();
    auto ceCenter = std::make_shared<POINT>();
    // Самый большой скачок цвета точки за один кадр записи — доля всего изменения (1 — изменилась разом); −1 — почти не менялась
    auto ceJump = [](const ScreenProbe& probe, POINT p) {
        const auto frames = probe.frames();
        if (frames.size() < 2) return -1.0;
        auto rgb = [&](const ScreenProbe::Frame& f) {
            const uint32_t c = probe.colorAt(f, p);
            return std::array<int, 3>{(int)(c >> 16) & 255, (int)(c >> 8) & 255, (int)c & 255};
        };
        auto gap = [](const std::array<int, 3>& a, const std::array<int, 3>& b) {
            return std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]);
        };
        const int total = gap(rgb(frames.front()), rgb(frames.back()));
        if (total < 8) return -1.0;
        int most = 0;
        for (size_t i = 1; i < frames.size(); ++i) most = std::max(most, gap(rgb(frames[i - 1]), rgb(frames[i])));
        return (double)most / total;
    };
    // Когда цвет точки прошёл половину пути, мс от начала записи; −1 — почти не менялся
    auto ceMiddle = [](const ScreenProbe& probe, POINT p) {
        const auto frames = probe.frames();
        if (frames.size() < 2) return -1.0;
        auto sum = [&](const ScreenProbe::Frame& f) {
            const uint32_t c = probe.colorAt(f, p);
            return (int)((c >> 16) & 255) + (int)((c >> 8) & 255) + (int)(c & 255);
        };
        const int from = sum(frames.front()), to = sum(frames.back());
        if (std::abs(to - from) < 8) return -1.0;
        for (const auto& f : frames)
            if (std::abs(sum(f) - from) * 2 >= std::abs(to - from)) return f.ms;
        return -1.0;
    };
    S.push_back({300, [=]() mutable {
        if (!bars_.empty() && !cc_.isOpen()) toggleControlCenter(bars_.front().get());
        requestFrame();
    }});
    S.push_back({500, [=]() mutable {
        if (bars_.empty() || !cc_.isOpen()) return;
        const MonitorInfo& m = bars_.front()->monitor();
        *ceWall = POINT{m.rect.left + 120, (m.rect.top + m.rect.bottom) / 2};
        g_testProbe.start(m.handle, m.rect, 2);
    }});
    S.push_back({150, [=]() mutable {
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        startEditingControls();
        QueryPerformanceCounter(&t1);
        note("«Edit Controls» took " + std::to_string((t1.QuadPart - t0.QuadPart) * 1000.0 / freq_.QuadPart) + " ms of the window thread");
    }});
    S.push_back({800, [=]() mutable {
        g_testProbe.stop();
        const RECT g = gallery_.contentRect();
        *ceCenter = POINT{(g.left + g.right) / 2 + 100, (g.top + g.bottom) / 2};
        check(gallery_.testAppear() > 0.999f && cc_.testSlots() > 0.99f, "the gallery and the empty cells have arrived");
        if (cfg_.isDark()) check(gallery_.testLightTiles(), "dark appearance: the gallery's tile content is white, like its captions");
        double jump = ceJump(g_testProbe, *ceCenter);
        note("gallery appears: biggest change in one frame " + std::to_string(jump) + ", frames " + std::to_string(g_testProbe.frames().size()));
        check(jump < 0.6, "the gallery does not pop up in one frame");
        jump = ceJump(g_testProbe, *ceWall);
        note("screen dims: biggest change in one frame " + std::to_string(jump));
        check(jump < 0.6, "the screen does not dim in one frame");
        const double galleryAt = ceMiddle(g_testProbe, *ceCenter), dimAt = ceMiddle(g_testProbe, *ceWall);
        note("halfway: gallery at " + std::to_string(galleryAt) + " ms, dimming at " + std::to_string(dimAt) + " ms");
        check(galleryAt >= 0 && dimAt >= 0 && std::abs(galleryAt - dimAt) < 150, "the screen dims together with the gallery, not after it");
        gallery_.requestSnapshot(dir + L"cc-edit-gallery.png", nullptr);
        cc_.requestSnapshot(dir + L"cc-edit-before-done.png", nullptr);
        requestFrame();
    }});
    S.push_back({200, [=]() mutable {
        const RECT r = cc_.contentRect();
        *ceTall = r.bottom - r.top;
        g_testProbe.start(bars_.front()->monitor().handle, bars_.front()->monitor().rect, 2);
    }});
    S.push_back({150, [=]() mutable {
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        if (gallery_.onDone) gallery_.onDone(); // «Готово»
        QueryPerformanceCounter(&t1);
        note("«Done» took " + std::to_string((t1.QuadPart - t0.QuadPart) * 1000.0 / freq_.QuadPart) + " ms of the window thread");
    }});
    S.push_back({70, [=]() mutable {
        const RECT r = cc_.contentRect();
        check(r.bottom - r.top == *ceTall, "«Done»: the panel keeps its size while the empty cells melt (the edge doesn't cut them)");
        const float t = cc_.testSlots();
        check(t > 0.02f && t < 0.98f, "«Done»: the empty cells melt gradually (" + std::to_string(t) + " after 70 ms)");
        cc_.requestSnapshot(dir + L"cc-edit-melting.png", nullptr);
        requestFrame();
    }});
    S.push_back({800, [=]() mutable {
        g_testProbe.stop();
        const RECT r = cc_.contentRect();
        check(r.bottom - r.top < *ceTall, "…then the panel shrinks to its usual size");
        check(cc_.editDim() <= 0 && !gallery_.isOpen() && !gallery_.visible(), "the screen is bright again and the gallery has gone");
        double jump = ceJump(g_testProbe, *ceCenter);
        note("gallery leaves: biggest change in one frame " + std::to_string(jump));
        check(jump < 0.6, "the gallery does not vanish in one frame");
        jump = ceJump(g_testProbe, *ceWall);
        note("screen brightens: biggest change in one frame " + std::to_string(jump));
        check(jump < 0.6, "the dimming does not end in one frame");
        const auto frames = g_testProbe.frames();
        double longest = 0;
        for (size_t i = 1; i < frames.size(); ++i)
            if (frames[i].ms < 400) longest = std::max(longest, frames[i].ms - frames[i - 1].ms);
        note("after «Done»: longest pause between frames " + std::to_string(longest) + " ms");
    }});
    S.push_back({100, [=]() mutable {
        if (!bars_.empty() && cc_.isOpen()) toggleControlCenter(bars_.front().get());
        requestFrame();
    }});

    section("desktop-menu");
    // 4з. Меню рабочего стола (правый клик — меню Finder): состав меню по данным (без Проводника), меню Windows фона
    // (только чтение), действия с файлами и окна «Свойства», «Параметры вида», «Быстрый просмотр» — во временной
    // папке. Сам рабочий стол не трогаем: ни выделения, ни значков
    const std::wstring tmp = [] {
        std::wstring t = std::filesystem::temp_directory_path().wstring();
        wchar_t full[MAX_PATH];
        if (GetLongPathNameW(t.c_str(), full, MAX_PATH)) t = full;
        if (!t.empty() && t.back() == L'\\') t.pop_back();
        return t + L"\\TahoeShellTest-" + std::to_wstring(GetCurrentProcessId());
    }();
    auto menuTitles = [](const std::vector<MenuItem>& items) {
        std::vector<std::wstring> out;
        for (const MenuItem& it : items)
            if (!it.separator) out.push_back(it.title);
        return out;
    };
    auto has = [](const std::vector<std::wstring>& list, std::wstring_view t) { return std::find(list.begin(), list.end(), t) != list.end(); };
    auto testItem = [tmp](const wchar_t* name, bool folder) {
        desk::Item it;
        it.index = 0;
        it.name = name;
        it.path = it.parsing = tmp + L"\\" + name;
        it.folder = folder;
        it.fileSystem = true;
        it.canRename = true;
        return it;
    };
    struct ShellOpsResult {
        std::atomic<bool> done{false};
        std::atomic<int> stage{0}; // какое действие идёт (если не успели — видно, на каком застряли)
        int ms[5]{};
        std::vector<std::wstring> dup, alias;
        std::wstring zip, zip2, folder1, folder2;
        bool unzipped = false;
    };
    auto ops = std::make_shared<ShellOpsResult>();
    S.push_back({200, [=]() mutable {
        std::error_code ec;
        std::filesystem::create_directories(tmp + L"\\Папка\\вложенная", ec);
        // Картинка — снимок части экрана здесь же (раздел не опирается на снимки других разделов)
        const RECT& mr = dockMonitor_.rect;
        if (!saveScreenPng(dev_, RECT{mr.left, mr.top, mr.left + 480, mr.top + 320}, tmp + L"\\картинка.png"))
            std::filesystem::copy_file(dir + L"gallery.png", tmp + L"\\картинка.png", std::filesystem::copy_options::overwrite_existing, ec);
        writeAll(tmp + L"\\файл.txt", "TahoeShell");
        writeAll(tmp + L"\\Папка\\вложенная\\мелочь.txt", "Finder");
        // 200 КБ текста — сжатию есть что искать и окну 32 КБ — куда сдвигаться
        std::string text;
        uint32_t seed = 12345;
        const char* words[] = {"Finder", "рабочий", "стол", "папка", "файл", "Tahoe", "Liquid", "Glass", "окно", "меню", "сжатие", "архив"};
        while (text.size() < 200000) {
            seed = seed * 1664525u + 1013904223u;
            text += words[(seed >> 16) % 12];
            text += seed % 13 == 0 ? ".\n" : " ";
        }
        writeAll(tmp + L"\\текст.txt", text);
        DesktopMenu::Context bg;
        bg.ok = true;
        bg.point = POINT{dockMonitor_.rect.left + 700, dockMonitor_.rect.top + 300};
        bg.desktopPath = tmp;
        bg.widgets = true;
        const auto t = menuTitles(desktopMenu_.build(bg));
        check(!t.empty() && t.front() == L"Новая папка" && has(t, L"Свойства") && has(t, L"Сменить обои…") && has(t, L"Изменить виджеты…") &&
                  has(t, L"Сортировать") && has(t, L"Очистить") && has(t, L"Расставить") && has(t, L"Показать параметры вида") &&
                  t.back() == L"Меню Windows",
              "desktop menu: New Folder · Get Info · Change Wallpaper · Edit Widgets · Sort By · Clean Up · Clean Up By · View Options · "
              "the Windows menu");
        bg.clipboardFiles = true;
        check(has(menuTitles(desktopMenu_.build(bg)), L"Вставить"), "«Paste» appears when files are on the clipboard");
        bg.clipboardFiles = false;
        DesktopMenu::Context folder = bg;
        folder.items = {testItem(L"Папка", true)};
        const auto tf = menuTitles(desktopMenu_.build(folder));
        // Составные пункты код собирает уже на языке интерфейса — с ним и сравниваем
        auto items2 = [](int n) { return lang::plural(n, L"объект", L"объекта", L"объектов", L"Item", L"Items"); };
        check(has(tf, L"Открыть") && has(tf, L"Переместить в Корзину") && has(tf, L"Переименовать") &&
                  has(tf, lang::trf(L"Сжать файл {0}", {lang::quoted(L"Папка")})) && has(tf, L"Дублировать") && has(tf, L"Создать псевдоним") &&
                  has(tf, lang::tr(L"Быстрый просмотр")) && has(tf, lang::tr(L"Скопировать")) &&
                  has(tf, L"Настроить папку…") && has(tf, L"Быстрые действия") && has(tf, L"Новая вкладка терминала по адресу папки") &&
                  has(tf, L"Новый терминал по адресу папки") && !has(tf, L"Открыть в программе"),
              "folder menu: Open · Move to Trash · Rename · Compress · Duplicate · Make Alias · Quick Look · Copy · Customize Folder · "
              "Quick Actions · Terminal");
        DesktopMenu::Context file = bg;
        file.items = {testItem(L"файл.txt", false)};
        const auto tt = menuTitles(desktopMenu_.build(file));
        check(has(tt, L"Открыть в программе") && has(tt, L"Поделиться…") && !has(tt, L"Настроить папку…") &&
                  !has(tt, L"Новый терминал по адресу папки"),
              "file menu: Open With and Share, no folder items");
        DesktopMenu::Context two = bg;
        two.items = {testItem(L"файл.txt", false), testItem(L"картинка.png", false)};
        const auto t2 = menuTitles(desktopMenu_.build(two));
        check(has(t2, lang::trf(L"Сжать {0}", {items2(2)})) && has(t2, L"Создать псевдонимы") &&
                  has(t2, lang::trf(L"Быстрый просмотр ({0})", {L"2"})) && has(t2, lang::trf(L"Скопировать {0}", {items2(2)})) &&
                  has(t2, lang::trf(L"Переименовать {0}…", {items2(2)})) && !has(t2, L"Переименовать"),
              "two items: «Сжать 2 объекта», «Быстрый просмотр (2)», «Переименовать 2 объекта…»");
        if (MenuBar* bar = barAt(bg.point)) menus_.openAt(desktopMenu_.build(bg), bg.point, bar->monitor(), bar->backdrop(), MenuPlace::Below, bg.point.x);
    }});
    S.push_back({400, [=]() mutable {
        check(menus_.depth() == 1, "the desktop menu opens");
        menus_.requestSnapshot(dir + L"desktop-menu.png", nullptr, 0);
        requestFrame();
    }});
    // «Сортировать ›» с клавиатуры: пятый пункт (разделители пропускаются), → открывает подменю
    S.push_back({200, [=]() mutable {
        for (int i = 0; i < 5; ++i) menus_.testKey(VK_DOWN);
        menus_.testKey(VK_RIGHT);
    }});
    S.push_back({400, [=]() mutable {
        check(menus_.depth() == 2, "«Sort By ›» opens its submenu");
        menus_.requestSnapshot(dir + L"desktop-menu-sort.png", nullptr, 1);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        menus_.closeAll(false);
        DesktopMenu::Context folder;
        folder.ok = true;
        folder.point = POINT{dockMonitor_.rect.left + 700, dockMonitor_.rect.top + 300};
        folder.items = {testItem(L"Папка", true)};
        if (MenuBar* bar = barAt(folder.point))
            menus_.openAt(desktopMenu_.build(folder), folder.point, bar->monitor(), bar->backdrop(), MenuPlace::Below, folder.point.x);
    }});
    S.push_back({400, [=]() mutable {
        check(menus_.depth() == 1, "the folder menu opens");
        menus_.requestSnapshot(dir + L"desktop-menu-folder.png", nullptr, 0);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        menus_.closeAll(false);
        const int n = desktopMenu_.testNativeBackground(4000);
        note("Windows desktop menu: " + std::to_string(n) + " top-level item(s)");
        check(n > 0, "the Windows menu of the desktop background is read (for «Show more options»)");
        // Действия с файлами — в своём потоке с COM, как в меню (окна Windows не держат интерфейс)
        std::thread([ops, tmp] {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            OleInitialize(nullptr);
            auto timed = [&](int i, auto fn) {
                ops->stage = i;
                const ULONGLONG t0 = GetTickCount64();
                fn();
                ops->ms[i] = (int)(GetTickCount64() - t0);
            };
            timed(0, [&] { ops->dup = shellops::duplicate({tmp + L"\\файл.txt"}, nullptr); });
            timed(1, [&] { ops->alias = shellops::makeAliases({tmp + L"\\Папка"}); });
            timed(2, [&] {
                ops->zip = shellops::compress({tmp + L"\\файл.txt"});
                ops->zip2 = shellops::compress({tmp + L"\\Папка", tmp + L"\\текст.txt"});
                ops->unzipped = !ops->zip2.empty() && explorerUnzip(ops->zip2, L"текст.txt", tmp + L"\\извлечено");
            });
            timed(3, [&] { ops->folder1 = shellops::newFolder(tmp); });
            timed(4, [&] { ops->folder2 = shellops::newFolder(tmp); });
            OleUninitialize();
            CoUninitialize();
            ops->done = true;
        }).detach();
        showInfo(tmp + L"\\Папка");
    }});
    S.push_back({2000, [=]() mutable {
        check(!infos_.empty() && infos_.back()->isOpen(), "«Get Info» opens a window");
        if (!infos_.empty()) infos_.back()->requestSnapshot(dir + L"info-window.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        for (auto& w : infos_) w->hide(false);
        showInfo(tmp + L"\\картинка.png");
    }});
    S.push_back({1500, [=]() mutable {
        if (!infos_.empty()) infos_.back()->requestSnapshot(dir + L"info-window-image.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        for (auto& w : infos_) w->hide(false);
        if (bars_.empty()) return;
        viewOptions_.openNear(bars_.front()->monitor(), POINT{dockMonitor_.rect.left + 300, dockMonitor_.rect.top + 120});
        desk::ViewInfo vi;
        vi.iconSize = 48;
        vi.snapToGrid = true;
        viewOptions_.setInfo(vi);
    }});
    S.push_back({500, [=]() mutable {
        check(viewOptions_.isOpen(), "«Show View Options» opens the panel");
        viewOptions_.requestSnapshot(dir + L"view-options.png", nullptr);
        requestFrame();
    }});
    // Ползунок «Размер значка» — общая логика ui/Slider.h: взятая не за середину ручка не прыгает, идёт за курсором
    // (размер — шагами по 4), зажатая — стекло (рабочий стол самопроверка не трогает)
    S.push_back({100, [=]() mutable {
        const RectF s = viewOptions_.testSlider();
        const float kx = s.x + s.w * (48.0f - 16) / (256 - 16);
        viewOptions_.testMouse(WM_LBUTTONDOWN, kx + 3, s.cy());
        check(viewOptions_.testIconSize() == 48, "view options: the knob taken off-centre does not jump");
        viewOptions_.testMouse(WM_MOUSEMOVE, kx + 3 + s.w * 0.25f, s.cy());
        check(viewOptions_.testIconSize() == 108, "view options: the held knob follows the pointer (" + std::to_string(viewOptions_.testIconSize()) + ")");
    }});
    S.push_back({300, [=]() mutable {
        check(viewOptions_.testKnobGlass() > 0.95f, "view options: the held knob turns into glass");
        viewOptions_.requestSnapshot(dir + L"view-options-slider-glass.png", nullptr);
        requestFrame();
    }});
    S.push_back({100, [=]() mutable {
        const RectF s = viewOptions_.testSlider();
        viewOptions_.testMouse(WM_LBUTTONUP, s.x + s.w * 0.4f, s.cy());
    }});
    S.push_back({400, [=]() mutable { check(viewOptions_.testKnobGlass() < 0.05f, "view options: the released knob is a pill again"); }});
    S.push_back({300, [=]() mutable {
        viewOptions_.hide(false);
        if (!bars_.empty()) quickLook_.openFor({tmp + L"\\картинка.png", tmp + L"\\файл.txt"}, bars_.front()->monitor());
    }});
    S.push_back({1500, [=]() mutable {
        check(quickLook_.isOpen(), "«Quick Look» opens a preview window");
        quickLook_.requestSnapshot(dir + L"quick-look.png", nullptr);
        requestFrame();
    }});
    // [M] Мониторы сменились при открытом окне (расстановка, разрешение, монитор проснулся): фоны стекла пересоздаются —
    // окно остаётся открытым на новом фоне. С прежним (удалённым) оно читало чужую область — так падали «Системные
    // настройки» 27.10.2026 (crash.dmp: Backdrop::regionAverage)
    S.push_back({200, [=]() mutable { checkMonitors(true); }});
    S.push_back({600, [=]() mutable {
        check(quickLook_.isOpen(), "monitors rebuilt with Quick Look open: the window stays open on the new backdrop");
        quickLook_.requestSnapshot(dir + L"quick-look-after-monitors.png", nullptr);
        requestFrame();
    }});
    S.push_back({400, [=]() mutable {
        quickLook_.hide(false);
        namespace fs = std::filesystem;
        char buf[160];
        snprintf(buf, sizeof(buf), "file actions: stage %d, ms: duplicate %d, alias %d, compress %d, new folder %d + %d", ops->stage.load(),
                 ops->ms[0], ops->ms[1], ops->ms[2], ops->ms[3], ops->ms[4]);
        note(buf);
        check(ops->done, "file actions finish in a few seconds");
        if (ops->done) {
            // Имена копий, псевдонимов, архивов и новых папок — на языке интерфейса, как у Finder («файл copy.txt»)
            check(ops->dup.size() == 1 && fs::exists(tmp + L"\\файл " + lang::tr(L"копия") + L".txt"), "«Duplicate» makes «файл копия.txt» next to it");
            check(ops->alias.size() == 1 && fs::exists(tmp + L"\\Папка " + lang::tr(L"псевдоним") + L".lnk"),
                  "«Make Alias» makes the shortcut «Папка псевдоним»");
            std::error_code ec;
            check(!ops->zip.empty() && fs::file_size(tmp + L"\\файл.txt.zip", ec) > 22, "«Compress» one file makes «файл.txt.zip»");
            const std::string original = readAll(tmp + L"\\текст.txt");
            check(fs::path(ops->zip2).filename() == lang::tr(L"Архив") + L".zip" && ops->unzipped && readAll(tmp + L"\\извлечено\\текст.txt") == original &&
                      fs::file_size(ops->zip2, ec) < original.size() / 2,
                  "«Compress» two items makes «Архив.zip», smaller by half; Windows' own ZIP reads it back byte for byte");
            const std::wstring untitled = lang::trc(L"имя", L"Новая папка");
            check(fs::path(ops->folder1).filename() == untitled && fs::path(ops->folder2).filename() == untitled + L" 2" &&
                      fs::is_directory(ops->folder2),
                  "«New Folder» names: «Новая папка», then «Новая папка 2»");
        }
        std::error_code ec;
        fs::remove_all(tmp, ec); // только свои временные файлы
    }});
    // [M] Второй ПК пользователя: правый щелчок по значку открывал меню рабочего стола («Свойства» — рабочего стола),
    // «Переименовать» не было. Что под точкой — на настоящем рабочем столе (только чтение); «Переименовать» — в своём
    // окне папки во временной папке
    auto hits = std::make_shared<DesktopHitResult>();
    auto ren = std::make_shared<RenameResult>();
    S.push_back({100, [=]() mutable {
        std::thread(desktopHitCheck, hits).detach();
        std::thread(renameCheck, tmp + L"-rename", ren).detach();
        // Меню — на мониторе под щелчком, и там, где нет строки меню
        bool ok = !monitors_.empty();
        for (const MonitorInfo& m : monitors_) {
            MonitorInfo got;
            Backdrop* b = nullptr;
            ok &= menuPlaceAt(POINT{(m.rect.left + m.rect.right) / 2, (m.rect.top + m.rect.bottom) / 2}, got, b) && got.handle == m.handle;
        }
        check(ok, "the desktop menu opens on the monitor under the click (" + std::to_string(monitors_.size()) + " monitor(s))");
        DesktopMenu::Context bin;
        bin.ok = true;
        bin.items = {testItem(L"Корзина", true)};
        bin.items[0].canRename = false;
        check(!has(menuTitles(desktopMenu_.build(bin)), L"Переименовать"), "no «Rename» for what Explorer cannot rename");
    }});
    S.push_back({6000, [=]() mutable {
        note(hits->windows);
        if (!hits->done) {
            check(false, "the desktop hit test finishes");
        } else if (hits->icons == 0) {
            note("no desktop icons on screen: hit test skipped");
        } else {
            note("desktop hit test: " + std::to_string(hits->icons) + " icon(s), " + std::to_string(hits->points) + " point(s): hitTest " +
                 std::to_string(hits->hitOk) + ", places alone " + std::to_string(hits->placeOk) + ", the old place rule " +
                 std::to_string(hits->oldPlaceOk));
            check(hits->hitOk == hits->points, "right click on an icon (middle, left and right edge) finds that icon" +
                                                   (hits->firstMiss.empty() ? std::string() : " — " + hits->firstMiss));
            check(hits->placeOk == hits->points, "…and so do the icon places alone (used when MSAA does not agree with Explorer)");
        }
        note("rename test files: " + narrow(ren->files) + " (" + std::to_string(ren->selected) + " selected for the second rename)");
        check(ren->done && ren->listView, "rename test: a folder view with the desktop's list control");
        check(ren->singleEdit && ren->single, "«Rename»: the name field opens under the icon, Enter renames the file");
        check(ren->selected == 2, "both selected icons are seen as selected (a right click on either keeps the selection)");
        check(ren->multiEdit && ren->multi, "«Rename 2 Items…»: like F2 in Explorer, both get the name with numbers");
    }});
    section("menus");
    // 4и. Правый клик дважды подряд, щелчок мимо меню, клавиша меню, «нажал — повёл — отпустил» — через ту же логику,
    // что у хуков (что под кликом — подставляет самопроверка, Проводник не трогаем). Отпускание кнопки после нажатия,
    // которое забрали мы, не должно уходить Windows: правое отпускание для неё — «покажи своё меню»
    const POINT ra{dockMonitor_.rect.left + 400, dockMonitor_.rect.top + 260}, rb{dockMonitor_.rect.left + 860, dockMonitor_.rect.top + 380},
                rc{dockMonitor_.rect.left + 180, dockMonitor_.rect.top + 700};
    auto menuAt = [](MenuPanel* p, POINT pt) {
        if (!p) return false;
        const RECT r = p->contentRect();
        return std::abs(r.left - pt.x) < 40 && std::abs(r.top - pt.y) < 40;
    };
    S.push_back({300, [=]() mutable {
        InputHooks& h = InputHooks::get();
        h.testDesktopAt = [](POINT) { return true; };
        h.testDesktopKeys = [] { return true; };
        desktopMenu_.testContext = [tmp](DesktopMenu::Context& c) {
            c.ok = true;
            c.desktopPath = tmp;
            return true;
        };
        check(h.testMouse(WM_RBUTTONDOWN, ra), "a right press on the desktop is taken by TahoeShell");
    }});
    S.push_back({350, [=]() mutable {
        InputHooks& h = InputHooks::get();
        check(menus_.depth() == 1 && menuAt(menus_.panelAt(0), ra), "…and opens the Finder menu at the cursor");
        check(h.testMouse(WM_RBUTTONUP, ra), "…its release does not reach Windows");
        check(h.testMouse(WM_RBUTTONDOWN, rb), "a second right press on the desktop while the menu is open is taken too");
    }});
    S.push_back({350, [=]() mutable {
        InputHooks& h = InputHooks::get();
        check(menus_.depth() == 1 && menuAt(menus_.panelAt(0), rb), "…the menu moves to the new place (one menu, not two)");
        check(h.testMouse(WM_RBUTTONUP, rb), "…and its release does not reach Windows (Windows would open its own menu)");
        // Щелчок мимо меню по другому окну: нажатие закрывает меню, отпускание тоже не уходит этому окну
        h.testDesktopAt = [](POINT) { return false; };
        check(h.testMouse(WM_RBUTTONDOWN, rc), "a right press on another window while the menu is open is taken by the menu");
    }});
    S.push_back({350, [=]() mutable {
        InputHooks& h = InputHooks::get();
        check(menus_.depth() == 0, "…which closes");
        check(h.testMouse(WM_RBUTTONUP, rc), "…and the release of that press is swallowed too (no stray menu of that window)");
        check(!h.testMouse(WM_RBUTTONDOWN, rc) && !h.testMouse(WM_RBUTTONUP, rc), "with no menu open, a click on another window goes to it");
        check(h.testKey(WM_KEYDOWN, VK_APPS), "the Menu key on the desktop is taken by TahoeShell");
        check(h.testKey(WM_KEYDOWN, VK_APPS), "…its auto-repeat too");
    }});
    S.push_back({350, [=]() mutable {
        InputHooks& h = InputHooks::get();
        check(menus_.depth() == 1, "…and it opens the Finder menu");
        check(h.testKey(WM_KEYUP, VK_APPS), "…its release does not reach Windows");
        // «Меню Windows ›» — последний пункт: подменю собирается в фоне только при открытии (настоящее меню фона
        // рабочего стола, только чтение) — до этого Windows не запускает служебных процессов и не крутит курсор
        menus_.testKey(VK_UP);
        menus_.testKey(VK_RIGHT);
    }});
    S.push_back({2500, [=]() mutable {
        MenuPanel* sub = menus_.panelAt(1);
        check(menus_.depth() == 2 && sub && sub->count() > 3 && sub->item(0).title != L"Загрузка…",
              "«Меню Windows ›» fills in from the background with the Windows items");
        if (sub) note("Windows submenu: " + std::to_string(sub->count()) + " item(s)");
        menus_.requestSnapshot(dir + L"desktop-menu-windows.png", nullptr, 1);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        InputHooks& h = InputHooks::get();
        menus_.closeAll(false);
        // Нажал на рабочем столе — повёл к пункту — отпустил: пункт выбран (как в macOS)
        h.testDesktopAt = [](POINT) { return true; };
        check(h.testMouse(WM_RBUTTONDOWN, ra), "a right press for «press, drag, release»");
    }});
    S.push_back({350, [=]() mutable {
        InputHooks& h = InputHooks::get();
        MenuPanel* p = menus_.panelAt(0);
        int idx = -1;
        for (int i = 0; p && menus_.depth() > 0 && i < p->count(); ++i)
            if (p->item(i).title == L"Показать параметры вида") idx = i;
        check(idx >= 0, "the menu under the press has «Показать параметры вида»");
        if (idx < 0) return;
        const RECT r = p->itemScreenRect(idx);
        const POINT target{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        h.testMouse(WM_MOUSEMOVE, target);
        check(h.testMouse(WM_RBUTTONUP, target), "the release over the item is ours");
    }});
    S.push_back({900, [=]() mutable {
        check(viewOptions_.isOpen(), "press, drag to «Показать параметры вида», release — the item is chosen");
        viewOptions_.hide(false);
        menus_.closeAll(false);
        // Правый клик у самого низа экрана: меню встаёт над Dock (низ стекла в dockGap над плашкой), а не на него [M] rec20
        InputHooks& h = InputHooks::get();
        const POINT low{dockMonitor_.rect.left + 700, dockMonitor_.rect.bottom - 20};
        h.testMouse(WM_RBUTTONDOWN, low);
        h.testMouse(WM_RBUTTONUP, low);
    }});
    S.push_back({400, [=]() mutable {
        MenuPanel* p = menus_.panelAt(0);
        const LONG top = dock_.platterTop();
        const LONG gap = std::lround(cfg_.theme().menu.dockGap * cfg_.scaleFor(dockMonitor_.scale));
        if (top < 0) {
            note("Dock is hidden: the menu may go down to the bottom of the screen");
        } else {
            note("menu bottom " + std::to_string(p ? p->contentRect().bottom : -1) + ", Dock top " + std::to_string(top));
            check(p && p->contentRect().bottom <= top - gap && p->contentRect().bottom >= top - gap - 2,
                  "a menu opened low stands right above the Dock, not on it");
        }
        menus_.closeAll(false);
    }});
    // [M] Второй ПК пользователя: правый клик иногда «залипал» — ни нашего меню, ни меню Windows. Рабочий стол не ответил —
    // через kNoMenuMs щелчок уходит Windows; пока поток рабочего стола занят, хук сразу отдаёт щелчок Windows
    auto replays = std::make_shared<int>(0);
    auto fired = std::make_shared<int>(0);
    S.push_back({200, [=]() mutable {
        InputHooks& h = InputHooks::get();
        desktopMenu_.testReplay = [replays](bool) { ++*replays; };
        desktopMenu_.testContext = [](DesktopMenu::Context&) { return false; }; // рабочий стол не отвечает
        *fired = desktopMenu_.testWatchFired();
        check(h.testMouse(WM_RBUTTONDOWN, ra) && h.testMouse(WM_RBUTTONUP, ra), "a right click on a desktop that does not answer is taken first");
    }});
    S.push_back({(int)DesktopMenu::kNoMenuMs + 300, [=]() mutable {
        check(menus_.depth() == 0 && desktopMenu_.testWatchFired() == *fired + 1 && *replays == 1,
              "…no menu after " + std::to_string(DesktopMenu::kNoMenuMs) + " ms: the click goes to Windows (its menu), not lost");
        desktopMenu_.testContext = [tmp](DesktopMenu::Context& c) {
            c.ok = true;
            c.desktopPath = tmp;
            return true;
        };
        desktopMenu_.testBlock(DesktopMenu::kNoMenuMs + 900); // поток рабочего стола занят — как с Проводником, который не отвечает
    }});
    S.push_back({(int)DesktopMenu::kNoMenuMs + 200, [=]() mutable {
        InputHooks& h = InputHooks::get();
        check(desktopMenu_.busy() && !h.testMouse(WM_RBUTTONDOWN, ra) && !h.testMouse(WM_RBUTTONUP, ra),
              "while the desktop thread is stuck, a right click goes straight to Windows");
    }});
    S.push_back({1200, [=]() mutable {
        InputHooks& h = InputHooks::get();
        check(!desktopMenu_.busy() && h.testMouse(WM_RBUTTONDOWN, ra) && h.testMouse(WM_RBUTTONUP, ra),
              "…when it is free again, a right click is TahoeShell's again");
    }});
    S.push_back({350, [=]() mutable {
        check(menus_.depth() == 1 && *replays == 1, "…and opens the Finder menu (the watchdog stays quiet)");
        menus_.closeAll(false);
        InputHooks& h = InputHooks::get();
        h.testDesktopAt = nullptr;
        h.testDesktopKeys = nullptr;
        desktopMenu_.testContext = nullptr;
        desktopMenu_.testReplay = nullptr;
    }});
    // Меню строки меню открывается на нажатии, и это нажатие уже ушло строке меню — его отпускание тоже ей, хоть меню
    // и открыто. Проглоти хук отпускание — Windows считала бы кнопку зажатой над строкой меню и отдала бы ей следующий
    // щелчок: первый щелчок в окне, открытом из меню, «не срабатывал»
    S.push_back({200, [=]() mutable {
        if (bars_.empty()) return;
        InputHooks& h = InputHooks::get();
        const RECT t = bars_.front()->titleScreenRect(0);
        const POINT title{(t.left + t.right) / 2, (t.top + t.bottom) / 2};
        check(!h.testMouse(WM_LBUTTONDOWN, title), "a press on a menu bar title goes to the menu bar");
        menus_.openFromBar(bars_.front().get(), 0); // как сама строка меню на это нажатие
        check(!h.testMouse(WM_LBUTTONUP, title), "…its release goes there too, though the menu is open now (no stuck button)");
        const POINT away{(dockMonitor_.rect.left + dockMonitor_.rect.right) / 2, (dockMonitor_.rect.top + dockMonitor_.rect.bottom) / 2};
        check(menus_.depth() == 1 && h.testMouse(WM_LBUTTONDOWN, away) && h.testMouse(WM_LBUTTONUP, away),
              "…the menu stays open, and a click away from it is the menu's");
    }});
    S.push_back({300, [=]() mutable {
        check(menus_.depth() == 0, "…which closes it");
        menus_.closeAll(false);
    }});
    section("spotlight");
    // Spotlight: открытие, поиск приложений и калькулятор, Esc
    S.push_back({150, [=]() mutable { toggleSpotlight(); }});
    S.push_back({500, [=]() mutable {
        check(spotlight_.isOpen(), "Spotlight opens");
        spotlight_.requestSnapshot(dir + L"spotlight-empty.png", nullptr);
    }});
    S.push_back({300, [=]() mutable { spotlight_.testType(L"2+2*3"); }});
    S.push_back({500, [=]() mutable {
        check(spotlight_.resultCount() >= 1 && spotlight_.resultTitle(0) == L"= 8", "Spotlight calculator: 2+2*3 = 8");
    }});
    S.push_back({100, [=]() mutable {
        for (int i = 0; i < 5; ++i) spotlight_.testType(L"\b");
        spotlight_.testType(L"set");
    }});
    S.push_back({900, [=]() mutable {
        note("spotlight 'set': " + std::to_string(spotlight_.resultCount()) + " results, first '" + narrow(spotlight_.resultTitle(0)) + "'");
        check(spotlight_.resultCount() >= 1, "Spotlight finds something for 'set'");
        spotlight_.requestSnapshot(dir + L"spotlight-results.png", nullptr);
    }});
    S.push_back({300, [=]() mutable { spotlight_.testType(L"\x1b\x1b"); }});
    S.push_back({400, [=]() mutable { check(!spotlight_.isOpen(), "Esc clears and closes Spotlight"); }});
    // Поле ввода как у Mac (ui/TextEdit.h): слова, выделение, отмена набранного группой, эмодзи — одной буквой
    S.push_back({100, [=]() mutable {
        TextEdit e;
        e.set(L"hello big world");
        e.keyDown(VK_LEFT, TextEdit::kCtrl);
        const bool w1 = e.caret() == 10;
        e.keyDown(VK_LEFT, TextEdit::kCtrl);
        const bool w2 = e.caret() == 6;
        e.keyDown(VK_RIGHT, TextEdit::kCtrl);
        check(w1 && w2 && e.caret() == 10, "text field: Ctrl+← → move by words");
        e.keyDown(VK_LEFT, TextEdit::kShift);
        e.keyDown(VK_LEFT, TextEdit::kShift);
        check(e.selStart() == 8 && e.selEnd() == 10, "text field: Shift+← selects");
        e.character(L'X');
        check(e.text() == L"hello biXworld", "text field: typing replaces the selection");
        e.keyDown('Z', TextEdit::kCtrl);
        check(e.text() == L"hello big world", "text field: Ctrl+Z undoes");
        e.reset(L"");
        for (wchar_t c : std::wstring(L"abc def")) e.character(c);
        e.keyDown('Z', TextEdit::kCtrl);
        check(e.text().empty(), "text field: what was typed in a row is undone at once (as on the Mac)");
        e.reset(L"a\U0001F600b");
        e.character(8);
        e.character(8);
        check(e.text() == L"a", "text field: Backspace deletes an emoji (two UTF-16 halves) as a whole");
        e.reset(L"one two");
        e.keyDown(VK_HOME, 0);
        e.keyDown(VK_DELETE, TextEdit::kCtrl);
        const bool del = e.text() == L"two";
        e.keyDown(VK_END, 0);
        e.character(127);
        check(del && e.text().empty(), "text field: Ctrl+Delete and Ctrl+Backspace delete a word");
    }});
    // Spotlight: правка запроса посреди текста; снова открытый — с прошлым запросом, выделенным целиком (как у Mac)
    S.push_back({100, [=]() mutable { toggleSpotlight(); }});
    S.push_back({400, [=]() mutable {
        spotlight_.testType(L"setngs");
        for (int i = 0; i < 3; ++i) spotlight_.testKey(VK_LEFT);
        spotlight_.testType(L"ti");
        check(spotlight_.testEdit().text() == L"settings", "Spotlight: ← moves the caret, letters go in the middle");
    }});
    S.push_back({300, [=]() mutable { toggleSpotlight(); }});
    S.push_back({400, [=]() mutable { toggleSpotlight(); }});
    S.push_back({400, [=]() mutable {
        const TextEdit& e = spotlight_.testEdit();
        check(spotlight_.isOpen() && e.text() == L"settings" && e.selStart() == 0 && e.selEnd() == e.text().size(),
              "Spotlight opens again with the last query, selected");
        spotlight_.testType(L"2*3");
        check(spotlight_.testEdit().text() == L"2*3", "…typing replaces it");
    }});
    S.push_back({300, [=]() mutable { spotlight_.testType(L"\x1b\x1b"); }});
    S.push_back({400, [=]() mutable { check(!spotlight_.isOpen(), "…and Esc still clears and closes"); }});
    // Режимы Spotlight Tahoe [M]: повели мышью (где угодно) — кнопки выплывают «каплей», напечатали — уходят в строку;
    // кнопка и Ctrl+1…4 — панели. Снимки «Файлов» и «Буфера обмена» — со своими тестовыми записями: личные файлы и
    // содержимое буфера на снимки не попадают
    S.push_back({100, [=]() mutable { toggleSpotlight(); }});
    S.push_back({400, [=]() mutable {
        check(spotlight_.isOpen() && spotlight_.buttonsShown() < 0.01f, "Spotlight: no mode buttons until the mouse moves");
        spotlight_.testPointerMoved(); // мышь сдвинулась где-то на экране, не над строкой
    }});
    // «Капля» по кадрам (время с начала выхода — в журнал: сравнение с кадрами Mac)
    for (int k = 0; k < 8; ++k)
        S.push_back({k == 0 ? 110 : 30, [=]() mutable {
            // Время — у кадра, который снят (снимок — в следующем кадре, его сохранение задерживает следующие)
            spotlight_.requestSnapshot(dir + L"spotlight-liquid-" + std::to_wstring(k + 1) + L".png", [this, k, note] {
                note("spotlight liquid frame " + std::to_string(k + 1) + ": t=" + std::to_string((int)std::lround(spotlight_.liquidTime() * 1000)) + " ms");
            });
        }});
    S.push_back({30, [=]() mutable { spotlight_.requestSnapshot(dir + L"spotlight-buttons-liquid.png", nullptr); }});
    S.push_back({500, [=]() mutable {
        check(spotlight_.buttonsShown() > 0.95f, "Spotlight: moving the mouse anywhere brings out the four mode buttons (as on the Mac)");
        {
            const auto& st = cfg_.theme().spotlight;
            bool even = true;
            for (int i = 0; i < 3; ++i)
                even &= std::abs((float)(spotlight_.testButtonPoint(i + 1).x - spotlight_.testButtonPoint(i).x) - (st.buttonSize + st.buttonGap)) <= 1.5f;
            check(even, "…evenly, a button and a gap apart (none overlap)");
        }
        spotlight_.requestSnapshot(dir + L"spotlight-buttons-out.png", nullptr);
        const POINT p = spotlight_.testButtonPoint(1);
        spotlight_.testMouse(WM_MOUSEMOVE, (float)p.x, (float)p.y);
        check(spotlight_.hoveredButton() == 1 && spotlight_.placeholderText() == L"Файлы", "…the button under the pointer names its mode in the field");
        const POINT q = spotlight_.testButtonPoint(2);
        const auto& st = cfg_.theme().spotlight;
        spotlight_.testMouse(WM_MOUSEMOVE, (float)(p.x + q.x) * 0.5f, (float)p.y); // между кнопками
        check(spotlight_.hoveredButton() < 0 && spotlight_.placeholderText() == L"Файлы", "…between the buttons the name stays (as on the Mac)");
        spotlight_.testMouse(WM_MOUSEMOVE, (float)p.x, (float)p.y - st.buttonSize); // выше кнопок
        check(spotlight_.placeholderText() == L"Поиск Spotlight", "…off the buttons it is «Поиск Spotlight» again");
        spotlight_.testMouse(WM_MOUSEMOVE, (float)p.x, (float)p.y);
        spotlight_.requestSnapshot(dir + L"spotlight-buttons.png", nullptr);
    }});
    // Напечатали — кнопки уходят; стёрли — не возвращаются, пока снова не поведут мышью (как у Mac)
    S.push_back({300, [=]() mutable {
        spotlight_.resetRenderStats();
        spotlight_.testType(L"n");
    }});
    // Уход кнопок в строку по кадрам (время — с набора)
    {
        auto typedAt = std::make_shared<ULONGLONG>(0);
        S.back().fn = [=, fn = S.back().fn]() mutable {
            *typedAt = GetTickCount64();
            fn();
        };
        for (int k = 0; k < 4; ++k)
            S.push_back({k == 0 ? 90 : 45, [=]() mutable {
                // [M] У Mac уход кнопок и раскрытие результатов не накладываются: результаты ждут, пока строка вернётся
                if (k == 0)
                    check(spotlight_.resultCount() == 0 ||
                              (spotlight_.resultsWaiting() && spotlight_.testPanel().h < cfg_.theme().spotlight.barHeight * 1.5f),
                          "Spotlight: typed with the mode buttons out — the results wait while they go back into the bar");
                spotlight_.requestSnapshot(dir + L"spotlight-back-" + std::to_wstring(k + 1) + L".png", [this, k, note, typedAt] {
                    note("spotlight back frame " + std::to_string(k + 1) + ": t=" + std::to_string(GetTickCount64() - *typedAt) + " ms");
                });
            }});
    }
    S.push_back({320, [=]() mutable {
        check(spotlight_.buttonsShown() < 0.05f, "Spotlight: typing sends the mode buttons back into the bar");
        const RectF r = spotlight_.testPanel();
        const auto& st = cfg_.theme().spotlight;
        check(spotlight_.resultCount() == 0 || (!spotlight_.resultsWaiting() && r.h > st.barHeight * 2 && r.w > st.width * 0.97f),
              "…then the results open at the full width of the bar");
        const auto& rs = spotlight_.renderStats();
        char buf[160];
        std::snprintf(buf, sizeof buf, "spotlight retract and results: %d frames, %.2f ms average, %.2f ms max", rs.frames,
                      rs.frames ? rs.sumMs / rs.frames : 0.0, rs.maxMs);
        note(buf);
        spotlight_.testType(L"\b");
    }});
    S.push_back({400, [=]() mutable {
        check(spotlight_.testEdit().text().empty() && spotlight_.buttonsShown() < 0.05f, "…an emptied field does not bring them back");
        spotlight_.testPointerMoved();
    }});
    S.push_back({700, [=]() mutable { check(spotlight_.buttonsShown() > 0.95f, "…the mouse does"); }});
    // Закрыли с кнопками — при новом открытии их нет, пока мышью не поведут [M] (Mac пользователя: как в первый раз)
    S.push_back({100, [=]() mutable { spotlight_.testType(L"\x1b"); }});
    S.push_back({300, [=]() mutable { toggleSpotlight(); }});
    S.push_back({60, [=]() mutable {
        check(spotlight_.isOpen() && spotlight_.buttonsShown() < 0.01f, "Spotlight closed with the mode buttons opens without them");
    }});
    S.push_back({300, [=]() mutable {
        check(spotlight_.buttonsShown() < 0.01f && spotlight_.liquidState() == 0, "…and they stay hidden until the mouse moves (as on the Mac)");
        spotlight_.testPointerMoved();
    }});
    S.push_back({700, [=]() mutable { check(spotlight_.buttonsShown() > 0.95f, "…then come out as the first time"); }});
    S.push_back({100, [=]() mutable {
        const POINT p = spotlight_.testButtonPoint(1);
        spotlight_.testMouse(WM_MOUSEMOVE, (float)p.x, (float)p.y);
    }});
    S.push_back({300, [=]() mutable {
        const POINT p = spotlight_.testButtonPoint(0);
        spotlight_.testMouse(WM_MOUSEMOVE, (float)p.x, (float)p.y);
        spotlight_.testMouse(WM_LBUTTONDOWN, (float)p.x, (float)p.y);
        spotlight_.testMouse(WM_LBUTTONUP, (float)p.x, (float)p.y);
        check(spotlight_.mode() == Spotlight::Mode::Apps, "…a click on «Программы» opens the apps panel");
    }});
    // Кнопки уходят в раскрывающуюся панель — по кадрам
    for (int k = 0; k < 3; ++k)
        S.push_back({k == 0 ? 40 : 40, [=]() mutable { spotlight_.requestSnapshot(dir + L"spotlight-absorb-" + std::to_wstring(k + 1) + L".png", nullptr); }});
    S.push_back({880, [=]() mutable {
        note("spotlight apps: " + std::to_string(spotlight_.browseCount()) + " cells in " + std::to_string(spotlight_.browseSections()) +
             " sections, recent " + (spotlight_.recentArrived() ? "arrived" : "not yet"));
        check(!search_.appsReady() || spotlight_.browseCount() >= 3, "Spotlight «Программы»: all apps in a grid");
        check(spotlight_.buttonsShown() < 0.05f, "…the mode buttons went back into the bar");
        spotlight_.requestSnapshot(dir + L"spotlight-apps.png", nullptr);
    }});
    // Время кадра при прокрутке сетки (240 Гц — 4.2 мс на кадр): подписи «светятся» в цветах монитора поверх слоя
    // содержимого — цель рисования меняется у каждой ячейки
    S.push_back({300, [=]() mutable { spotlight_.resetRenderStats(); }});
    for (int k = 0; k < 4; ++k)
        S.push_back({80, [=]() mutable { spotlight_.testMouse(WM_MOUSEWHEEL, k < 2 ? -120.0f : 120.0f, 0.0f); }});
    S.push_back({400, [=]() mutable {
        const auto& st = spotlight_.renderStats();
        char buf[256];
        const double n = std::max(1, st.frames);
        std::snprintf(buf, sizeof buf, "spotlight apps scroll: %d frames, %.2f ms average, %.2f ms max (before glass %.2f, glass %.2f, content %.2f, layer %.2f, present %.2f)",
                      st.frames, st.sumMs / n, st.maxMs, (st.sumMs - st.glassMs - st.contentMs - st.layerMs - st.presentMs) / n, st.glassMs / n,
                      st.contentMs / n, st.layerMs / n, st.presentMs / n);
        note(buf);
        // 240 Гц — 4.2 мс на кадр; раньше подбор значка на каждом кадре давал здесь 15 мс
        check(st.frames == 0 || st.sumMs / n < 4.0, "Spotlight «Программы»: a scroll frame is drawn in under 4 ms on average (240 Hz)");
    }});
    // Категории [M]: плашки над сеткой; щелчок — категория меткой в поле, в сетке только её программы; Backspace — назад
    S.push_back({300, [=]() mutable {
        note("spotlight categories: " + std::to_string(spotlight_.chipCount()) + " chips, first '" + narrow(spotlight_.chipTitle(0)) + "'");
        check(!search_.appsReady() || spotlight_.chipCount() >= 2, "Spotlight «Программы»: category chips above the grid (as on the Mac)");
        if (spotlight_.chipCount() < 1) return;
        const int all = spotlight_.browseCount();
        const POINT c = spotlight_.testChipPoint(0);
        spotlight_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y);
        spotlight_.testMouse(WM_LBUTTONDOWN, (float)c.x, (float)c.y);
        spotlight_.testMouse(WM_LBUTTONUP, (float)c.x, (float)c.y);
        check(spotlight_.category() >= 0 && spotlight_.chipCount() == 0 && spotlight_.placeholderText().empty() && spotlight_.browseCount() > 0 &&
                  spotlight_.browseCount() < all,
              "…a click on a chip makes it a token in the field and keeps only its apps");
    }});
    S.push_back({300, [=]() mutable { spotlight_.requestSnapshot(dir + L"spotlight-apps-category.png", nullptr); }});
    S.push_back({200, [=]() mutable {
        if (spotlight_.category() < 0) return;
        spotlight_.testType(L"\b");
        check(spotlight_.category() < 0 && spotlight_.mode() == Spotlight::Mode::Apps && spotlight_.chipCount() >= 2,
              "…Backspace removes the token, the chips are back");
    }});
    S.push_back({200, [=]() mutable {
        spotlight_.testKey(VK_RIGHT); // ничего не выбрано — первый
        spotlight_.testKey(VK_RIGHT);
        const int one = spotlight_.browseSelection();
        spotlight_.testKey(VK_DOWN);
        const int down = spotlight_.browseSelection();
        check(spotlight_.browseCount() < 3 || (one == 1 && down > one), "Spotlight «Программы»: arrows move through the grid (→ by one, ↓ by a row)");
        spotlight_.testType(L"zqxzqx");
    }});
    S.push_back({300, [=]() mutable {
        check(spotlight_.browseCount() == 0, "…typing filters the apps");
        spotlight_.testType(L"\x1b");
        check(spotlight_.mode() == Spotlight::Mode::Apps && spotlight_.testEdit().text().empty(), "…Esc clears the filter first, the panel stays");
        spotlight_.testSetList(true);
    }});
    S.push_back({300, [=]() mutable { spotlight_.requestSnapshot(dir + L"spotlight-apps-list.png", nullptr); }});
    S.push_back({300, [=]() mutable {
        spotlight_.testSetList(false);
        const POINT m = spotlight_.testMenuButtonPoint();
        spotlight_.testMouse(WM_LBUTTONDOWN, (float)m.x, (float)m.y);
        spotlight_.testMouse(WM_LBUTTONUP, (float)m.x, (float)m.y);
        check(menus_.depth() == 1, "Spotlight «Программы»: «···» opens the view menu (icons / list)");
    }});
    S.push_back({300, [=]() mutable {
        menus_.closeAll(false);
        spotlight_.testKey('2', TextEdit::kCtrl);
        check(spotlight_.mode() == Spotlight::Mode::Files, "Spotlight: Ctrl+2 — «Файлы» (⌘2 on the Mac)");
    }});
    S.push_back({1200, [=]() mutable {
        // Настоящие недавние документы — только счёт; на снимок — файлы самого TahoeShell
        note("spotlight files: " + std::to_string(spotlight_.browseCount()) + " recent documents, " + std::to_string(spotlight_.chipCount()) + " app chips");
        check(spotlight_.recentArrived(), "Spotlight «Файлы»: recent documents arrive from the background thread");
        auto r = std::make_unique<SpotlightRecent>();
        const std::wstring repo = opts_.configDir.substr(0, opts_.configDir.find_last_of(L"\\/"));
        const wchar_t* files[] = {L"reference\\tahoe-2025\\ms-spotlight-files.png", L"reference\\macstories\\finder-tahoe-2x.png", L"docs\\architecture.md",
                                  L"reference\\macstories\\dock-2x.png", L"config\\theme.json", L"reference\\tahoe-2025\\ms-spotlight-apps.png",
                                  L"docs\\motion-spec.md", L"reference\\macstories\\purple-2x.png", L"docs\\design-system.md",
                                  L"reference\\macstories\\menubar-wallpapers.png", L"README.md", L"config\\motion.json"};
        for (const wchar_t* f : files) {
            const std::wstring path = repo + L"\\" + f;
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
            const size_t slash = path.find_last_of(L'\\');
            r->lists.docs.push_back(RecentItem{path.substr(slash + 1), path, fileTimeNow()});
            r->docApps.push_back(defaultAppName(path));
            r->docAppIcons.push_back(defaultAppIcon(path));
        }
        const size_t fake = r->lists.docs.size();
        spotlight_.testSetRecent(std::move(r));
        check(fake == 0 || spotlight_.browseCount() == (int)fake, "…they show in a grid, newest first");
    }});
    S.push_back({700, [=]() mutable { spotlight_.requestSnapshot(dir + L"spotlight-files.png", nullptr); }});
    S.push_back({300, [=]() mutable {
        spotlight_.testKey('3', TextEdit::kCtrl);
        note("spotlight actions: " + std::to_string(spotlight_.browseCount()) + " in " + std::to_string(spotlight_.browseSections()) + " sections");
        check(spotlight_.mode() == Spotlight::Mode::Actions && spotlight_.browseCount() >= 10 && spotlight_.browseSections() >= 3,
              "Spotlight «Действия»: actions in sections — suggestions, system, Control Center items by app");
    }});
    S.push_back({700, [=]() mutable { spotlight_.requestSnapshot(dir + L"spotlight-actions.png", nullptr); }});
    S.push_back({300, [=]() mutable { spotlight_.testType(L"тёмн"); }});
    S.push_back({300, [=]() mutable {
        check(spotlight_.browseCount() >= 1 && spotlight_.browseTitle(0) == L"Тёмный режим",
              "…search finds Control Center items as actions («тёмн» → Тёмный режим)");
        // Быстрые клавиши (как «Add quick keys» у Mac): плашка справа в строке, набор, ↩ (в нижний регистр)
        spotlight_.testQuickKeys(0, L"ТМ");
        check(spotlight_.quickKeysOf(L"control:appearance") == L"тм", "Spotlight «Действия»: quick keys are set right in the row (Тёмный режим → «тм»)");
    }});
    S.push_back({300, [=]() mutable { spotlight_.requestSnapshot(dir + L"spotlight-quickkeys.png", nullptr); }});
    S.push_back({300, [=]() mutable {
        spotlight_.testType(L"\x1b");
        spotlight_.testKey('4', TextEdit::kCtrl);
        check(spotlight_.mode() == Spotlight::Mode::Clipboard, "Spotlight: Ctrl+4 — «Буфер обмена»");
    }});
    S.push_back({1500, [=]() mutable {
        // Настоящий журнал — только ответил ли он и сколько записей; на снимок — свои записи
        note(std::string("spotlight clipboard: ") + (spotlight_.clipboardArrived() ? "answered" : "no answer") + ", " +
             std::to_string(spotlight_.browseCount()) + " items");
        check(spotlight_.clipboardArrived(), "Spotlight «Буфер обмена»: the Windows clipboard history answers (or says why not)");
        const std::wstring repo = opts_.configDir.substr(0, opts_.configDir.find_last_of(L"\\/"));
        const uint64_t now = fileTimeNow(), minute = 600000000ull;
        std::vector<ClipItem> clips;
        ClipItem a;
        a.kind = ClipItem::Kind::Text;
        a.id = L"t1";
        a.text = L"Spotlight в Tahoe — четыре режима: программы, файлы, действия и буфер обмена";
        a.time = now - 2 * minute;
        clips.push_back(a);
        ClipItem l;
        l.kind = ClipItem::Kind::Link;
        l.id = L"t2";
        l.text = L"https://www.apple.com/macos/macos-tahoe-26/";
        l.time = now - 5 * minute;
        clips.push_back(l);
        ClipItem im;
        im.kind = ClipItem::Kind::Image;
        im.id = L"t3";
        im.format = L"PNG";
        im.time = now - 9 * minute;
        const IconImage pic = IconLoader::loadNow(L"thumb:" + repo + L"\\reference\\macstories\\purple-2x.png", 128, {});
        if (pic.valid()) {
            im.thumbW = pic.width;
            im.thumbH = pic.height;
            im.thumb = pic.pixels;
        }
        clips.push_back(im);
        ClipItem f;
        f.kind = ClipItem::Kind::Files;
        f.id = L"t4";
        f.text = L"architecture.md";
        f.path = repo + L"\\docs\\architecture.md";
        f.files = 1;
        f.time = now - 30 * minute;
        clips.push_back(f);
        ClipItem code;
        code.kind = ClipItem::Kind::Text;
        code.id = L"t5";
        code.text = L"  .\\build.ps1\r\n  .\\run.ps1";
        code.time = now - 26 * 60 * minute;
        clips.push_back(code);
        spotlight_.testSetClips(std::move(clips), ClipboardHistory::Status::Ok);
        check(spotlight_.browseCount() == 5 && spotlight_.browseTitle(4) == L".\\build.ps1",
              "…entries show as rows: the first line of text, links, pictures, files");
    }});
    S.push_back({500, [=]() mutable { spotlight_.requestSnapshot(dir + L"spotlight-clipboard.png", nullptr); }});
    S.push_back({300, [=]() mutable { spotlight_.testType(L"tahoe"); }});
    S.push_back({300, [=]() mutable {
        check(spotlight_.browseCount() == 2, "…typing filters the clipboard history");
        spotlight_.testType(L"\x1b");
        spotlight_.testSetClips({}, ClipboardHistory::Status::Disabled);
    }});
    S.push_back({300, [=]() mutable { spotlight_.requestSnapshot(dir + L"spotlight-clipboard-off.png", nullptr); }});
    S.push_back({300, [=]() mutable {
        spotlight_.testType(L"\b");
        check(spotlight_.mode() == Spotlight::Mode::Search, "Spotlight: Backspace in an empty mode field — back to the search bar");
        spotlight_.testKey('3', TextEdit::kCtrl);
        spotlight_.testType(L"\x1b");
        check(!spotlight_.isOpen(), "…Esc in an empty mode closes Spotlight (as on the Mac)");
    }});
    S.push_back({400, [=]() mutable { toggleSpotlight(); }});
    S.push_back({400, [=]() mutable {
        check(spotlight_.isOpen() && spotlight_.mode() == Spotlight::Mode::Search, "…and it opens again with the search bar");
        spotlight_.testType(L"тм");
        check(spotlight_.resultCount() >= 1 && spotlight_.resultTitle(0) == L"Тёмный режим", "Spotlight: typing the quick keys «тм» puts the action first");
        spotlight_.setQuickKeys({});
        spotlight_.testType(L"\x1b\x1b");
    }});
    S.push_back({400, [=]() mutable { check(!spotlight_.isOpen(), "…and Esc on the empty bar closes Spotlight"); }});
    // Поиск Spotlight глубже названия: английское имя программы (имя ярлыка «Пуска»), неверная раскладка, опечатка,
    // разделы «Системных настроек» по-русски и по-английски, Проводник (его нет в списке приложений Windows)
    S.push_back({100, [=]() mutable {
        check(SearchService::otherLayout(L"Ефыл ьфтфпук") == L"Task manager" && SearchService::otherLayout(L"lbcgtnxth") == L"диспетчер",
              "search: the other keyboard layout is understood (Ефыл ьфтфпук → Task manager)");
        if (!search_.appsReady()) {
            note("search: the apps list is not ready yet, app checks skipped");
            return;
        }
        auto finds = [this](const std::wstring& q, std::initializer_list<const wchar_t*> wanted, int top) {
            const auto r = search_.quick(q);
            for (int i = 0; i < (int)r.size() && i < top; ++i)
                for (const wchar_t* w : wanted)
                    if (r[i].title == w || r[i].target == w) return true;
            return false;
        };
        check(finds(L"Task manager", {L"Диспетчер задач", L"Task Manager"}, 3), "search: Task Manager by its English name");
        check(finds(L"Ефыл ьфтфпук", {L"Диспетчер задач", L"Task Manager"}, 3), "search: …typed in the Russian layout");
        check(finds(L"taks manager", {L"Диспетчер задач", L"Task Manager"}, 3), "search: …with a typo");
        // Программа, чьё имя начинается с «Dock» (Docker), может быть выше — как у Mac: имена программ важнее
        check(finds(L"dock", {L"pane:dock"}, 2), "search: «dock» — the Desktop & Dock pane at the top");
        check(finds(L"вайфай", {L"pane:wifi"}, 1) && finds(L"night light", {L"pane:displays"}, 1) && finds(L"тёмная тема", {L"pane:appearance"}, 1),
              "search: settings panes by Russian and English words (вайфай, night light, тёмная тема)");
        check(finds(L"проводник", {L"explorer.exe"}, 1) && finds(L"explorer", {L"explorer.exe"}, 1), "search: File Explorer");
        check(finds(L"settings", {L"pane:"}, 1), "search: «settings» — System Settings first (Windows Settings are its windows)");
    }});

    section("menubar");
    // 5. Каждое меню строки меню
    int titles = bars_.empty() ? 0 : bars_.front()->titleCount();
    for (int i = 0; i < titles; ++i) {
        S.push_back({150, [=]() mutable { menus_.openFromBar(bars_.front().get(), i); }});
        S.push_back({350, [=]() mutable {
            check(menus_.depth() == 1, "menubar menu " + std::to_string(i) + " opens");
            if (auto* p = menus_.panelAt(0)) check(p->count() > 0, "menu " + std::to_string(i) + " has items");
            shoot(L"menubar-" + std::to_wstring(i), "bm");
        }});
    }
    // 6. Клавиатура и подменю в меню-логотипе
    S.push_back({150, [=]() mutable {
        menus_.closeAll(false);
        if (!bars_.empty()) menus_.openFromBar(bars_.front().get(), 0);
    }});
    S.push_back({300, [=]() mutable {
        // Ищем первый пункт с подменю и идём к нему стрелками
        if (auto* p = menus_.panelAt(0)) {
            int target = -1;
            for (int k = 0; k < p->count(); ++k)
                if (p->item(k).hasSubmenu()) { target = k; break; }
            check(target >= 0, "logo menu has a submenu item");
            for (int guard = 0; guard < 40 && p->highlight() != target; ++guard) menus_.testKey(VK_DOWN);
            check(p->highlight() == target, "arrow keys reach submenu item");
            menus_.testKey(VK_RIGHT);
        }
    }});
    S.push_back({400, [=]() mutable {
        check(menus_.depth() == 2, "Right arrow opens submenu");
        shoot(L"submenu", "ms");
    }});
    S.push_back({150, [=]() mutable { menus_.testKey(VK_LEFT); }});
    S.push_back({250, [=]() mutable {
        check(menus_.depth() == 1, "Left arrow closes submenu");
        menus_.testKey(VK_RIGHT);  // Вправо без подменю у пункта — следующее меню строки
    }});
    S.push_back({300, [=]() mutable {
        check(menus_.depth() >= 1, "menu stays open while switching titles");
        menus_.testKey(VK_ESCAPE);
        menus_.testKey(VK_ESCAPE);
    }});
    S.push_back({400, [=]() mutable { check(menus_.depth() == 0, "Esc closes all menus"); }});
    // 7. [M] «Справка»: поле поиска вверху; набор букв находит пункты других меню строки («Правка › Скопировать»)
    S.push_back({150, [=]() mutable {
        menus_.closeAll(false);
        MenuBar* b = bars_.empty() ? nullptr : bars_.front().get();
        int help = -1;
        for (int i = 0; b && i < b->titleCount(); ++i) {
            const std::vector<MenuItem> items = b->buildMenu(i);
            if (!items.empty() && items.front().search) help = i;
        }
        check(help >= 0, "the Help menu starts with a search field");
        if (help >= 0) menus_.openFromBar(b, help);
    }});
    S.push_back({300, [=]() mutable {
        if (menus_.depth() == 0) return;
        menus_.testType(lang::en() ? L"cop" : L"скоп");
    }});
    S.push_back({300, [=]() mutable {
        MenuPanel* p = menus_.panelAt(0);
        const std::wstring copy = lang::trc(L"меню", L"Скопировать");
        int found = -1;
        for (int k = 0; p && k < p->count(); ++k)
            if (p->item(k).title.rfind(copy, 0) == 0 && p->item(k).action) found = k;
        check(found >= 0, "typing in the Help search lists «Copy» from the Edit menu");
        check(p && found >= 0 && p->highlight() >= 0, "…and the first result is selected (Enter runs it)");
        shoot(L"menubar-help-search", "m");
    }});
    S.push_back({250, [=]() mutable { menus_.testKey(VK_ESCAPE); }}); // очищает поле, меню остаётся
    S.push_back({200, [=]() mutable {
        MenuPanel* p = menus_.panelAt(0);
        check(menus_.depth() == 1 && p && p->count() > 0 && p->item(0).search && p->item(0).title.empty(),
              "Esc in the search field clears it, the Help menu stays open");
        menus_.closeAll(false);
        // Finder (рабочий стол): полное меню Finder Tahoe, пункты окна — серые без окна
        AppContext ctx;
        wchar_t win[MAX_PATH];
        GetWindowsDirectoryW(win, MAX_PATH);
        ctx.app.exePath = toLower(std::wstring(win) + L"\\explorer.exe");
        ctx.name = L"Finder";
        const auto titles = provider_.build(ctx);
        check(titles.size() == 8, "Finder has 8 menus (logo, Finder, File, Edit, View, Go, Window, Help): " + std::to_string(titles.size()));
        if (titles.size() == 8) {
            const auto go = titles[5].build();
            const std::wstring downloads = lang::trc(L"меню", L"Загрузки");
            bool hasDownloads = false, backGrey = false;
            for (const MenuItem& m : go) {
                hasDownloads |= m.title == downloads && m.action && m.enabled;
                if (m.title == lang::trc(L"меню", L"Назад")) backGrey = !m.enabled;
            }
            check(hasDownloads, "Finder › Go › Downloads works on the desktop");
            check(backGrey, "Finder › Go › Back is grey without a Finder window (as on a Mac)");
            const auto window = titles[6].build();
            bool fill = false;
            for (const MenuItem& m : window) fill |= m.title == lang::trc(L"меню", L"Заполнить");
            check(fill, "the Window menu has «Fill» (macOS Tahoe)");
        }
    }});

    section("dock-recents");
    // Раздел недавних приложений Dock: включили — разделитель и недавняя программа справа от закреплённых; выключили —
    // исчезают (список недавних — подменный, только в памяти)
    S.push_back({300, [=]() mutable {
        PinnedEntry e;
        e.name = L"Недавняя программа";
        e.launch = L"C:\\Windows\\System32\\notepad.exe";
        e.exe = L"c:\\windows\\system32\\notepad.exe";
        cfg_.setShowRecentsForTest(true);
        dock_.testSetRecents({e});
    }});
    S.push_back({900, [=]() mutable {
        const auto names = dock_.testInfo().names;
        int seps = 0, rec = -1, lastSep = -1;
        for (size_t i = 0; i < names.size(); ++i) {
            if (names[i] == L"|") seps++, lastSep = (int)i;
            if (names[i] == L"Недавняя программа") rec = (int)i;
        }
        check(rec >= 0 && seps >= 2, "recent apps section appears with its own separator");
        check(rec >= 0 && rec < lastSep, "recent app sits before the stacks separator");
        cfg_.setShowRecentsForTest(false);
        dock_.applyConfig();
    }});
    S.push_back({1200, [=]() mutable {
        check(!dock_.testHasItem(L"Недавняя программа"), "turning recents off removes the section");
        int seps = 0;
        for (const auto& n : dock_.testInfo().names) seps += n == L"|";
        check(seps == 1, "only the stacks separator stays");
    }});

    section("window-prefs");
    // «Рабочий стол и Dock» (WindowActions.cpp): двойное нажатие на строку заголовка окна, активные углы, щелчок по обоям.
    // Хук мыши — его же логикой (InputHooks::testMouse), действия с окном — по-настоящему на тестовом окне
    auto capPt = std::make_shared<POINT>();
    auto rectBefore = std::make_shared<RECT>();
    auto dblClick = [](POINT p) {
        auto& h = InputHooks::get();
        h.testMouse(WM_LBUTTONDOWN, p);
        h.testMouse(WM_LBUTTONUP, p);
        const bool swallowed = h.testMouse(WM_LBUTTONDOWN, p);
        h.testMouse(WM_LBUTTONUP, p);
        return swallowed;
    };
    S.push_back({300, [=]() mutable {
        const RECT& mr = dockMonitor_.rect;
        testWindow_ = CreateWindowExW(WS_EX_TOPMOST, L"TahoeShell.TestWindow", L"Тестовое окно TahoeShell", WS_OVERLAPPEDWINDOW,
                                      mr.left + 300, mr.top + 200, 640, 420, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ShowWindow(testWindow_, SW_SHOWNOACTIVATE);
        RECT r{};
        GetWindowRect(testWindow_, &r);
        *rectBefore = r;
        *capPt = POINT{(r.left + r.right) / 2, r.top + 16};
        cfg_.setWindowPrefsForTest("minimize", false, {});
        applyWindowPrefs();
    }});
    S.push_back({500, [=]() mutable {
        DWORD_PTR hit = 0;
        SendMessageTimeoutW(testWindow_, WM_NCHITTEST, 0, MAKELPARAM(capPt->x, capPt->y), SMTO_ABORTIFHUNG, 200, &hit);
        check(hit == HTCAPTION, "test point is on the window title bar");
        check(dblClick(*capPt), "title double-click goes to TahoeShell, not to Windows (minimize)");
    }});
    S.push_back({900, [=]() mutable {
        check(IsIconic(testWindow_) != FALSE, "title double-click minimizes the window into the Dock");
        ShowWindow(testWindow_, SW_SHOWNOACTIVATE);
        cfg_.setWindowPrefsForTest("fill", false, {});
        applyWindowPrefs();
    }});
    S.push_back({900, [=]() mutable { dblClick(*capPt); }});
    S.push_back({500, [=]() mutable {
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(testWindow_, MONITOR_DEFAULTTONEAREST), &mi);
        RECT v{};
        DwmGetWindowAttribute(testWindow_, DWMWA_EXTENDED_FRAME_BOUNDS, &v, sizeof(v));
        const RECT& w = mi.rcWork;
        check(std::abs(v.left - w.left) <= 2 && std::abs(v.top - w.top) <= 2 && std::abs(v.right - w.right) <= 2 && std::abs(v.bottom - w.bottom) <= 2,
              "title double-click fills the screen between the menu bar and the Dock (fill)");
        check(!IsZoomed(testWindow_), "filled window stays a normal window (not maximized)");
        *capPt = POINT{(v.left + v.right) / 2, v.top + 16};
    }});
    S.push_back({300, [=]() mutable { dblClick(*capPt); }});
    S.push_back({500, [=]() mutable {
        RECT r{};
        GetWindowRect(testWindow_, &r);
        check(EqualRect(&r, rectBefore.get()) != FALSE, "second title double-click returns the window to its place");
        cfg_.setWindowPrefsForTest("zoom", false, {});
        applyWindowPrefs();
        *capPt = POINT{(r.left + r.right) / 2, r.top + 16};
        check(!dblClick(*capPt), "«Увеличить окно» leaves the double-click to Windows");
    }});
    // «Недавние объекты» меню-логотипа: подменю собирается в фоне и приходит в поток интерфейса
    auto recent = std::make_shared<std::vector<MenuItem>>();
    auto recentArrived = std::make_shared<bool>(false);
    S.push_back({100, [=]() mutable {
        MenuBar* b = bars_.empty() ? nullptr : bars_.front().get();
        std::vector<MenuItem> logo = b ? b->buildMenu(0) : std::vector<MenuItem>{};
        // Пункты меню из config/menus приходят уже переведёнными («меню|…», core/Lang.h)
        auto it = std::find_if(logo.begin(), logo.end(), [](const MenuItem& m) { return m.title == lang::trc(L"меню", L"Недавние объекты"); });
        check(it != logo.end() && it->populateAsync, "logo menu has a live «Недавние объекты» submenu");
        if (it != logo.end() && it->populateAsync)
            it->populateAsync([recent, recentArrived](std::vector<MenuItem> items) {
                *recent = std::move(items);
                *recentArrived = true;
            });
    }});
    S.push_back({2500, [=]() mutable {
        check(*recentArrived, "«Недавние объекты» arrive from the background thread");
        int apps = 0, docs = 0, images = 0;
        std::string section, titles;
        for (const MenuItem& m : *recent) {
            if (m.header) section = narrow(m.title);
            else if (!m.separator && m.title != L"Очистить меню") {
                (section == "Программы" ? apps : docs) += 1;
                images += m.image ? 1 : 0;
                if (titles.size() < 300) titles += narrow(m.title) + "; ";
            }
        }
        const bool clearLast = !recent->empty() && recent->back().title == L"Очистить меню";
        check(clearLast, "«Недавние объекты» end with «Очистить меню»");
        check(apps + docs == 0 || images > 0, "recent items carry icons");
        note("recent: apps " + std::to_string(apps) + ", docs " + std::to_string(docs) + ", icons " + std::to_string(images) + " — " + titles);
        // Как пользователь: меню-логотип, стрелками до «Недавних объектов», вправо — подменю приходит из фона
        if (!bars_.empty()) menus_.openFromBar(bars_.front().get(), 0);
    }});
    S.push_back({300, [=]() mutable {
        for (int i = 0; i < 4; ++i) menus_.testKey(VK_DOWN);
        menus_.testKey(VK_RIGHT);
    }});
    S.push_back({2500, [=]() mutable {
        check(menus_.depth() >= 2, "«Недавние объекты» open as a submenu from the keyboard");
        shoot(L"recent-items", "s");
    }});
    S.push_back({600, [=]() mutable { menus_.closeAll(false); }});
    // Автоскрытие строки меню «Всегда» (только в памяти: место под строку не освобождается — окна не двигаются)
    auto menuBarAutohide = std::make_shared<std::string>();
    S.push_back({100, [=]() mutable {
        *menuBarAutohide = cfg_.theme().menuBar.autohide;
        cfg_.setMenuBarAutohideForTest("always");
        requestFrame();
    }});
    S.push_back({900, [=]() mutable {
        MenuBar* b = bars_.empty() ? nullptr : bars_.front().get();
        // Настоящий курсор пользователя у верхнего края держит строку на экране — как и должно быть (24.10.2026: курсор
        // стоял в 0,0 — проверка падала зря)
        POINT cur{};
        GetCursorPos(&cur);
        RECT wr{};
        if (b) GetWindowRect(b->window(), &wr);
        if (b && PtInRect(&wr, cur)) note("menu bar autohide «always»: the real cursor is over the bar — skipping the slide-away check");
        else check(b && !b->barShown() && !IsWindowVisible(b->window()), "menu bar autohide «always»: the bar slides away and its window hides");
        const RECT& mr = b ? b->monitor().rect : dockMonitor_.rect;
        auto& h = InputHooks::get();
        h.testMouse(WM_MOUSEMOVE, POINT{mr.left + 300, mr.top + 300});
        h.testMouse(WM_MOUSEMOVE, POINT{mr.left + 300, mr.top});
    }});
    S.push_back({800, [=]() mutable {
        MenuBar* b = bars_.empty() ? nullptr : bars_.front().get();
        check(b && b->barShown() && IsWindowVisible(b->window()), "menu bar autohide: the bar slides in when the cursor hits the top edge");
        const RECT& mr = b ? b->monitor().rect : dockMonitor_.rect;
        InputHooks::get().testMouse(WM_MOUSEMOVE, POINT{mr.left + 300, mr.top + 300});
    }});
    S.push_back({900, [=]() mutable {
        MenuBar* b = bars_.empty() ? nullptr : bars_.front().get();
        POINT cur{};
        GetCursorPos(&cur);
        RECT wr{};
        if (b) GetWindowRect(b->window(), &wr);
        if (b && PtInRect(&wr, cur)) note("menu bar autohide: the real cursor is over the bar — skipping the slide-away check");
        else check(b && !b->barShown(), "menu bar autohide: the bar slides away when the cursor leaves");
        cfg_.setMenuBarAutohideForTest(*menuBarAutohide);
        requestFrame();
    }});
    S.push_back({900, [=]() mutable {
        MenuBar* b = bars_.empty() ? nullptr : bars_.front().get();
        check(b && b->barShown() && IsWindowVisible(b->window()), "menu bar returns when autohide is back to the user's mode");
    }});
    S.push_back({600, [=]() mutable {
        if (IsZoomed(testWindow_)) ShowWindow(testWindow_, SW_RESTORE);
        // Активные углы: курсор упёрся в левый верхний угол — действие один раз; снова — когда ушёл и вернулся
        cfg_.setWindowPrefsForTest("zoom", false, {"desktop", "", "", ""});
        applyWindowPrefs();
        hotCornerLog_.clear();
        const RECT& mr = dockMonitor_.rect;
        auto& h = InputHooks::get();
        h.testMouse(WM_MOUSEMOVE, POINT{mr.left + 40, mr.top + 40});
        h.testMouse(WM_MOUSEMOVE, POINT{mr.left, mr.top});
        h.testMouse(WM_MOUSEMOVE, POINT{mr.left + 1, mr.top});
    }});
    S.push_back({300, [=]() mutable {
        check(hotCornerLog_ == "desktop+", "hot corner fires once when the cursor hits it");
        note("hot corners: " + hotCornerLog_);
        const RECT& mr = dockMonitor_.rect;
        auto& h = InputHooks::get();
        h.testMouse(WM_MOUSEMOVE, POINT{mr.left + 30, mr.top + 30});
        h.testMouse(WM_MOUSEMOVE, POINT{mr.right - 1, mr.top}); // правый верхний — не задан
        h.testMouse(WM_MOUSEMOVE, POINT{mr.left + 300, mr.top + 300});
        h.testMouse(WM_MOUSEMOVE, POINT{mr.left, mr.top});
    }});
    S.push_back({300, [=]() mutable {
        check(hotCornerLog_ == "desktop+desktop-desktop+", "hot corner re-arms only after the cursor leaves it");
        note("hot corners: " + hotCornerLog_);
        // Щелчок по обоям (рабочий стол под точкой — подмена): щелчок — да, перетаскивание — нет
        cfg_.setWindowPrefsForTest("zoom", true, {});
        applyWindowPrefs();
        wallpaperLog_.clear();
        auto& h = InputHooks::get();
        h.testDesktopAt = [](POINT) { return true; };
        const RECT& mr = dockMonitor_.rect;
        const POINT p{(mr.left + mr.right) / 2 + 200, (mr.top + mr.bottom) / 2};
        h.testMouse(WM_LBUTTONDOWN, p);
        h.testMouse(WM_LBUTTONUP, p);
        h.testMouse(WM_MOUSEMOVE, POINT{mr.left + 300, mr.top + 300});
        Sleep(600); // не двойной щелчок
        h.testMouse(WM_LBUTTONDOWN, p);
        h.testMouse(WM_LBUTTONUP, POINT{p.x + 40, p.y});
    }});
    S.push_back({900, [=]() mutable {
        check(wallpaperLog_ == "click" || wallpaperLog_ == "icon", "click on the wallpaper reaches TahoeShell, a drag does not");
        note("wallpaper: " + wallpaperLog_);
        InputHooks::get().testDesktopAt = nullptr;
        DestroyWindow(testWindow_);
        testWindow_ = nullptr;
        // Сочетания Mission Control: F9 и средняя кнопка — рабочий стол, правый Shift один — Mission Control
        cfg_.setMissionShortcutsForTest({Theme::MissionShortcut{"rshift", ""}, Theme::MissionShortcut{"", ""}, Theme::MissionShortcut{"f9", "middle"}});
        applyWindowPrefs();
        shortcutLog_.clear();
        auto& h = InputHooks::get();
        const bool f9 = h.testKey(WM_KEYDOWN, VK_F9);
        const bool f9rep = h.testKey(WM_KEYDOWN, VK_F9); // автоповтор — не второе срабатывание
        h.testKey(WM_KEYUP, VK_F9);
        check(f9 && f9rep, "shortcut key is taken from the focused program");
        const RECT& mr = dockMonitor_.rect;
        const POINT p{(mr.left + mr.right) / 2, (mr.top + mr.bottom) / 2};
        check(h.testMouse(WM_MBUTTONDOWN, p) && h.testMouse(WM_MBUTTONUP, p), "shortcut mouse button is taken too");
        h.testKey(WM_KEYDOWN, VK_RSHIFT);
        h.testKey(WM_KEYUP, VK_RSHIFT);        // один Shift — сочетание
        h.testKey(WM_KEYDOWN, VK_RSHIFT);
        h.testKey(WM_KEYDOWN, 'A');
        h.testKey(WM_KEYUP, 'A');
        h.testKey(WM_KEYUP, VK_RSHIFT);        // Shift+A — нет
    }});
    S.push_back({400, [=]() mutable {
        check(shortcutLog_ == "331", "mission shortcuts: F9, middle button, lone right Shift (not Shift+A)");
        note("shortcuts: " + shortcutLog_);
        cfg_.load(opts_.configDir); // свои настройки пользователя — обратно
        applyWindowPrefs();
    }});
    section("leaks");
    // Утечки: Spotlight (с режимами), Пункт управления и меню много раз открываются и закрываются — дескрипторы, объекты
    // GDI/USER и память не растут. Два первых круга — разогрев (кэши значков, шрифтов), замер — по шести следующим
    struct Res {
        DWORD handles = 0, gdi = 0, user = 0;
        SIZE_T priv = 0;
    };
    auto res = [] {
        Res r;
        GetProcessHandleCount(GetCurrentProcess(), &r.handles);
        r.gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        r.user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
        PROCESS_MEMORY_COUNTERS_EX pm{};
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof(pm))) r.priv = pm.PrivateUsage;
        return r;
    };
    auto leakBase = std::make_shared<Res>();
    for (int round = 0; round < 8; ++round) {
        if (round == 2) S.push_back({300, [=]() mutable { *leakBase = res(); }});
        S.push_back({200, [=]() mutable { toggleSpotlight(); }});
        S.push_back({350, [=]() mutable { spotlight_.testSetMode(Spotlight::Mode::Apps); }});
        S.push_back({350, [=]() mutable { spotlight_.testSetMode(Spotlight::Mode::Files); }});
        S.push_back({350, [=]() mutable { spotlight_.testSetMode(Spotlight::Mode::Actions); }});
        S.push_back({350, [=]() mutable {
            spotlight_.testType(L"\x1b\x1b");
            if (spotlight_.isOpen()) toggleSpotlight();
        }});
        S.push_back({350, [=]() mutable {
            if (!bars_.empty()) toggleControlCenter(bars_.front().get());
        }});
        S.push_back({450, [=]() mutable {
            cc_.hide(false);
            setCcActive(false);
            if (!bars_.empty()) menus_.openFromBar(bars_.front().get(), 1);
        }});
        S.push_back({300, [=]() mutable { menus_.closeAll(false); }});
    }
    S.push_back({600, [=]() mutable {
        const Res a = res(), b = *leakBase;
        char buf[256];
        snprintf(buf, sizeof(buf), "leaks over 6 rounds: handles %lu → %lu, GDI %lu → %lu, USER %lu → %lu, private %.1f → %.1f MB",
                 b.handles, a.handles, b.gdi, a.gdi, b.user, a.user, b.priv / 1048576.0, a.priv / 1048576.0);
        note(buf);
        check(a.gdi <= b.gdi + 10 && a.user <= b.user + 10, "no GDI/USER object leaks over 6 rounds of Spotlight, Control Center, menus");
        check(a.handles <= b.handles + 30, "no handle leaks over those rounds");
        check(a.priv <= b.priv + (SIZE_T)32 * 1048576, "memory does not keep growing over those rounds (< 32 MB)");
    }});
    section("about");
    // «Об этом компьютере» [M] «Об этом Mac»: из меню-логотипа — своё окно (не страница Windows) шириной 327, строки
    // процессора, графики, памяти и Windows, «Подробнее…» нажимается; повторно — то же окно; закрывается
    S.push_back({100, [=]() mutable { runBuiltinAction("about-computer", nullptr, &tracker_); }});
    S.push_back({700, [=]() mutable {
        check(about_.isOpen(), "«About This Computer» in the logo menu opens its own window");
        const RECT r = about_.contentRect();
        const float s = about_.scale();
        check(std::abs((r.right - r.left) - cfg_.theme().desktopWindows.aboutWidth * s) <= 2, "About window is 327 pt wide, as on the Mac");
        check(about_.testRowCount() >= 4, "About window lists processor, graphics, memory and Windows");
        about_.requestSnapshot(dir + L"about.png", nullptr);
        requestFrame();
    }});
    S.push_back({300, [=]() mutable {
        check(about_.testPressButton(), "«More Info…» button presses");
        runBuiltinAction("about-computer", nullptr, &tracker_);
        check(about_.isOpen(), "opening it again keeps the same window");
        about_.hide(false);
    }});
    S.push_back({300, [=]() mutable { check(!about_.isOpen(), "About window closes"); }});
    section("island");
    // «Остров»: простой (всегда / при наведении / только события), музыка в вырезе, раскрытие и вкладки, кнопки, таймер с
    // «каплей», уведомления (группировка, смахивание), полка, подсказка громкости, загрузка, приём файлов, выключение.
    // Всё своё: музыка, уведомления, файлы на полке (только в памяти) — программы и файлы пользователя не трогаем
    auto islandSong = [](const wchar_t* title) {
        MediaState m;
        m.has = m.playing = m.canPrevious = m.canNext = m.canSeek = true;
        m.title = title;
        m.artist = L"Исполнитель";
        m.position = 30;
        m.duration = 200;
        m.positionAt = GetTickCount64();
        m.artworkSerial = 1;
        return m;
    };
    auto islandClick = [this](POINT p) {
        island_.testMouse(WM_MOUSEMOVE, (float)p.x, (float)p.y);
        island_.testMouse(WM_LBUTTONDOWN, (float)p.x, (float)p.y);
        island_.testMouse(WM_LBUTTONUP, (float)p.x, (float)p.y);
    };
    auto islandShoot = [=](const wchar_t* name) {
        island_.requestSnapshot(dir + name, nullptr);
        requestFrame();
    };
    S.push_back({100, [=]() mutable {
        cfg_.islandForTest() = IslandTheme{};
        cfg_.islandForTest().idle = "events";
        island_.testSetMedia(MediaState{});
        island_.testReset();
    }});
    S.push_back({1500, [=]() mutable {
        check(!island_.isOpen(), "idle «only events», nothing happens — no island at all");
        check(!primaryBar() || primaryBar()->centerGap() == 0, "no island — the menu bar keeps its middle");
        cfg_.islandForTest().idle = "always";
        island_.configChanged();
    }});
    S.push_back({1000, [=]() mutable {
        const auto& th = cfg_.theme().island;
        check(island_.isOpen() && island_.view() == Island::View::Idle, "idle «always» — an empty notch, like a MacBook");
        check(std::abs(island_.testWidth() - th.idleWidth) <= 1 && std::abs(island_.testHeight() - th.compactHeight) <= 1, "idle notch has its size");
        islandShoot(L"island-idle.png");
        island_.testSetMedia(islandSong(L"Песня один"));
        island_.testSetWave(0.8f);
    }});
    S.push_back({1100, [=]() mutable {
        const auto& th = cfg_.theme().island;
        check(island_.view() == Island::View::Compact, "music plays — compact view");
        check(std::abs(island_.testWidth() - th.compactWidth) <= 1, "compact notch has its size");
        check(!primaryBar() || primaryBar()->centerGap() > 0, "menu bar leaves room for the notch");
        const RECT r = island_.contentRect();
        const MonitorInfo& mon = primaryBar()->monitor();
        check((r.left + r.right) / 2 == (mon.rect.left + mon.rect.right) / 2 && r.top == mon.rect.top, "notch sits at the top in the middle of the main monitor");
        islandShoot(L"island-compact.png");
    }});
    S.push_back({200, [=]() mutable { const POINT c = island_.testPoint("center"); island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y); }});
    S.push_back({1400, [=]() mutable {
        const auto& th = cfg_.theme().island;
        check(island_.view() == Island::View::Expanded && island_.page() == Island::Page::Media, "cursor on the notch opens the music page");
        check(std::abs(island_.testWidth() - th.cardWidth) <= 1 && std::abs(island_.testHeight() - th.mediaHeight) <= 1, "music page has its size");
        check(island_.testResting(), "the spring settles in under 1.4 s (Apple: no longer than 2 s)");
        check(island_.testPageCount() == 1, "only music has something to show — one page, no page switcher");
        islandShoot(L"island-media.png");
        islandClick(island_.testPoint("prev"));
        islandClick(island_.testPoint("play"));
        islandClick(island_.testPoint("next"));
        islandClick(island_.testPoint("seek"));
        check(island_.testLog() == "previous play next seek ", "music buttons and the progress bar work: " + island_.testLog());
        islandClick(island_.testPoint("art"));
        check(island_.testLog().find("open") != std::string::npos, "the artwork opens the player");
        islandClick(island_.testPoint("play")); // музыка снова играет
        // [M IMG_3036] новая песня, пока плеер на виду, — обложка переворачивается (кадры переворота рисуются: 04.11 эффект с
        // отвязанным входом ронял весь кадр — остров пропадал)
        MediaState two = islandSong(L"Песня два");
        two.artworkSerial = 2;
        island_.testSetMedia(two);
    }});
    S.push_back({150, [=]() mutable {
        check(island_.testFlipping(), "a new song while the player is open — the artwork flips");
        islandShoot(L"island-flip.png");
    }});
    S.push_back({1100, [=]() mutable {
        check(!island_.testFlipping() && island_.view() == Island::View::Expanded, "the flip ends by itself, the player stays open");
        island_.testSetMedia(islandSong(L"Песня один"));
    }});
    S.push_back({1100, [=]() mutable {
        island_.testShelfAdd({exeDir() + L"\\TahoeShell.exe", opts_.configDir, opts_.configDir + L"\\theme.json"});
    }});
    S.push_back({500, [=]() mutable {
        const auto& th = cfg_.theme().island;
        const float header = th.tabInset + th.tabHeight + th.headerGap - th.contentTop;
        check(island_.testPageCount() == 2, "files on the shelf — a second page: a switcher with two icons in the header");
        check(std::abs(island_.testHeight() - (th.mediaHeight + header)) <= 1, "the header pushes the music page down — the island grows by it");
        check(island_.testUnseen(Island::Page::Shelf), "files landed while music was open — a blue dot on the shelf icon");
        islandWidth_ = island_.testWidth();
        islandShoot(L"island-tabs.png");
    }});
    // Снимок — на следующем кадре: щёлкать по вкладке — шагом позже
    S.push_back({200, [=]() mutable { islandClick(island_.testPoint("tab1")); }});
    S.push_back({900, [=]() mutable {
        const auto& th = cfg_.theme().island;
        const float header = th.tabInset + th.tabHeight + th.headerGap - th.contentTop;
        check(island_.page() == Island::Page::Shelf, "the second icon is the shelf");
        check(!island_.testUnseen(Island::Page::Shelf), "the shelf is seen — its blue dot is gone");
        check(std::abs(island_.testWidth() - islandWidth_) <= 1, "pages share one width — the switcher stays under the cursor (" +
                                                                    std::to_string((int)islandWidth_) + " / " + std::to_string((int)island_.testWidth()) + " pt)");
        check(island_.testShelfCount() == 3 && std::abs(island_.testHeight() - (th.shelfHeight + header)) <= 1, "files land on the shelf, the page has its size");
        check(island_.testVisibleLayers() == 1, "page switch: only one page is visible at a time");
        islandShoot(L"island-shelf.png");
        islandClick(island_.testPoint("tile0"));
        island_.testMouse(WM_LBUTTONDOWN, (float)island_.testPoint("tile1").x, (float)island_.testPoint("tile1").y);
        island_.testMouse(WM_MOUSEMOVE, (float)island_.testPoint("tile1").x + 20, (float)island_.testPoint("tile1").y + 20);
        island_.testMouse(WM_LBUTTONUP, (float)island_.testPoint("tile1").x + 20, (float)island_.testPoint("tile1").y + 20);
        check(island_.testLog().find("drag1") != std::string::npos, "a shelf tile can be dragged out");
        islandClick(island_.testPoint("tile2"));
        SendMessageW(island_.inputWindow(), WM_KEYDOWN, VK_DELETE, 0); // Delete — убрать выбранное
        check(island_.testShelfCount() == 2, "Delete takes the selected file off the shelf");
        // «×» в углу плитки под курсором — убрать её с полки (сначала курсор на плитку: «×» видна только у неё)
        island_.testShelfAdd({opts_.configDir + L"\\motion.json"});
        const POINT tile = island_.testPoint("tile2");
        island_.testMouse(WM_MOUSEMOVE, (float)tile.x, (float)tile.y);
        islandClick(island_.testPoint("untile2"));
        check(island_.testShelfCount() == 2 && island_.testLog().find("untile") != std::string::npos, "the «×» on a hovered tile takes it off the shelf");
        Notice n;
        n.id = 5;
        n.aumid = L"TelegramDesktop";
        n.app = L"Telegram";
        n.title = L"Анна";
        n.body = L"Созвон через 10 минут";
        island_.testNotice(n);
    }});
    S.push_back({500, [=]() mutable {
        check(island_.view() == Island::View::Expanded && island_.testBannerCount() == 1, "a notification while the island is open waits in the queue");
        check(island_.testPageCount() == 3, "notification history is a third page");
        check(island_.testUnseen(Island::Page::Notices), "it came while the shelf was open — a blue dot on the bell");
        // Вкладку нажимают, пока прежняя страница ещё уходит, — переключатель всё равно отвечает (он в шапке, она не уходит)
        islandClick(island_.testPoint("tab0"));
        islandClick(island_.testPoint("tab2"));
    }});
    S.push_back({900, [=]() mutable {
        check(island_.page() == Island::Page::Notices, "the third icon is notifications — the switcher answers even mid-transition");
        islandShoot(L"island-notices.png");
    }});
    S.push_back({200, [=]() mutable {
        // Шагом позже: снимок страницы выше — до щелчков (иначе на нём уходящее содержимое)
        islandClick(island_.testPoint("row0"));
        check(island_.testLog().find("notice") != std::string::npos, "a notification row opens its app");
        islandClick(island_.testPoint("clear"));
    }});
    S.push_back({900, [=]() mutable {
        check(island_.page() != Island::Page::Notices && island_.testPageCount() == 2, "«Clear» empties the history — the page goes away");
        island_.openPage(Island::Page::Timer);
    }});
    S.push_back({900, [=]() mutable {
        const auto& th = cfg_.theme().island;
        const float header = th.tabInset + th.tabHeight + th.headerGap - th.contentTop;
        check(island_.page() == Island::Page::Timer && std::abs(island_.testHeight() - (th.pickerHeight + header)) <= 1,
              "Timer from Control Center: a ruler and «Start Timer» (iOS 27)");
        check(std::abs(island_.testPick() - th.rulerDefault) < 0.01, "the ruler starts at " + std::to_string((int)th.rulerDefault) + " min");
        islandShoot(L"island-timer-presets.png");
    }});
    // Щелчок на 5 делений правее указателя — линейка едет туда; протянули на 3 деления влево — ещё +3
    S.push_back({200, [=]() mutable { islandClick(island_.testPoint("ruler+5")); }});
    S.push_back({500, [=]() mutable {
        const auto& th = cfg_.theme().island;
        check(std::abs(island_.testPick() - (th.rulerDefault + 5)) < 0.01, "a click on the ruler picks that minute: " + std::to_string(island_.testPick()));
        const POINT a = island_.testPoint("ruler"), b = island_.testPoint("ruler-3");
        island_.testMouse(WM_MOUSEMOVE, (float)a.x, (float)a.y);
        island_.testMouse(WM_LBUTTONDOWN, (float)a.x, (float)a.y);
        island_.testMouse(WM_MOUSEMOVE, (float)(a.x + b.x) * 0.5f, (float)a.y);
        island_.testMouse(WM_MOUSEMOVE, (float)b.x, (float)a.y);
        island_.testMouse(WM_LBUTTONUP, (float)b.x, (float)a.y);
    }});
    S.push_back({500, [=]() mutable {
        const auto& th = cfg_.theme().island;
        check(std::abs(island_.testPick() - (th.rulerDefault + 8)) < 0.01, "dragging the ruler left adds minutes: " + std::to_string(island_.testPick()));
        islandClick(island_.testPoint("start"));
    }});
    S.push_back({900, [=]() mutable {
        const auto& th = cfg_.theme().island;
        check(island_.testLog().find("timer") != std::string::npos && std::abs(island_.testTimerTotal() - (th.rulerDefault + 8) * 60) < 1,
              "«Start Timer» starts the timer for the picked minutes");
        const float header = th.tabInset + th.tabHeight + th.headerGap - th.contentTop;
        check(std::abs(island_.testHeight() - (th.timerHeight + header)) <= 1, "running timer page has its size");
        islandShoot(L"island-timer.png");
        island_.testMouse(WM_MOUSELEAVE, -1, -1);
    }});
    // Запущенный таймер держится раскрытым startHold (подтверждение, как у Apple) — потом сворачивается
    S.push_back({1500 + (int)(cfg_.motion().island.startHold * 1000), [=]() mutable {
        check(island_.view() == Island::View::Banner, "the waiting notification shows once the island folds");
        // Смахнуть вверх — втянуть обратно в вырез
        const POINT c = island_.testPoint("center");
        island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y + 20);
        island_.testMouse(WM_LBUTTONDOWN, (float)c.x, (float)c.y + 20);
        island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y - 30);
        island_.testMouse(WM_LBUTTONUP, (float)c.x, (float)c.y - 30);
        island_.testMouse(WM_MOUSELEAVE, -1, -1);
        check(island_.testLog().find("swipe") != std::string::npos && island_.testBannerCount() == 0, "swiping a banner up tucks it into the notch");
    }});
    S.push_back({1300, [=]() mutable {
        check(island_.view() == Island::View::Compact, "cursor left — the island folds back");
        check(island_.testBubble(), "two activities: the second one buds off as a bubble");
        islandShoot(L"island-split.png");
    }});
    // [M запись пользователя 04.11] Крестик идущего таймера: остров уходит с капсулой, какой она была (не линейкой); уходящую
    // капсулу рисовали по кнопкам остановленного таймера — их нет, оболочка падала
    S.push_back({200, [=]() mutable { island_.openPage(Island::Page::Timer); }});
    S.push_back({900, [=]() mutable {
        check(island_.page() == Island::Page::Timer && island_.testTimerTotal() > 0, "the running timer opens from the island");
        islandClick(island_.testPoint("button1"));
    }});
    S.push_back({700, [=]() mutable {
        check(island_.testTimerTotal() == 0 && island_.page() != Island::Page::Timer, "the cross cancels the timer and its page goes away");
        island_.testMouse(WM_MOUSELEAVE, -1, -1);
    }});
    // Снимок — на следующем кадре: сбрасывать остров — шагом позже (иначе на снимке уже без таймера)
    S.push_back({200, [=]() mutable {
        island_.testReset();
        Notice n;
        n.id = 7;
        n.aumid = L"TelegramDesktop";
        n.app = L"Telegram";
        n.title = L"Анна";
        n.body = L"Созвон через 10 минут";
        n.time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        for (int i = 0; i < 3; ++i) island_.testNotice(n);
        n.aumid = L"com.squirrel.Discord.Discord";
        n.app = L"Discord";
        island_.testNotice(n);
    }});
    S.push_back({1000, [=]() mutable {
        check(island_.view() == Island::View::Banner, "a notification shows as a banner");
        check(island_.testBannerCount() == 2, "notifications of one app are grouped, others queue: " + std::to_string(island_.testBannerCount()));
        islandShoot(L"island-banner.png");
    }});
    // Снимок делается на следующем кадре — смахивание (и любое «дальше») только после него, иначе на снимке пустая форма
    S.push_back({300, [=]() mutable {
        const POINT c = island_.testPoint("center");
        island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y);
        island_.testMouse(WM_LBUTTONDOWN, (float)c.x, (float)c.y);
        island_.testMouse(WM_MOUSEMOVE, (float)c.x + 90, (float)c.y);
        island_.testMouse(WM_LBUTTONUP, (float)c.x + 90, (float)c.y);
        island_.testMouse(WM_MOUSELEAVE, -1, -1);
        check(island_.testLog().find("swipe") != std::string::npos && island_.testBannerCount() == 1, "a swipe dismisses the banner, the next one waits");
    }});
    // Курсор задержался на баннере уведомления — оно раскрывается на месте: текст целиком [пользователь 16.11: «навести — станет
    // больше»]; ушёл — обратно. Нажатие — поле ответа (программа его даёт), печать, Enter — ответ ушёл, баннер прочь.
    // Второе нажатие (по раскрытому, не по полю) — открыть чат. Без поля ответа — нажатие сразу открывает программу
    auto longNotice = [](uint32_t id, bool reply) {
        Notice n;
        n.id = id;
        n.aumid = L"TelegramDesktop";
        n.app = L"Telegram";
        n.title = L"Family";
        n.body = L"Anna: we are leaving at eight, please bring the blue bag and the charger, and call me when you are at the station";
        n.canReply = reply;
        n.replyHint = L"Reply";
        n.time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        return n;
    };
    S.push_back({500, [=]() mutable {
        island_.testReset();
        island_.testNotice(longNotice(70, true));
    }});
    S.push_back({600, [=]() mutable {
        const POINT c = island_.testPoint("center");
        island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y);
    }});
    S.push_back({800, [=]() mutable {
        const float bh = cfg_.theme().island.bannerHeight;
        check(island_.view() == Island::View::Banner && island_.testNoticeStage() == 1 && island_.testHeight() > bh + 8,
              "the cursor stays on a notification — it grows in place and shows the whole text (" + std::to_string((int)island_.testHeight()) + " pt)");
        islandShoot(L"island-notice-full.png");
    }});
    S.push_back({300, [=]() mutable {
        island_.testMouse(WM_MOUSELEAVE, -1, -1);
    }});
    S.push_back({700, [=]() mutable {
        check(island_.testNoticeStage() == 0 && std::abs(island_.testHeight() - cfg_.theme().island.bannerHeight) <= 1,
              "the cursor leaves — the notification shrinks back to a banner");
        const POINT c = island_.testPoint("center");
        island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y);
        island_.testMouse(WM_LBUTTONDOWN, (float)c.x, (float)c.y);
        island_.testMouse(WM_LBUTTONUP, (float)c.x, (float)c.y);
    }});
    S.push_back({700, [=]() mutable {
        check(island_.testNoticeStage() == 2 && island_.replying() && island_.testLog().find("notice") == std::string::npos,
              "the first click opens a reply field (the app is not opened)");
        for (wchar_t ch : std::wstring(L"On my way")) island_.replyChar(ch);
        island_.replyChar(L''); // Backspace приходит буквой (WM_CHAR 8)
        island_.replyChar(L'!');
        check(island_.testReplyText() == L"On my wa!", "typing in the reply field (Backspace too)");
        islandShoot(L"island-notice-reply.png");
    }});
    S.push_back({300, [=]() mutable {
        island_.replyKey(VK_RETURN);
        check(island_.testLog().find("reply ") != std::string::npos && island_.testBannerCount() == 0 && !island_.replying(),
              "Return sends the reply and the banner goes away");
        island_.testReset();
        island_.testNotice(longNotice(71, true));
    }});
    S.push_back({600, [=]() mutable {
        const POINT c = island_.testPoint("center");
        island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y);
        island_.testMouse(WM_LBUTTONDOWN, (float)c.x, (float)c.y);
        island_.testMouse(WM_LBUTTONUP, (float)c.x, (float)c.y);
    }});
    S.push_back({700, [=]() mutable {
        const POINT c = island_.testPoint("center"); // над полем — шапка уведомления (заголовок), не поле
        island_.testMouse(WM_LBUTTONDOWN, (float)c.x, (float)c.y);
        island_.testMouse(WM_LBUTTONUP, (float)c.x, (float)c.y);
        check(island_.testLog().find("notice") != std::string::npos && !island_.replying(), "the second click opens the chat");
        island_.testMouse(WM_MOUSELEAVE, -1, -1);
        island_.testReset();
        island_.testNotice(longNotice(72, true));
    }});
    S.push_back({600, [=]() mutable {
        const POINT c = island_.testPoint("center");
        island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y);
        island_.testMouse(WM_LBUTTONDOWN, (float)c.x, (float)c.y);
        island_.testMouse(WM_LBUTTONUP, (float)c.x, (float)c.y);
    }});
    S.push_back({600, [=]() mutable {
        island_.replyKey(VK_ESCAPE);
        check(!island_.replying() && island_.testBannerCount() == 1, "Esc closes the reply field, the notification stays");
        island_.testMouse(WM_MOUSELEAVE, -1, -1);
        island_.testReset();
        island_.testNotice(longNotice(73, false));
    }});
    S.push_back({600, [=]() mutable {
        const POINT c = island_.testPoint("center");
        island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y);
        island_.testMouse(WM_LBUTTONDOWN, (float)c.x, (float)c.y);
        island_.testMouse(WM_LBUTTONUP, (float)c.x, (float)c.y);
        check(island_.testLog().find("notice") != std::string::npos && !island_.replying(), "no reply in the app — a click opens it right away");
        island_.testMouse(WM_MOUSELEAVE, -1, -1);
    }});
    // Картинка сообщения [пользователь 16.11: «отправили картинку — в острове только текст»]: миниатюра справа в баннере,
    // крупно под текстом в раскрытом (наведение)
    S.push_back({600, [=]() mutable {
        island_.testReset();
        Notice n = longNotice(74, false);
        n.body = L"Anna: Photo";
        n.pictureW = 160;
        n.pictureH = 100;
        n.picture.assign((size_t)n.pictureW * n.pictureH * 4, 0);
        for (size_t i = 0; i < n.picture.size(); i += 4) n.picture[i] = n.picture[i + 1] = 160, n.picture[i + 2] = 230, n.picture[i + 3] = 255;
        island_.testNotice(n);
    }});
    S.push_back({700, [=]() mutable {
        check(island_.view() == Island::View::Banner && island_.testPictures() >= 1, "a picture in a notification shows as a thumbnail in the banner");
        islandShoot(L"island-notice-picture.png");
    }});
    S.push_back({300, [=]() mutable {
        const POINT c = island_.testPoint("center");
        island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y);
    }});
    S.push_back({800, [=]() mutable {
        const auto& th = cfg_.theme().island;
        check(island_.testNoticeStage() == 1 && island_.testHeight() > th.bannerHeight + th.noticePictureGap + 60,
              "the cursor stays on it — the picture shows large under the text (" + std::to_string((int)island_.testHeight()) + " pt)");
        islandShoot(L"island-notice-picture-full.png");
    }});
    S.push_back({300, [=]() mutable { island_.testMouse(WM_MOUSELEAVE, -1, -1); }});
    S.push_back({900, [=]() mutable {
        island_.testReset();
        island_.showHud(Island::Hud::Volume, 0.6f, false, L"");
    }});
    S.push_back({500, [=]() mutable {
        const auto& th = cfg_.theme().island;
        // Ширина — по содержимому («Остров 2.0»): отступ, значок, hudGap, полоска, отступ — не уже пустой капсулы, не шире hudWidth
        const float want = std::clamp(th.artCompactX + th.artCompact + th.hudGap + th.hudBar + th.waveCompactX, std::min(th.idleWidth, th.hudWidth), th.hudWidth);
        check(island_.view() == Island::View::Hud && std::abs(island_.testWidth() - want) <= 1.5f,
              "volume shows inside the island, as wide as the speaker and the bar (" + std::to_string((int)island_.testWidth()) + " pt)");
        island_.testResetOverlap();
        for (int i = 1; i <= 6; ++i) island_.showHud(Island::Hud::Volume, 0.6f + i * 0.0625f, false, L""); // клавишу держат
    }});
    S.push_back({400, [=]() mutable {
        check(island_.view() == Island::View::Hud && island_.testVisibleLayers() == 1 && island_.testOverlapFrames() == 0,
              "holding the volume key changes the bar in place — no re-animation");
        islandShoot(L"island-hud.png");
    }});
    // Смена раскладки на месте: подпись сменяется плавно (прежняя тает, новая проявляется), капсула едет к новой ширине без
    // нового появления; [M видео 03.11] раньше «русский» вставал сразу и 100 мс был «русск…»
    S.push_back({1800, [=]() mutable {
        island_.testReset();
        island_.showHud(Island::Hud::Layout, 0, false, L"Русский");
    }});
    S.push_back({600, [=]() mutable {
        islandWidth_ = island_.testWidth();
        island_.testResetOverlap();
        island_.showHud(Island::Hud::Layout, 0, false, L"English");
    }});
    S.push_back({90, [=]() mutable { islandShoot(L"island-layout-swap.png"); }}); // посреди смены: прежняя тает, новая проявляется
    S.push_back({500, [=]() mutable {
        check(island_.view() == Island::View::Hud && island_.testVisibleLayers() == 1 && island_.testOverlapFrames() == 0,
              "another layout changes the hint in place — no re-animation of the island");
        check(island_.testResting(), "the capsule settles to the new width within half a second");
        check(island_.testWidth() <= islandWidth_ + 0.5f, "«English» is not wider than «Русский» (" + std::to_string((int)islandWidth_) + " → " +
                                                              std::to_string((int)island_.testWidth()) + " pt)");
        islandShoot(L"island-layout.png");
    }});
    S.push_back({1800, [=]() mutable {
        check(island_.view() != Island::View::Hud, "the volume hint goes away by itself");
        island_.testSetMedia(MediaState{}); // полка одна (без музыки) — своей ширины, а не общей ширины нескольких страниц
        DownloadItem d;
        d.key = L"selftest";
        d.name = L"file.zip";
        d.bytes = 12u << 20;
        d.changedAt = GetTickCount64();
        island_.testDownload(d);
    }});
    S.push_back({800, [=]() mutable {
        check(island_.view() == Island::View::Compact, "a download in progress shows in the notch");
        islandShoot(L"island-download.png");
        // Раскрытая полка с одной загрузкой — по своим плиткам, а не во всю ширину полки
        island_.testOpen(Island::View::Expanded, Island::Page::Shelf);
    }});
    S.push_back({900, [=]() mutable {
        const auto& th = cfg_.theme().island;
        check(island_.view() == Island::View::Expanded && std::abs(island_.testWidth() - th.cardWidth) <= 2,
              "the shelf is as wide as every other card (" + std::to_string((int)island_.testWidth()) + " pt)");
        islandShoot(L"island-download-shelf.png");
        island_.testMouse(WM_MOUSELEAVE, -1, -1);
        island_.testOpen(Island::View::Compact);
    }});
    S.push_back({700, [=]() mutable {
        DownloadItem d;
        d.key = L"selftest";
        d.name = L"file.zip";
        d.path = opts_.configDir + L"\\theme.json";
        d.bytes = 12u << 20;
        d.done = true;
        island_.testDownload(d);
    }});
    S.push_back({900, [=]() mutable {
        check(island_.view() == Island::View::Banner, "a finished download shows a banner");
        islandShoot(L"island-download-done.png");
    }});
    S.push_back({300, [=]() mutable {
        island_.testReset();
        island_.testOpen(Island::View::Drop);
    }});
    S.push_back({900, [=]() mutable {
        check(island_.view() == Island::View::Drop, "dragging files to the island opens the drop pocket");
        islandShoot(L"island-drop.png");
        island_.testOpen(Island::View::Compact);
    }});
    // Стресс: курсор туда-сюда, нажатия во время анимации, уведомления, громкость, смена песни, перетаскивание файла — всё
    // вперемешку и быстрее анимаций. Содержимое двух видов не должно появиться вместе ни в одном кадре
    S.push_back({600, [=]() mutable {
        island_.testReset();
        island_.testSetMedia(islandSong(L"Песня один"));
        island_.testShelfAdd({opts_.configDir + L"\\theme.json"});
        island_.testResetOverlap();
    }});
    for (int round = 0; round < 3; ++round) {
        S.push_back({70, [=]() mutable { const POINT c = island_.testPoint("center"); island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y); }});
        S.push_back({120, [=]() mutable { island_.testMouse(WM_MOUSELEAVE, -1, -1); }});
        S.push_back({60, [=]() mutable {
            const POINT c = island_.testPoint("center");
            island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y);
            islandClick(c);
        }});
        S.push_back({90, [=]() mutable {
            Notice n;
            n.id = 100 + round;
            n.aumid = round % 2 ? L"com.squirrel.Discord.Discord" : L"TelegramDesktop";
            n.app = round % 2 ? L"Discord" : L"Telegram";
            n.title = L"Сообщение";
            n.body = L"Текст";
            island_.testNotice(n);
            island_.showHud(Island::Hud::Volume, 0.3f + round * 0.1f, false, L"");
        }});
        S.push_back({50, [=]() mutable { island_.testSetMedia(islandSong(round % 2 ? L"Песня два" : L"Песня три")); }});
        S.push_back({80, [=]() mutable { island_.testOpen(Island::View::Drop); }});
        S.push_back({110, [=]() mutable {
            island_.testOpen(Island::View::Expanded, Island::Page::Shelf);
            islandClick(island_.testPoint("tab0"));
        }});
        S.push_back({90, [=]() mutable { island_.testMouse(WM_MOUSELEAVE, -1, -1); island_.testOpen(Island::View::Compact); }});
    }
    S.push_back({2600, [=]() mutable {
        check(island_.testOverlapFrames() == 0, "stress: content of two views never shows together (frames with overlap: " +
                                                     std::to_string(island_.testOverlapFrames()) + ", max " + std::to_string(island_.testOverlapMax()) + ")");
        check(island_.isOpen() && island_.view() != Island::View::None, "stress: the island is still there and answers");
    }});
    S.push_back({4500, [=]() mutable {
        check(island_.testResting() && island_.testVisibleLayers() <= 1, "stress: everything comes to rest with one view");
        island_.testReset();
        island_.testSetMedia(islandSong(L"Песня один"));
    }});
    // Строка меню легла над островом (её поднимают при смене настроек, тем, мониторов) — мышь всё равно у острова, и он
    // сам поднимается обратно
    S.push_back({800, [=]() mutable {
        MenuBar* bar = primaryBar();
        HWND hit = island_.inputWindow();
        if (!bar || !hit) return;
        SetWindowPos(bar->window(), HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        const RECT c = island_.contentRect();
        const POINT p{c.left + (LONG)std::lround(island_.testPoint("center").x * island_.scale()), c.top + 6};
        const LRESULT ht = SendMessageW(bar->window(), WM_NCHITTEST, 0, MAKELPARAM(p.x, p.y));
        check(ht == HTTRANSPARENT, "menu bar over the island lets the mouse through to it");
    }});
    S.push_back({400, [=]() mutable {
        MenuBar* bar = primaryBar();
        HWND hit = island_.inputWindow();
        if (!bar || !hit) return;
        int order = 0, barAt = -1, islandAt = -1;
        for (HWND w = GetTopWindow(nullptr); w && (barAt < 0 || islandAt < 0); w = GetWindow(w, GW_HWNDNEXT), ++order) {
            if (w == bar->window()) barAt = order;
            if (w == hit) islandAt = order;
        }
        check(islandAt >= 0 && barAt >= 0 && islandAt < barAt, "the island raised itself above the menu bar again");
        cfg_.islandForTest().enabled = false;
        island_.configChanged();
    }});
    S.push_back({900, [=]() mutable {
        check(!island_.isOpen() || island_.view() == Island::View::None, "switched off in Settings — no island even with music");
        cfg_.islandForTest() = IslandTheme{};
        island_.testSetMedia(MediaState{});
        island_.testReset();
        island_.configChanged();
    }});
    // Навели и сразу щёлкнули, чтобы раскрыть, а наведение раскрыло раньше: щелчок по раскрывающейся карточке — не «открыть
    // программу музыки» (окно музыки вылезало само) [M 03.11]
    S.push_back({600, [=]() mutable {
        island_.testSetMedia(islandSong(L"Песня"));
        const POINT c = island_.testPoint("center");
        island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y);
    }});
    S.push_back({260, [=]() mutable { // раскрытие идёт (наведение — 0.18 с), карточка ещё проявляется
        const POINT a = island_.testPoint("art");
        islandClick(a);
    }});
    S.push_back({900, [=]() mutable {
        check(island_.testLog().find("open") == std::string::npos, "a click on the card while it opens from hover does not open the music app: " +
                                                                       island_.testLog());
        islandClick(island_.testPoint("art"));
        check(island_.testLog().find("open") != std::string::npos, "…a click on the opened card does");
        island_.testMouse(WM_MOUSELEAVE, -1, -1);
        island_.testSetMedia(MediaState{});
        island_.testReset();
    }});


    section("island-scenarios");
    // Сценарии вокруг острова: исходник с полки удалили, музыка без обложки и закрытый плеер, поток уведомлений, уведомление во
    // время перетаскивания, перечитывание настроек и смена темы, перезапуск Проводника, пробуждение, смена мониторов, второй
    // монитор, размер. Система не трогается: события — те же сообщения, что шлёт Windows, окну оболочки
    auto scenarioSong = [](const wchar_t* title) {
        MediaState m;
        m.has = m.playing = m.canPrevious = m.canNext = m.canSeek = true;
        m.title = title;
        m.artist = L"Исполнитель";
        m.position = 30;
        m.duration = 200;
        m.positionAt = GetTickCount64();
        m.artworkSerial = 7;
        return m;
    };
    auto scenarioNotice = [](int i, const wchar_t* aumid) {
        Notice n;
        n.id = 500 + i;
        n.aumid = aumid;
        n.app = aumid;
        n.title = L"Сообщение " + std::to_wstring(i);
        n.body = L"Текст уведомления";
        return n;
    };
    // Уведомления выключили и включили в настройках — служба снова сверяет список (раньше поток выходил сразу после запуска)
    auto noticesWereAlive = std::make_shared<bool>(false);
    S.push_back({200, [=]() mutable {
        cfg_.islandForTest() = IslandTheme{};
        syncIslandServices();
    }});
    S.push_back({1200, [=]() mutable {
        *noticesWereAlive = notices_.alive();
        cfg_.islandForTest().notifications = false;
        syncIslandServices();
        cfg_.islandForTest().notifications = true;
        syncIslandServices();
    }});
    S.push_back({1500, [=]() mutable {
        if (*noticesWereAlive) check(notices_.alive(), "notifications off and on again in Settings — the island still reads them");
        else TLOG("SKIP notifications restart: no access to notifications on this PC");
    }});
    // Фото отправителя: адрес из тоста → файл → круг на баннере со значком программы в углу
    S.push_back({100, [=]() mutable {
        const ToastImage tg = toastImage("<toast launch=\"a\"><visual><binding template=\"ToastGeneric\"><text>A</text><image placement=\"appLogoOverride\" "
                                         "hint-crop=\"circle\" src=\"file:///C:/Users/Some%20One/AppData/Roaming/Telegram%20Desktop/tdata/temp/u.png\"/>"
                                         "</binding></visual></toast>");
        check(tg.round && toastImagePath(tg.src, L"TelegramDesktop") == L"C:\\Users\\Some One\\AppData\\Roaming\\Telegram Desktop\\tdata\\temp\\u.png",
              "sender photo: a Telegram-style toast gives a file path and a circle");
        const ToastImage attached = toastImage("<toast><visual><binding template=\"ToastGeneric\"><image src=\"file:///C:/a.png\"/>"
                                               "<image placement=\"hero\" src=\"file:///C:/b.png\"/></binding></visual></toast>");
        check(attached.src.empty(), "an attached picture or a hero image is not a sender photo");
        const ToastImage legacy = toastImage("<toast><visual><binding template=\"ToastImageAndText02\"><image id=\"1\" src=\"C:\\pic.png\"/></binding></visual></toast>");
        check(legacy.src == L"C:\\pic.png" && !legacy.round, "an old toast template: its picture is the photo");
        wchar_t local[MAX_PATH] = L"";
        GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
        check(toastImagePath(L"ms-appdata:///local/a%20b.png", L"Pkg_x!App") == std::wstring(local) + L"\\Packages\\Pkg_x\\LocalState\\a b.png" &&
                  toastImagePath(L"https://example.com/a.png", L"Pkg_x!App").empty() && toastImagePath(L"ms-appdata:///local/../x.png", L"Pkg_x!App").empty(),
              "packaged app data maps to its folder; web addresses and «..» do not");
        Notice n = scenarioNotice(40, L"TelegramDesktop");
        wchar_t win[MAX_PATH] = L"C:\\Windows";
        GetWindowsDirectoryW(win, MAX_PATH);
        if (!noticePhotoFromFile(std::wstring(win) + L"\\Web\\Wallpaper\\Windows\\img0.jpg", true, n)) {
            TLOG("SKIP sender photo banner: no Windows wallpaper img0.jpg on this PC");
            return;
        }
        check(n.photoSide > 0 && n.photo.size() == (size_t)n.photoSide * n.photoSide * 4, "a picture file becomes a square photo");
        cfg_.islandForTest() = IslandTheme{};
        island_.testReset();
        island_.testNotice(n);
    }});
    S.push_back({900, [=]() mutable {
        if (island_.testBannerCount() == 0) return; // фото не загрузилось — сказано выше
        check(island_.view() == Island::View::Banner && island_.testPhotos() >= 1, "a banner with a sender photo draws the photo");
        islandShoot(L"island-banner-photo.png");
    }});
    S.push_back({200, [=]() mutable {
        cfg_.islandForTest() = IslandTheme{};
        island_.testSetMedia(MediaState{});
        island_.testReset();
        island_.configChanged();
        const std::wstring temp = dir + L"island-temp.txt";
        writeFileUtf8(temp, "temp");
        island_.testShelfAdd({temp, opts_.configDir + L"\\theme.json"});
        DeleteFileW(temp.c_str());
        island_.testOpen(Island::View::Expanded, Island::Page::Shelf);
    }});
    S.push_back({900, [=]() mutable {
        check(island_.testShelfMissing() == 1 && island_.testShelfCount() == 2, "a deleted source stays on the shelf as a dimmed tile with «!»");
        island_.testReset();
        island_.testSetMedia(scenarioSong(L"Очень длинное название песни, которое не помещается в остров целиком и бежит строкой"));
        island_.testOpen(Island::View::Expanded, Island::Page::Media);
    }});
    S.push_back({900, [=]() mutable {
        check(island_.view() == Island::View::Expanded && island_.page() == Island::Page::Media, "music without artwork and with a long title opens fine");
        island_.testSetMedia(MediaState{}); // плеер закрыли посреди песни
        island_.testOpen(Island::View::Compact);
    }});
    S.push_back({1000, [=]() mutable {
        check(island_.view() == Island::View::Idle, "player closed mid-track — the music goes away, the notch stays empty");
        island_.testReset();
        for (int i = 0; i < 15; ++i) island_.testNotice(scenarioNotice(i, (L"App" + std::to_wstring(i)).c_str()));
    }});
    S.push_back({500, [=]() mutable {
        check(island_.view() == Island::View::Banner && island_.testBannerCount() <= 12, "a flood of 15 apps: banners queue, at most 12 wait (" +
                                                                                          std::to_string(island_.testBannerCount()) + ")");
        island_.testReset();
        for (int i = 0; i < 12; ++i) island_.testNotice(scenarioNotice(i, L"TelegramDesktop"));
    }});
    S.push_back({500, [=]() mutable {
        check(island_.testBannerCount() == 1 && island_.testFrontBannerCount() == 12, "12 messages from one app — one banner with a badge of 12");
        // Прежний баннер того же размера ещё уходил, а его сворачивание ждало — новый не должен сжаться до простой капсулы
        check(std::abs(island_.testHeight() - cfg_.theme().island.bannerHeight) <= 1,
              "a banner that arrives while the previous one leaves keeps the banner size (" + std::to_string((int)island_.testHeight()) + " pt high)");
        islandShoot(L"island-banner-badge.png");
    }});
    // Строки тоста → заголовок и текст: группа Telegram Desktop — «группа», «отправитель», «текст» (текст был не виден)
    S.push_back({100, [=]() mutable {
        Notice g, p, m;
        noticeLines({L"Group", L"Anna", L"See you at 8"}, g);
        noticeLines({L"Anna", L"See you at 8"}, p);
        noticeLines({L"Anna", L"line one\nline two"}, m);
        check(g.title == L"Group" && g.body == L"Anna: See you at 8", "a Telegram group message: title is the group, text is \"Sender: message\"");
        check(p.title == L"Anna" && p.body == L"See you at 8", "a private message: title is the sender, text is the message");
        check(noticeOneLine(m.body) == L"line one line two", "a multi-line message reads on one banner line");
    }});
    // Игра во весь экран (окно без рамки): строка меню уехала — уведомление всё равно баннером поверх, как у iPhone, и остров
    // над ней; новая песня во время игры не копится до её конца
    S.push_back({300, [=]() mutable {
        island_.testReset();
        island_.testSetFullscreen(true, false);
        island_.testNotice(scenarioNotice(1, L"Discord"));
    }});
    S.push_back({600, [=]() mutable {
        check(island_.view() == Island::View::Banner && island_.isOpen(), "a borderless fullscreen game: the notification still shows as a banner on top");
        check(island_.testOnTop(), "…and the island is above everything there");
        island_.testReset();
        island_.testSetMedia(scenarioSong(L"Песня во время игры"));
        island_.testSetMedia(scenarioSong(L"Следующая песня во время игры"));
        check(island_.testBannerCount() == 0, "a song change during a game does not pile up a banner for later (" + std::to_string(island_.testBannerCount()) + ")");
        island_.testSetMedia(MediaState{});
        island_.testReset();
        // Монопольный режим D3D: показать нельзя — откладывается
        island_.testSetFullscreen(true, true);
        island_.testNotice(scenarioNotice(1, L"Discord"));
        island_.testNotice(scenarioNotice(2, L"Discord"));
        island_.testNotice(scenarioNotice(3, L"Telegram"));
        for (int i = 0; i < 5; ++i) island_.testNotice(scenarioNotice(10 + i, (L"App" + std::to_wstring(i)).c_str()));
        island_.testNotice(scenarioNotice(20, L"Steam"));
    }});
    S.push_back({500, [=]() mutable {
        check(island_.testBannerCount() == 0 && island_.testMissed() == 9 && island_.view() != Island::View::Banner,
              "an exclusive fullscreen game: notifications wait, nothing is drawn over it (" + std::to_string(island_.testMissed()) + " waiting)");
        island_.testRemoveNotice(503); // Telegram прочитали в самой программе
        island_.testRemoveNotice(520); // Steam убрали в Центре уведомлений
        island_.testSetFullscreen(false, false); // вышли из игры
    }});
    S.push_back({500, [=]() mutable {
        const int most = (int)cfg_.motion().island.missedBanners;
        check(island_.testBannerCount() == most, "after the game: at most " + std::to_string(most) + " banners, one per app (" +
                                                     std::to_string(island_.testBannerCount()) + ")");
        island_.testReset();
        // Отложенное, которое всё прочитали за время игры, — после неё ни одного баннера
        island_.testSetFullscreen(true, true);
        island_.testNotice(scenarioNotice(1, L"Discord"));
        island_.testNotice(scenarioNotice(2, L"Discord"));
        island_.testRemoveNotice(501);
        island_.testRemoveNotice(502);
        island_.testSetFullscreen(false, false);
    }});
    S.push_back({500, [=]() mutable {
        check(island_.testBannerCount() == 0 && island_.testMissed() == 0, "notifications read during the game are not shown again after it");
        island_.testReset();
        // Две из одной программы — один баннер со счётчиком
        island_.testSetFullscreen(true, true);
        island_.testNotice(scenarioNotice(1, L"Discord"));
        island_.testNotice(scenarioNotice(2, L"Discord"));
        island_.testSetFullscreen(false, false);
    }});
    S.push_back({500, [=]() mutable {
        check(island_.testBannerCount() == 1 && island_.testFrontBannerCount() == 2, "two missed Discord messages — one banner with a badge of 2");
    }});
    S.push_back({300, [=]() mutable {
        island_.testReset();
        island_.testOpen(Island::View::Drop);
        island_.testNotice(scenarioNotice(1, L"TelegramDesktop"));
    }});
    S.push_back({500, [=]() mutable {
        check(island_.view() == Island::View::Drop && island_.testBannerCount() == 1, "a notification while files are dragged waits");
        island_.testOpen(Island::View::Compact); // файлы бросили
    }});
    S.push_back({900, [=]() mutable {
        check(island_.view() == Island::View::Banner, "…and shows once the drop is over");
        island_.testReset();
        reloadConfig(); // как правка в «Системных настройках»: строка меню встаёт заново
    }});
    S.push_back({400, [=]() mutable {
        check(island_.isOpen() && island_.testOnTop(), "after a settings reload the island stays above the menu bar");
        SendMessageW(wnd_, WM_SETTINGCHANGE, 0, (LPARAM)L"ImmersiveColorSet"); // смена темы
    }});
    S.push_back({400, [=]() mutable {
        check(island_.isOpen() && island_.testOnTop(), "after a theme change the island stays above the menu bar");
        if (taskbarCreatedMsg_) SendMessageW(wnd_, taskbarCreatedMsg_, 0, 0); // Проводник перезапустился
    }});
    S.push_back({500, [=]() mutable {
        check(island_.isOpen() && island_.testOnTop(), "after Explorer restarts the island is still on top");
        SendMessageW(wnd_, WM_POWERBROADCAST, PBT_APMRESUMEAUTOMATIC, 0); // пробуждение после сна
    }});
    S.push_back({400, [=]() mutable {
        check(island_.isOpen() && island_.testOnTop(), "after waking up from sleep the island is on top");
        SendMessageW(wnd_, WM_DISPLAYCHANGE, 32, MAKELPARAM(GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN))); // мониторы
    }});
    S.push_back({1600, [=]() mutable {
        check(island_.isOpen() && island_.view() != Island::View::None && island_.testOnTop(), "after a display change the island is back on top");
        // Второй монитор: «тот, где курсор» — остров на мониторе курсора
        if (monitors_.size() > 1) {
            HMONITOR other = nullptr;
            for (const MonitorInfo& m : monitors_)
                if (!m.primary) other = m.handle;
            island_.cursorMonitor = [other] { return other; };
            cfg_.islandForTest().monitor = "cursor";
            cfg_.islandForTest().enabled = false;
            island_.configChanged();
        }
    }});
    S.push_back({700, [=]() mutable {
        if (monitors_.size() < 2) return;
        cfg_.islandForTest().enabled = true;
        island_.configChanged();
    }});
    S.push_back({900, [=]() mutable {
        if (monitors_.size() < 2) return;
        const RECT r = island_.contentRect();
        const POINT c{(r.left + r.right) / 2, r.top + 4};
        bool onOther = false;
        for (const MonitorInfo& m : monitors_)
            if (!m.primary && PtInRect(&m.rect, c)) onOther = true;
        check(onOther, "«the monitor with the pointer»: the island moves to the second monitor");
        islandShoot(L"island-monitor2.png");
        island_.cursorMonitor = [] {
            POINT p{};
            GetCursorPos(&p);
            return MonitorFromPoint(p, MONITOR_DEFAULTTOPRIMARY);
        };
        cfg_.islandForTest() = IslandTheme{};
        cfg_.islandForTest().enabled = false;
        island_.configChanged();
    }});
    S.push_back({700, [=]() mutable {
        cfg_.islandForTest().enabled = true;
        cfg_.islandForTest().size = "large";
        island_.configChanged();
    }});
    S.push_back({900, [=]() mutable {
        const auto& th = cfg_.theme().island;
        check(island_.isOpen() && std::abs(island_.testWidth() - th.idleWidth * 1.12f) <= 2, "size «Large» scales the notch (" +
                                                                                           std::to_string(island_.testWidth()) + ")");
        RECT r = island_.contentRect();
        const MonitorInfo* primary = nullptr;
        for (const MonitorInfo& m : monitors_)
            if (m.primary) primary = &m;
        check(primary && PtInRect(&primary->rect, POINT{(r.left + r.right) / 2, r.top + 4}), "back on the main monitor");
        cfg_.islandForTest() = IslandTheme{};
        island_.configChanged();
    }});
    S.push_back({600, [=]() mutable {
        check(island_.isOpen() && island_.testOnTop(), "after all scenarios the island answers and is on top");
        island_.testSetMedia(MediaState{});
        island_.testReset();
    }});

    section("island-capture");
    // Снимок экрана «вживую» [≈ Kadr] (src/app/CaptureActions.cpp, ui/CaptureOverlay, ui/MarkupDoc, ui/IslandLive.cpp): Print
    // Screen — замёрзший экран без острова, плашка в острове над ним; щелчок — окно (или монитор), протяжка — область; разметка
    // поверх выделенного, клавиши инструментов, отмена; окошко цвета; Esc по шагам; «Копировать», «Сохранить», «Закрепить»;
    // цензура и «Текст» — на своей картинке с текстом; запись области; Win+Shift+4, прошлая область; лупа и C. Мышь и клавиши —
    // «как от человека» (CaptureOverlay::testDrag/testKey), буфер обмена пользователя не трогается (copiedForTest_), файлы — в
    // папке самопроверки
    auto pointAt = [this](float fx, float fy) {
        const RECT r = island_.contentRect();
        const MonitorInfo* m = nullptr;
        for (const MonitorInfo& x : monitors_)
            if (PtInRect(&x.rect, POINT{(r.left + r.right) / 2, r.top + 2})) m = &x;
        if (!m) m = &monitors_.front();
        return POINT{m->rect.left + (LONG)((m->rect.right - m->rect.left) * fx), m->rect.top + (LONG)((m->rect.bottom - m->rect.top) * fy)};
    };
    auto fileSize = [this](const std::wstring& path, UINT& w, UINT& h) {
        w = h = 0;
        ComPtr<IWICBitmapDecoder> dec;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (SUCCEEDED(dev_.wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
            SUCCEEDED(dec->GetFrame(0, &frame)))
            frame->GetSize(&w, &h);
        return w > 0;
    };
    using Tool = MarkupDoc::Tool;
    auto notch = std::make_shared<RECT>(); // вырез до снимка (экран)
    S.push_back({200, [=]() mutable {
        cancelCapture();
        cfg_.islandForTest() = IslandTheme{};
        cfg_.islandForTest().idle = "always"; // вырез на месте — на замёрзшем кадре его быть не должно
        island_.testSetMedia(MediaState{});
        island_.testReset();
        island_.configChanged();
        // Отпустили Shift — остров проверяет раскладку (WM_APP_KEYBOARD). Не отметит, что разобрал, — страховка хука через
        // 1,5 с сочтёт интерфейс зависшим и отдаст Win+Shift+S «Ножницам» (так было у пользователя)
        InputHooks::get().setIslandKeys(true);
        InputHooks::get().testKey(WM_KEYUP, VK_LSHIFT);
    }});
    S.push_back({1800, [=]() mutable {
        check(!InputHooks::get().testStalled(), "after Shift is released the hook still takes the screenshot keys (no false stall)");
        syncIslandServices();
    }});
    S.push_back({300, [=]() mutable {
        check(island_.isOpen() && island_.view() == Island::View::Idle, "before the shot the notch is on screen");
        // Запись экрана по кадрам — шагом раньше снимка (start держит поток ~50 мс): верх выреза посередине
        const RECT r = island_.contentRect();
        *notch = r;
        const LONG cx = (r.left + r.right) / 2;
        const HMONITOR mon = MonitorFromPoint(POINT{cx, r.top + 2}, MONITOR_DEFAULTTOPRIMARY);
        g_testProbe.start(mon, RECT{cx - 80, r.top, cx + 80, r.top + 40}, 1);
    }});
    S.push_back({300, [=]() mutable {
        captureSavedForTest_.clear();
        captureKey(0, 0); // Print Screen
    }});
    S.push_back({1300, [=]() mutable {
        g_testProbe.stop();
        // [M видео пользователя 02.11] Замёрзший экран встаёт под остров одной командой: ни в одном кадре после его появления
        // вырез не пропадает (на замёрзшем кадре острова нет — пропавший вырез «мигал цветом» обоев). Мерка — чёрная полоса над
        // кнопками: у выреза и у плашки она одна (в середине плашки — стеклянные кнопки, они не чёрные)
        const double shown = captureOverlay_.testShownQpc() ? g_testProbe.msAtQpc(captureOverlay_.testShownQpc()) : 1e9;
        const RECT r = *notch;
        const LONG cx = (r.left + r.right) / 2;
        const LONG cy = r.top + (LONG)std::lround((cfg_.theme().island.capsuleGap + 3) * island_.scale());
        int after = 0, lit = 0;
        std::string first;
        for (const auto& f : g_testProbe.frames()) {
            if (f.ms < shown) continue;
            ++after;
            bool black = true;
            uint32_t seen = 0;
            for (int dx = -30; dx <= 30; dx += 10) {
                const uint32_t c = g_testProbe.colorAt(f, POINT{cx + dx, cy});
                const bool b = ((c >> 16) & 255) < 24 && ((c >> 8) & 255) < 24 && (c & 255) < 24;
                if (!b) seen = c;
                black = black && b;
            }
            if (!black && first.empty()) {
                char buf[64];
                snprintf(buf, sizeof(buf), ", first at %.0f ms: %06X", f.ms - shown, seen & 0xFFFFFF);
                first = buf;
            }
            lit += black ? 0 : 1;
        }
        check(after > 0 && lit == 0, "opening: the notch stays black in every frame (" + std::to_string(lit) + " of " + std::to_string(after) + " frames without it" + first + ")");
        check(captureState_ == CaptureState::Live && captureOverlay_.live() && captureOverlay_.testShown(), "Print Screen freezes the screen — live");
        check(island_.view() == Island::View::Capture && island_.testLivePopover() == false, "the island turns into the live toolbar");
        bool above = false; // окно ввода острова — выше замёрзшего экрана
        if (HWND hit = island_.inputWindow(); hit && !captureOverlay_.windows().empty())
            for (HWND w = GetWindow(hit, GW_HWNDNEXT); w && !above; w = GetWindow(w, GW_HWNDNEXT)) above = w == captureOverlay_.windows().front();
        check(above, "the toolbar is above the frozen screen");
        int black = 0, total = 0;
        for (int x = -60; x <= 60; x += 6) {
            uint8_t px[4];
            if (!captureOverlay_.testPixel(POINT{(r.left + r.right) / 2 + x, r.top + 5}, px)) continue;
            ++total;
            black += px[0] < 3 && px[1] < 3 && px[2] < 3;
        }
        check(total > 0 && black < total, "the island is not on the frozen picture (" + std::to_string(black) + " of " + std::to_string(total) + " black)");
        check(!captureOverlay_.hasSelection(), "at first nothing is selected (the window under the pointer is only highlighted)");
        check(captureOverlay_.doc().tool() == Tool::Select, "every shot starts with the Select tool");
        islandShoot(L"island-capture.png");
        // [≈ Kadr] щелчок — окно под курсором (по рабочему столу — монитор)
        captureOverlay_.testClick(pointAt(0.5f, 0.6f));
        check(captureOverlay_.hasSelection(), "a click selects the window under the pointer (or the monitor)");
        // Протяжка — область с ручками
        const POINT a = pointAt(0.25f, 0.25f), b = pointAt(0.55f, 0.50f);
        captureOverlay_.testDrag(a, b);
        const RECT s = captureOverlay_.selectionRect();
        check(s.left == a.x && s.top == a.y && s.right == b.x && s.bottom == b.y, "dragging selects an area");
        check(captureOverlay_.testCursor(b) == IDC_SIZENWSE && captureOverlay_.testCursor(pointAt(0.40f, 0.25f)) == IDC_SIZENS &&
                  captureOverlay_.testCursor(pointAt(0.40f, 0.37f)) == IDC_SIZEALL && captureOverlay_.testCursor(pointAt(0.8f, 0.8f)) == IDC_CROSS,
              "cursor with Select: corner, edge, inside (move), outside");
    }});
    S.push_back({300, [=]() mutable {
        // Инструменты — клавишами [≈ Kadr]; рисуют только в выделенном
        const POINT a = pointAt(0.25f, 0.25f);
        auto in = [&](float fx, float fy) { return pointAt(0.25f + 0.30f * fx, 0.25f + 0.25f * fy); };
        captureOverlay_.testKey('A', false, false);
        check(captureOverlay_.doc().tool() == Tool::Arrow && island_.testLiveState().tool == (int)Tool::Arrow, "A — the arrow, the toolbar shows it");
        captureOverlay_.testDrag(in(0.2f, 0.8f), in(0.45f, 0.3f));
        captureOverlay_.testKey('R', false, false);
        captureOverlay_.testDrag(in(0.55f, 0.2f), in(0.9f, 0.6f));
        check(captureOverlay_.doc().shapeCount() == 2, "an arrow and a frame are drawn (" + std::to_string(captureOverlay_.doc().shapeCount()) + ")");
        captureOverlay_.testKey('4', false, false); // зелёный — и у выбранной рамки
        const Color g = Island::kLivePalette[3], c = captureOverlay_.doc().color();
        check(std::abs(c.r - g.r) + std::abs(c.g - g.g) + std::abs(c.b - g.b) < 0.01f && island_.testLiveState().color == 3, "4 — green");
        captureOverlay_.testKey('Z', true, false);
        check(captureOverlay_.doc().shapeCount() == 1 || captureOverlay_.doc().shapeCount() == 2, "Ctrl+Z undoes");
        captureOverlay_.testKey('Z', true, true);
        captureOverlay_.testKey('Z', true, true);
        check(captureOverlay_.doc().shapeCount() == 2 && island_.testLiveState().canUndo, "Ctrl+Shift+Z redoes");
        // Мимо выделения инструмент рисования молчит [≈ Kadr]: ни фигуры, ни нового выделения
        const RECT before = captureOverlay_.selectionRect();
        captureOverlay_.testDrag(pointAt(0.70f, 0.70f), pointAt(0.80f, 0.80f));
        const RECT after = captureOverlay_.selectionRect();
        check(captureOverlay_.doc().shapeCount() == 2 && EqualRect(&before, &after), "outside the area a drawing tool does nothing");
        // Текст: щелчок, набор, Return — готово
        captureOverlay_.testKey('T', false, false);
        captureOverlay_.testClick(in(0.1f, 0.15f));
        check(captureOverlay_.doc().editingText(), "the Text tool starts typing where clicked");
        captureOverlay_.testChar(L'H');
        captureOverlay_.testChar(L'i');
        captureOverlay_.testKey(VK_RETURN, false, false);
        check(!captureOverlay_.doc().editingText() && captureOverlay_.doc().shapeCount() == 3 && captureState_ == CaptureState::Live,
              "Return finishes the text (and does not copy yet)");
        (void)a;
        // Окошко цвета и толщины — из колодца; Esc закрывает сначала его
        island_.testLiveClick(Island::kLiveWell);
        check(island_.testLivePopover(), "the colour popover opens from its button");
    }});
    S.push_back({700, [=]() mutable {
        islandShoot(L"island-capture-popover.png");
    }});
    S.push_back({300, [=]() mutable {
        captureOverlay_.testKey(VK_ESCAPE, false, false);
        check(!island_.testLivePopover() && captureState_ == CaptureState::Live, "Esc closes the popover first");
        // Картинка — выделенное с разметкой: зелёная рамка на месте
        std::vector<uint8_t> px;
        UINT w = 0, h = 0;
        const RECT s = captureOverlay_.selectionRect();
        const bool ok = captureOverlay_.exportSelection(px, w, h);
        int green = 0;
        for (size_t i = 0; ok && i + 3 < px.size(); i += 4) green += px[i + 1] > 170 && px[i + 2] < 110 && px[i] < 140;
        check(ok && w == (UINT)(s.right - s.left) && h == (UINT)(s.bottom - s.top) && green > 50,
              "the picture is the area with the markup (" + std::to_string(w) + "x" + std::to_string(h) + ", " + std::to_string(green) + " green points)");
        // Esc по шагам [≈ Kadr]: выбранная фигура (надпись после набора — выбрана), инструмент → «Выбор», потом закрыть
        check(captureOverlay_.doc().hasSelection(), "the finished text stays selected");
        captureOverlay_.testKey(VK_ESCAPE, false, false);
        check(captureState_ == CaptureState::Live && !captureOverlay_.doc().hasSelection() && captureOverlay_.doc().tool() == Tool::Text,
              "Esc: first deselects the shape");
        captureOverlay_.testKey(VK_ESCAPE, false, false);
        check(captureState_ == CaptureState::Live && captureOverlay_.doc().tool() == Tool::Select, "Esc: back to the Select tool");
        captureOverlay_.testKey(VK_ESCAPE, false, false);
        check(captureState_ == CaptureState::Idle && !captureOverlay_.isOpen() && island_.view() != Island::View::Capture, "then Esc closes the shot");
        captureKey(0, 0);
    }});
    S.push_back({1300, [=]() mutable {
        // «Копировать» (Return): закрыть и «Скопировано» [пользователь 04.11]
        captureOverlay_.testClick(pointAt(0.5f, 0.6f));
        captureOverlay_.testKey(VK_RETURN, false, false);
        check(captureState_ == CaptureState::Idle && !captureOverlay_.isOpen(), "Return copies and closes");
    }});
    S.push_back({500, [=]() mutable {
        check(island_.view() == Island::View::Hud, "the island says «Copied»");
        islandShoot(L"island-capture-copied.png");
        captureKey(0, 0);
    }});
    S.push_back({1300, [=]() mutable {
        // «Сохранить» (Ctrl+S): файл с размером области
        captureSavedForTest_.clear();
        captureOverlay_.testDrag(pointAt(0.30f, 0.30f), pointAt(0.50f, 0.45f));
        captureOverlay_.testKey('S', true, false);
        check(captureState_ == CaptureState::Idle && !captureSavedForTest_.empty(), "Ctrl+S saves and closes");
    }});
    S.push_back({1500, [=]() mutable {
        const POINT a = pointAt(0.30f, 0.30f), b = pointAt(0.50f, 0.45f);
        UINT w = 0, h = 0;
        const bool ok = fileSize(captureSavedForTest_, w, h);
        check(ok && w == (UINT)(b.x - a.x) && h == (UINT)(b.y - a.y), "the area is saved with its size (" + std::to_string(w) + "x" + std::to_string(h) + ")");
        captureKey(0, 0);
    }});
    S.push_back({1300, [=]() mutable {
        // «Закрепить» (Ctrl+D) [≈ Kadr «Поверх окон»]: снимок — окном поверх всех
        captureOverlay_.testDrag(pointAt(0.30f, 0.30f), pointAt(0.45f, 0.42f));
        const size_t before = std::count_if(pins_.begin(), pins_.end(), [](const auto& p) { return p->isOpen(); });
        captureOverlay_.testKey('D', true, false);
        const size_t now = std::count_if(pins_.begin(), pins_.end(), [](const auto& p) { return p->isOpen(); });
        check(captureState_ == CaptureState::Idle && now == before + 1, "Ctrl+D pins the shot above windows");
    }});
    S.push_back({600, [=]() mutable {
        for (auto& p : pins_) p->hide(false);
        // Своя картинка с текстом во весь монитор — цензура и «Текст» видят известное: почта, телефон, английская строка
        const MonitorInfo* m = nullptr;
        const RECT r = island_.contentRect();
        for (const MonitorInfo& x : monitors_)
            if (PtInRect(&x.rect, POINT{(r.left + r.right) / 2, r.top + 2})) m = &x;
        if (!m) m = &monitors_.front();
        const int W = m->rect.right - m->rect.left, H = m->rect.bottom - m->rect.top;
        BITMAPINFO bi{};
        bi.bmiHeader = {sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB};
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        FrozenScreen f;
        f.monitor = m->handle;
        f.rect = m->rect;
        f.width = (UINT)W;
        f.height = (UINT)H;
        if (bmp && bits) {
            HGDIOBJ old = SelectObject(dc, bmp);
            RECT all{0, 0, W, H};
            FillRect(dc, &all, (HBRUSH)GetStockObject(WHITE_BRUSH));
            HFONT font = CreateFontW(-30, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            HGDIOBJ oldFont = SelectObject(dc, font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(20, 20, 20));
            const wchar_t* lines[] = {L"Счёт отправлен на ivan.petrov@example.com", L"Телефон для связи +7 (912) 345-67-89",
                                      L"Download the quarterly report today"};
            for (int i = 0; i < 3; ++i) TextOutW(dc, W / 4 + 40, H / 3 + 50 + i * 90, lines[i], (int)wcslen(lines[i]));
            SelectObject(dc, oldFont);
            DeleteObject(font);
            GdiFlush();
            f.bgra.assign((uint8_t*)bits, (uint8_t*)bits + (size_t)W * H * 4);
            for (size_t i = 3; i < f.bgra.size(); i += 4) f.bgra[i] = 255;
            SelectObject(dc, old);
            DeleteObject(bmp);
        }
        DeleteDC(dc);
        std::vector<FrozenScreen> frames;
        frames.push_back(std::move(f));
        captureState_ = CaptureState::Freezing;
        captureHow_ = 0;
        openLive(frames);
        // Выделить блок текста (900 × 360)
        captureOverlay_.testDrag(POINT{m->rect.left + W / 4, m->rect.top + H / 3}, POINT{m->rect.left + W / 4 + 900, m->rect.top + H / 3 + 360});
        liveAction(Island::LiveAction::Censor, 1); // «Лёгкая»: распознать, почту и телефон — размыть
    }});
    S.push_back({2500, [=]() mutable {
        const int blurs = captureOverlay_.doc().testBlurShapes();
        check(blurs >= 2 && island_.testLiveState().censor == 1, "light censoring hides the e-mail and the phone (" + std::to_string(blurs) + " blurs)");
        copiedForTest_.clear();
        captureOverlay_.testKey('C', true, true); // Ctrl+Shift+C — «Текст»: распознать выделенное, в буфер, закрыть
        check(captureState_ == CaptureState::Idle, "Ctrl+Shift+C closes the shot");
    }});
    S.push_back({2500, [=]() mutable {
        // Размытое уже размыто — его не прочитать; английская строка — в тексте
        check(copiedForTest_.find(L"quarterly") != std::wstring::npos && copiedForTest_.find(L"example.com") == std::wstring::npos,
              "the text is copied without the hidden e-mail (" + std::to_string(copiedForTest_.size()) + " chars)");
        captureKey(0, 0);
    }});
    S.push_back({1300, [=]() mutable {
        // Запись области [≈ Kadr]: окошко «Запись области» → «Начать запись»; стоп — сочетанием
        recordSavedForTest_.clear();
        captureOverlay_.testDrag(pointAt(0.30f, 0.30f), pointAt(0.50f, 0.50f));
        island_.testLiveClick(Island::kLiveRecord);
        check(island_.testLivePopover(), "the record button opens «Record Area»");
        liveAction(Island::LiveAction::Record, 0);
        check(captureState_ == CaptureState::Recording && !captureOverlay_.isOpen(), "«Start Recording» records the area");
    }});
    S.push_back({2200, [=]() mutable {
        captureKey(0, 0); // любое сочетание снимка останавливает запись
    }});
    S.push_back({3000, [=]() mutable {
        check(!recordSavedForTest_.empty() && GetFileAttributesW(recordSavedForTest_.c_str()) != INVALID_FILE_ATTRIBUTES, "the area recording is saved");
        // Win+Shift+4 [⌘⇧4]: протянул и отпустил — снимок, без плашки
        island_.testReset();
        captureSavedForTest_.clear();
        captureKey(1, 0);
    }});
    S.push_back({1300, [=]() mutable {
        check(captureState_ == CaptureState::Choosing && captureOverlay_.mode() == CaptureOverlay::Mode::Area && island_.view() != Island::View::Capture,
              "Win+Shift+4 opens the area without a toolbar");
        // Пробел — окно и обратно [⌘⇧4 + Пробел]: остров так и остаётся без плашки
        captureKey(3, VK_SPACE);
        const bool window = captureOverlay_.mode() == CaptureOverlay::Mode::Window && island_.view() != Island::View::Capture;
        captureKey(3, VK_SPACE);
        check(window && captureOverlay_.mode() == CaptureOverlay::Mode::Area, "Space switches to a window and back, the island stays as it was");
        captureOverlay_.testDrag(pointAt(0.40f, 0.40f), pointAt(0.50f, 0.50f));
        check(captureState_ == CaptureState::Idle, "releasing takes the shot");
    }});
    S.push_back({1500, [=]() mutable {
        const POINT a = pointAt(0.40f, 0.40f), b = pointAt(0.50f, 0.50f);
        UINT w = 0, h = 0;
        check(fileSize(captureSavedForTest_, w, h) && w == (UINT)(b.x - a.x) && h == (UINT)(b.y - a.y), "the Win+Shift+4 shot is saved");
        // Ctrl+Shift+Print Screen [≈ Kadr] — та же область сразу
        captureSavedForTest_.clear();
        captureKey(5, 0);
    }});
    S.push_back({1800, [=]() mutable {
        const POINT a = pointAt(0.40f, 0.40f), b = pointAt(0.50f, 0.50f);
        UINT w = 0, h = 0;
        check(fileSize(captureSavedForTest_, w, h) && w == (UINT)(b.x - a.x) && h == (UINT)(b.y - a.y), "Ctrl+Shift+Print Screen takes the last area again");
        // Лупа у курсора и C — цвет точки в буфер
        island_.testReset();
        cfg_.islandForTest().captureLoupe = true;
        captureKey(0, 0);
    }});
    S.push_back({1300, [=]() mutable {
        copiedForTest_.clear();
        captureOverlay_.testMove(pointAt(0.6f, 0.6f));
        captureOverlay_.testKey('C', false, false);
        check(copiedForTest_.size() == 7 && copiedForTest_[0] == L'#', "with the loupe, C copies the colour (" + narrow(copiedForTest_) + ")");
        captureOverlay_.testKey(VK_ESCAPE, false, false);
        check(captureState_ == CaptureState::Idle, "Esc closes");
        cfg_.islandForTest() = IslandTheme{};
        island_.configChanged();
    }});

    section("island-downloads");
    // Слежение за «Загрузками» (DownloadWatcher) на своей временной папке — цепочки файлов, как их делают браузеры. Видео /
    // жалоба пользователя 02.11: «идут две загрузки, хотя я не знаю какие», «скачалось — а из острова не пропало»
    {
        auto dl = std::make_shared<DownloadWatcher>();
        const std::wstring ddir = std::filesystem::temp_directory_path().wstring() + L"TahoeShellDownloads-" + std::to_wstring(GetCurrentProcessId());
        auto put = [ddir](const std::wstring& name, size_t bytes) {
            std::ofstream(std::filesystem::path(ddir + L"\\" + name), std::ios::binary | std::ios::app) << std::string(bytes, 'x');
        };
        auto move = [ddir, dl](const std::wstring& from, const std::wstring& to) {
            MoveFileExW((ddir + L"\\" + from).c_str(), (ddir + L"\\" + to).c_str(), MOVEFILE_REPLACE_EXISTING);
            dl->testChange(FILE_ACTION_RENAMED_OLD_NAME, from);
            dl->testChange(FILE_ACTION_RENAMED_NEW_NAME, to);
        };
        auto find = [](const std::vector<DownloadItem>& v, auto pred) {
            for (const DownloadItem& d : v)
                if (pred(d)) return d;
            return DownloadItem{};
        };
        // Что вернуло слежение — в журнал (по проверке не понять, что не так)
        auto show = [=](const char* step, const std::vector<DownloadItem>& v) mutable {
            std::string s = std::string(step) + ":";
            for (const DownloadItem& d : v)
                s += " [" + narrow(d.name) + " " + std::to_string(d.bytes) + (d.done ? " done" : "") + (d.gone ? " gone" : "") + (d.changedAt ? "" : " idle") + "]";
            note(s);
        };
        S.push_back({100, [=]() mutable {
            std::filesystem::remove_all(ddir);
            std::filesystem::create_directories(ddir);
            put(L"old.zip.crdownload", 3000); // хвост загрузки, брошенной до запуска
            put(L"notes.tmp", 10);
            dl->testStart(ddir);
            check(dl->take().empty(), "downloads: leftovers from before the start are not shown");
            // Chrome: «Unconfirmed 123.crdownload» → «Kadr-Setup.exe.crdownload» → «Kadr-Setup.exe»
            put(L"Unconfirmed 123456.crdownload", 4000);
            put(L"notes.tmp", 10);
            dl->testRescan();
            const auto a = dl->take();
            show("chrome-1", a);
            const DownloadItem u = find(a, [](const DownloadItem& d) { return !d.done && !d.gone; });
            check(a.size() == 1 && u.name.empty() && u.bytes == 4000 && u.changedAt, "downloads: Chrome's «Unconfirmed» file is one download, name not known yet (.tmp ignored)");
            move(L"Unconfirmed 123456.crdownload", L"Kadr-Setup.exe.crdownload");
            put(L"Kadr-Setup.exe.crdownload", 2000);
            dl->testRescan();
            const auto b = dl->take();
            show("chrome-2", b);
            const DownloadItem n = find(b, [](const DownloadItem& d) { return !d.done && !d.gone; });
            check(b.size() == 1 && n.key == u.key && n.name == L"Kadr-Setup.exe" && n.bytes == 6000, "downloads: Chrome's rename keeps the same download and learns its name");
            move(L"Kadr-Setup.exe.crdownload", L"Kadr-Setup.exe");
            dl->testRescan();
            const auto c = dl->take();
            show("chrome-3", c);
            const DownloadItem f = find(c, [](const DownloadItem& d) { return d.done; });
            check(c.size() == 1 && f.key == u.key && f.done && f.name == L"Kadr-Setup.exe" && f.bytes == 6000, "downloads: Chrome's last rename finishes it");
            // Firefox / Zen: пустой «f.zip» заранее и «f.zip.part»; в конце .part заменяет пустой
            put(L"f.zip", 0);
            put(L"f.zip.part", 5000);
            dl->testRescan();
            const auto d1 = dl->take();
            show("firefox-1", d1);
            check(d1.size() == 1 && d1.front().name == L"f.zip" && !d1.front().done, "downloads: Firefox's .part is a download (its empty placeholder is not)");
            move(L"f.zip.part", L"f.zip");
            dl->testRescan();
            const auto d2 = dl->take();
            show("firefox-2", d2);
            check(d2.size() == 1 && d2.front().done && d2.front().bytes == 5000, "downloads: Firefox's rename over the placeholder finishes it");
            // Отмена: временный удалён, настоящего нет
            put(L"c.bin.crdownload", 700);
            dl->testRescan();
            dl->take();
            DeleteFileW((ddir + L"\\c.bin.crdownload").c_str());
            dl->testChange(FILE_ACTION_REMOVED, L"c.bin.crdownload");
            dl->testRescan();
            const auto e = dl->take();
            show("cancel", e);
            check(e.size() == 1 && e.front().gone && !e.front().done, "downloads: a cancelled download goes away (no banner)");
            // Хвост ожил — браузер продолжил загрузку
            put(L"old.zip.crdownload", 1000);
            dl->testRescan();
            const auto g = dl->take();
            check(g.size() == 1 && g.front().name == L"old.zip" && g.front().changedAt, "downloads: a leftover that grows again shows up");
        }});
        S.push_back({100, [=]() mutable {
            // Остров: замершая загрузка (не росла дольше downloadStale) — не на виду и уходит
            island_.testReset();
            DownloadItem d;
            d.key = L"stale";
            d.name = L"paused.iso";
            d.bytes = 1u << 20;
            d.changedAt = GetTickCount64() - (ULONGLONG)(cfg_.motion().island.downloadStale * 1000) - 1000;
            island_.testDownload(d);
            check(island_.testShownDownloads() == 0, "downloads: a download that stopped growing is not shown");
            island_.testReset();
            std::error_code ec;
            std::filesystem::remove_all(ddir, ec);
        }});
    }

    section("island-film");
    // Покадрово (снимок раз в ~35 мс): появление, раскрытие, сворачивание, «капля», баннер и его смахивание — для глаз
    // (docs/motion-spec.md → «Остров»). Проверка — что анимация вообще идёт и успокаивается
    auto islandFilm = [&](const std::string& name, int frames) {
        for (int i = 0; i < frames; ++i)
            S.push_back({35, [=]() mutable {
                wchar_t file[96];
                swprintf_s(file, L"film-%s-%02d.png", widen(name).c_str(), i);
                island_.requestSnapshot(dir + file, nullptr);
                requestFrame();
            }});
    };
    S.push_back({100, [=]() mutable {
        cfg_.islandForTest() = IslandTheme{};
        cfg_.islandForTest().idle = "events";
        island_.testSetMedia(MediaState{});
        island_.testReset();
    }});
    S.push_back({1200, [=]() mutable {
        MediaState m;
        m.has = m.playing = m.canPrevious = m.canNext = m.canSeek = true;
        m.title = L"Песня";
        m.artist = L"Исполнитель";
        m.duration = 200;
        m.artworkSerial = 1;
        island_.testSetMedia(m);
        island_.testSetWave(0.8f);
    }});
    islandFilm("appear", 16);
    S.push_back({500, [=]() mutable { const POINT c = island_.testPoint("center"); island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y); }});
    S.push_back({170, [] {}});
    islandFilm("open", 18);
    S.push_back({600, [=]() mutable { island_.testMouse(WM_MOUSELEAVE, -1, -1); }});
    S.push_back({290, [] {}});
    islandFilm("close", 16);
    S.push_back({600, [=]() mutable { island_.testTimer(300); }});
    islandFilm("split", 18);
    S.push_back({600, [=]() mutable {
        Notice n;
        n.id = 9;
        n.aumid = L"TelegramDesktop";
        n.app = L"Telegram";
        n.title = L"Анна";
        n.body = L"Созвон через 10 минут";
        island_.testNotice(n);
    }});
    islandFilm("banner", 18);
    S.push_back({600, [=]() mutable {
        const POINT c = island_.testPoint("center");
        island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y);
        island_.testMouse(WM_LBUTTONDOWN, (float)c.x, (float)c.y);
        island_.testMouse(WM_MOUSEMOVE, (float)c.x + 90, (float)c.y);
        island_.testMouse(WM_LBUTTONUP, (float)c.x + 90, (float)c.y);
        island_.testMouse(WM_MOUSELEAVE, -1, -1);
    }});
    islandFilm("swipe", 16);
    // Смена раскладки на месте: прежняя подпись тает, новая проявляется, капсула едет к своей ширине
    S.push_back({900, [=]() mutable { island_.showHud(Island::Hud::Layout, 0, false, L"Русский"); }});
    S.push_back({500, [=]() mutable { island_.showHud(Island::Hud::Layout, 0, false, L"English"); }});
    islandFilm("layout", 14);
    // Страницы вкладками: раскрыта музыка, на полке файлы — нажатие на значок полки в шапке (шапка не мигает, «таблетка» едет)
    S.push_back({1700, [=]() mutable {
        island_.testShelfAdd({opts_.configDir + L"\\theme.json", opts_.configDir + L"\\motion.json", opts_.configDir});
        const POINT c = island_.testPoint("center");
        island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y);
    }});
    S.push_back({900, [=]() mutable {
        const POINT p = island_.testPoint("tab@shelf");
        island_.testMouse(WM_MOUSEMOVE, (float)p.x, (float)p.y);
        island_.testMouse(WM_LBUTTONDOWN, (float)p.x, (float)p.y);
        island_.testMouse(WM_LBUTTONUP, (float)p.x, (float)p.y);
    }});
    islandFilm("tabs", 18);
    // «×» плитки: плитка уходит, соседние съезжают на её место
    S.push_back({600, [=]() mutable {
        const POINT p = island_.testPoint("tile0");
        island_.testMouse(WM_MOUSEMOVE, (float)p.x, (float)p.y);
        const POINT x = island_.testPoint("untile0");
        island_.testMouse(WM_MOUSEMOVE, (float)x.x, (float)x.y);
        island_.testMouse(WM_LBUTTONDOWN, (float)x.x, (float)x.y);
        island_.testMouse(WM_LBUTTONUP, (float)x.x, (float)x.y);
    }});
    islandFilm("untile", 14);
    S.push_back({200, [=]() mutable { island_.testMouse(WM_MOUSELEAVE, -1, -1); }});
    S.push_back({1200, [=]() mutable {
        check(island_.testResting(), "after all transitions the island comes to rest");
        cfg_.islandForTest() = IslandTheme{};
        island_.testSetMedia(MediaState{});
        island_.testReset();
        island_.configChanged();
    }});

    section("flicker-scan");
    // Вспышки по кадрам экрана (видео пользователя 02.11: остров на кадр пропадал при открытии снимка экрана). Вспышка — кадр,
    // который заметно отличается и от предыдущего, и от следующего, а те двое почти одинаковы; анимация так не выглядит — в
    // ней соседние кадры меняются в одну сторону. Сцены — открыть и закрыть окна оболочки; яркость — по клеткам сетки
    // 24 × 14 главного монитора (запись — каждая 8-я точка). Найденные кадры — flash-<сцена>-N.png (до, кадр, после)
    auto flashStart = [=]() mutable {
        if (bars_.empty()) return;
        const MonitorInfo& m = bars_.front()->monitor();
        g_testProbe.start(m.handle, m.rect, 8);
    };
    // focus — где проверяемое окно (экран): клетки только там. За окнами у пользователя бывает видео (превью в браузере) —
    // его кадры тоже «вспыхивают»
    auto flashScan = [=](const std::string& scene, RECT focus) mutable {
        g_testProbe.stop();
        const auto frames = g_testProbe.frames();
        constexpr int GX = 24, GY = 14;
        std::array<bool, GX * GY> inFocus{};
        if (!frames.empty() && !bars_.empty()) {
            const RECT& mon = bars_.front()->monitor().rect;
            const int fw = frames.front().w, fh = frames.front().h;
            InflateRect(&focus, 8, 8);
            for (int c = 0; c < GX * GY; ++c) {
                // Клетка c в точках экрана
                const LONG x0 = mon.left + (c % GX) * fw / GX * 8, x1 = mon.left + ((c % GX) + 1) * fw / GX * 8;
                const LONG y0 = mon.top + (c / GX) * fh / GY * 8, y1 = mon.top + ((c / GX) + 1) * fh / GY * 8;
                inFocus[c] = x1 > focus.left && x0 < focus.right && y1 > focus.top && y0 < focus.bottom;
            }
        }
        std::vector<std::array<float, GX * GY>> grid(frames.size());
        for (size_t i = 0; i < frames.size(); ++i) {
            const auto& f = frames[i];
            std::array<float, GX * GY> sum{};
            std::array<int, GX * GY> n{};
            for (int y = 0; y < f.h; ++y)
                for (int x = 0; x < f.w; ++x) {
                    const uint8_t* p = &f.bgra[((size_t)y * f.w + x) * 4];
                    const int c = std::min(GX - 1, x * GX / std::max(1, f.w)) + std::min(GY - 1, y * GY / std::max(1, f.h)) * GX;
                    sum[c] += (float)p[0] + p[1] + p[2];
                    ++n[c];
                }
            for (int c = 0; c < GX * GY; ++c) grid[i][c] = n[c] ? sum[c] / n[c] : 0;
        }
        int flashes = 0;
        std::string at;
        for (size_t i = 1; i + 1 < frames.size(); ++i) {
            int cells = 0, cell = -1;
            for (int c = 0; c < GX * GY; ++c) {
                if (!inFocus[c]) continue;
                const float a = std::abs(grid[i][c] - grid[i - 1][c]), b = std::abs(grid[i][c] - grid[i + 1][c]);
                const float e = std::abs(grid[i - 1][c] - grid[i + 1][c]);
                if (a > 30 && b > 30 && e < 0.25f * std::min(a, b)) {
                    ++cells;
                    if (cell < 0) cell = c;
                }
            }
            if (!cells) continue;
            ++flashes;
            if (at.size() < 200) at += " " + std::to_string((int)frames[i].ms) + "ms@" + std::to_string(cell % GX) + "," + std::to_string(cell / GX) + "x" + std::to_string(cells);
            if (flashes <= 3) {
                // До, кадр, после — рядом
                const auto& f = frames[i];
                std::vector<uint8_t> strip((size_t)f.w * 3 * f.h * 4);
                for (int k = 0; k < 3; ++k) {
                    const auto& g = frames[i - 1 + k];
                    if (g.w != f.w || g.h != f.h) continue;
                    for (int y = 0; y < f.h; ++y)
                        memcpy(&strip[((size_t)y * f.w * 3 + (size_t)k * f.w) * 4], &g.bgra[(size_t)y * f.w * 4], (size_t)f.w * 4);
                }
                for (size_t q = 3; q < strip.size(); q += 4) strip[q] = 255;
                writePngFile(dev_, strip, (UINT)f.w * 3, (UINT)f.h, dir + L"flash-" + widen(scene) + L"-" + std::to_wstring(flashes) + L".png");
            }
        }
        note("flicker-scan " + scene + ": " + std::to_string(frames.size()) + " frames" + (at.empty() ? "" : ", flashes at" + at));
        check(frames.size() > 10 && flashes == 0, "flicker-scan " + scene + ": no single-frame flashes (" + std::to_string(flashes) + ")");
    };
    // Остров: музыка в вырезе, раскрытие и обратно, уведомление, громкость
    S.push_back({100, [=]() mutable {
        cfg_.islandForTest() = IslandTheme{};
        cfg_.islandForTest().idle = "always";
        island_.testReset();
        island_.configChanged();
        island_.testSetMedia(islandSong(L"Песня один"));
        island_.testSetWave(0.6f);
    }});
    S.push_back({1200, [=]() mutable { flashStart(); }});
    S.push_back({300, [=]() mutable { const POINT c = island_.testPoint("center"); island_.testMouse(WM_MOUSEMOVE, (float)c.x, (float)c.y); }});
    S.push_back({1000, [=]() mutable { island_.testMouse(WM_MOUSELEAVE, -1, -1); }});
    S.push_back({900, [=]() mutable {
        Notice n;
        n.id = 31;
        n.aumid = L"TelegramDesktop";
        n.app = L"Telegram";
        n.title = L"Анна";
        n.body = L"Созвон через 10 минут";
        island_.testNotice(n);
    }});
    S.push_back({1000, [=]() mutable { island_.showHud(Island::Hud::Volume, 0.5f, false, L""); }});
    S.push_back({1300, [=]() mutable { flashScan("island", island_.contentRect()); }});
    // Снимок экрана: панель и отмена
    S.push_back({200, [=]() mutable { flashStart(); }});
    S.push_back({300, [=]() mutable { captureKey(0, 0); }});
    S.push_back({1200, [=]() mutable { captureKey(3, VK_ESCAPE); }});
    S.push_back({800, [=]() mutable { flashScan("screenshot", island_.contentRect()); }});
    // Пункт управления, Spotlight, меню строки меню, «Об этом компьютере» — где окно, запоминается, пока оно открыто
    auto where = std::make_shared<RECT>();
    S.push_back({200, [=]() mutable { flashStart(); }});
    S.push_back({300, [=]() mutable { if (!bars_.empty()) toggleControlCenter(bars_.front().get()); }});
    S.push_back({900, [=]() mutable {
        *where = cc_.contentRect();
        if (!bars_.empty() && cc_.isOpen()) toggleControlCenter(bars_.front().get());
    }});
    S.push_back({800, [=]() mutable { flashScan("control-center", *where); }});
    S.push_back({200, [=]() mutable { flashStart(); }});
    S.push_back({300, [=]() mutable { toggleSpotlight(); }});
    S.push_back({900, [=]() mutable {
        *where = spotlight_.contentRect();
        if (spotlight_.isOpen()) toggleSpotlight();
    }});
    S.push_back({800, [=]() mutable { flashScan("spotlight", *where); }});
    // Меню: сначала как после выбора пункта — открыто, пункт подсвечен, закрыто сразу (так мелькало прошлое меню)
    S.push_back({200, [=]() mutable { if (!bars_.empty()) menus_.openFromBar(bars_.front().get(), 0); }});
    S.push_back({500, [=]() mutable {
        menus_.testKey(VK_UP);
        menus_.closeAll(false);
    }});
    S.push_back({300, [=]() mutable { flashStart(); }});
    S.push_back({300, [=]() mutable { if (!bars_.empty()) menus_.openFromBar(bars_.front().get(), 0); }});
    S.push_back({700, [=]() mutable {
        if (auto* p = menus_.panelAt(0)) *where = p->contentRect();
        menus_.testKey(VK_ESCAPE);
    }});
    S.push_back({700, [=]() mutable { flashScan("menu", *where); }});
    S.push_back({200, [=]() mutable { flashStart(); }});
    S.push_back({300, [=]() mutable { runBuiltinAction("about-computer", nullptr, &tracker_); }});
    S.push_back({900, [=]() mutable {
        *where = about_.contentRect();
        about_.hide(true);
    }});
    S.push_back({800, [=]() mutable {
        flashScan("about", *where);
        cfg_.islandForTest() = IslandTheme{};
        island_.testSetMedia(MediaState{});
        island_.testReset();
        island_.configChanged();
    }});

    section("language");
    // Язык на лету (как после смены в Настройках): строка меню перечитывает настройки — часы сразу на другом языке
    S.push_back({300, [=]() mutable {
        lang::force(lang::en() ? "ru" : "en");
        reloadConfig();
    }});
    S.push_back({300, [=]() mutable {
        auto cyrillic = [](const std::wstring& s) {
            for (wchar_t ch : s)
                if (ch >= 0x400 && ch <= 0x4FF) return true;
            return false;
        };
        if (!bars_.empty()) {
            const std::wstring clock = bars_.front()->testClockText();
            if (!cfg_.theme().menuBar.dateFormat.empty()) // без даты в часах — только цифры
                check(lang::en() ? !cyrillic(clock) : cyrillic(clock), "language: the menu bar clock switches language without a restart");
            bars_.front()->requestSnapshot(dir + L"lang-switch-bar.png", nullptr);
        }
    }});
    S.push_back({400, [=]() mutable {
        lang::force(opts_.lang.empty() ? "ru" : narrow(opts_.lang));
        reloadConfig();
    }});
    section("steam-client");
    S.push_back({100, [=]() mutable {
        const std::wstring root = L"d:\\games\\steam", client = root + L"\\steam.exe";
        const auto helper = root + L"\\bin\\cef\\cef.win64\\SteamWebHelper.exe";
        AppIdentity ui{helper, L"Steam.Friends", 3001}, app{client, L"Valve.Steam", 1201};
        steam::normalizeWindow(ui);
        steam::normalizeWindow(app);
        check(ui.pid == 3001 && ui.exePath == client && ui.key() == app.key(),
              "Steam: WebHelper and the client share one identity while native window ownership stays intact");
        check(steam::clientForHelper(root + L"\\bin\\cef\\SteamWebHelper.exe") == client &&
              steam::clientForHelper(root + L"\\bin\\cef\\cef.win32\\SteamWebHelper.exe") == client &&
              steam::clientForHelper(root + L"\\steamapps\\common\\game\\SteamWebHelper.exe").empty() &&
              steam::clientForHelper(root + L"\\gameoverlayui.exe").empty(),
              "Steam: old and new CEF paths, not an overlay or another game's helper");
        PinnedEntry old;
        old.launch = old.exe = old.icon = helper;
        old.name = L"Steam Client WebHelper";
        old.aumid = L"steam.friends";
        old.args = L"--type=renderer";
        std::vector<PinnedEntry> entries{old};
        check(DockStore::normalizeSteam(entries) && entries[0].launch == client && entries[0].exe == client &&
              entries[0].icon.empty() && entries[0].args.empty() && entries[0].aumid.empty() && entries[0].name == L"Steam" &&
              !DockStore::normalizeSteam(entries), "Steam: pinned and recent entries are repaired once, without CEF arguments");
        auto pin = entries[0];
        pin.icon = L"D:\\Custom\\Steam.png";
        auto game = pin;
        game.args = L"-applaunch 123";
        auto url = pin;
        url.launch = L"steam://rungameid/123";
        entries = {old, game, pin, old, url};
        check(DockStore::normalizeSteam(entries) && entries.size() == 3 && entries[0].exe.empty() &&
              entries[0].args == game.args && entries[0].launch == client && entries[1].icon == pin.icon &&
              entries[2].launch == url.launch && entries[2].exe.empty() && !DockStore::normalizeSteam(entries),
              "Steam: keep the original icon and both types of game shortcut, remove only helper duplicates");
        HWND friends = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"Friends", WS_POPUP | WS_VISIBLE,
                                       -30000, -30000, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        HWND main = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"Steam", WS_POPUP | WS_VISIBLE,
                                    -30000, -30000, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        check(main && friends && steam::mainWindow({friends, main}) == main,
              "Steam: Dock prefers the main window to Friends");
        if (main) ShowWindow(main, SW_HIDE);
        check(main && friends && !steam::mainWindow({friends, main}), "Steam: when only Friends is visible ask the client to reopen");
        if (friends) DestroyWindow(friends);
        if (main) DestroyWindow(main);
    }});
    section("layout-indicator");
    auto layoutBox = std::make_shared<RECT>();
    S.push_back({150, [=]() mutable {
        check(inputlang::languageCode((HKL)(INT_PTR)0x0409) == L"EN" && inputlang::languageCode((HKL)(INT_PTR)0x0419) == L"RU",
              "keyboard layout: English and Russian labels are independent of the interface language");
        check(!inputlang::installed().empty(), "keyboard layout: Windows returned installed layouts");
        check(!inputlang::select({}, GetKeyboardLayout(0)), "keyboard layout: a stale target cannot change a layout");
        cfg_.setLayoutIndicatorForTest(true);
        for (auto& b : bars_) { b->applyConfig(); b->setKeyboardLayout(L"RU"); }
    }});
    S.push_back({350, [=]() mutable {
        auto* b = primaryBar();
        check(b && b->hasStatus(MenuBar::Status::Keyboard), "keyboard layout: the status item is visible");
        if (!b) return;
        *layoutBox = b->statusScreenRect(MenuBar::Status::Keyboard);
        RECT common{};
        const auto time = b->statusScreenRect(MenuBar::Status::Clock);
        const auto control = b->statusScreenRect(MenuBar::Status::ControlCenter);
        check(layoutBox->left > (b->monitor().rect.left + b->monitor().rect.right) / 2 &&
              !IsRectEmpty(layoutBox.get()) && !IntersectRect(&common, layoutBox.get(), &time) &&
              !IntersectRect(&common, layoutBox.get(), &control), "keyboard layout: right of center, clear of clock and controls");
        shoot(L"layout-ru", "b");
    }});
    S.push_back({250, [=]() mutable { for (auto& b : bars_) b->setKeyboardLayout(L"EN"); }});
    S.push_back({350, [=]() mutable {
        if (auto* b = primaryBar()) {
            const RECT en = b->statusScreenRect(MenuBar::Status::Keyboard);
            check(EqualRect(&en, layoutBox.get()), "keyboard layout: switching RU / EN does not move other status icons");
            showKeyboardLayouts(b);
        }
    }});
    S.push_back({400, [=]() mutable {
        check(menus_.tracking(), "keyboard layout: list opens");
        shoot(L"layout-menu", "bm");
    }});
    S.push_back({250, [=]() mutable {
        menus_.closeAll(false);
        cfg_.setLayoutIndicatorForTest(false);
        refreshKeyboardLayout(true);
        for (auto& b : bars_) b->applyConfig();
    }});
    S.push_back({350, [=]() mutable {
        check(primaryBar() && !primaryBar()->hasStatus(MenuBar::Status::Keyboard), "keyboard layout: toggle removes status item");
        cfg_.setLayoutIndicatorForTest(true);
        refreshKeyboardLayout(true);
        for (auto& b : bars_) b->applyConfig();
    }});

    section("mixed-monitors");
    auto epoch = std::make_shared<unsigned>(0);
    S.push_back({300, [=]() mutable {
        std::vector<MonitorInfo> m{
            {(HMONITOR)(INT_PTR)1, {0,0,1920,1080}, {0,29,1920,1000}, 96, 1, true, 240, L"center"},
            {(HMONITOR)(INT_PTR)2, {-2560,-180,0,1260}, {-2500,-138,0,1170}, 144, 1.5f, false, 60, L"left"},
            {(HMONITOR)(INT_PTR)3, {-960,-2160,2880,0}, {-960,-2102,2880,-144}, 192, 2, false, 120, L"above"},
            {(HMONITOR)(INT_PTR)4, {1920,-380,3000,1540}, {1920,-344,3000,1450}, 120, 1.25f, false, 75, L"portrait"}
        };
        measureDisplays(m);
        check(validDisplays(m) && !validDisplays({}), "monitors: reject empty snapshots");
        check(std::abs(m[2].relativeSize - 1) < 0.001f && std::abs(m[1].relativeSize - 960.0f / 1080) < 0.001f &&
              std::abs(m[3].relativeSize - 0.8f) < 0.001f, "monitors: Dock uses logical short sides at 100/125/150/200% DPI");
        auto other = m;
        other[1].work.top += 24;
        std::reverse(other.begin(), other.end());
        check(sameDisplays(m, other) && primaryDisplay(other).handle == m[0].handle, "monitors: enumeration order and work area are not mode changes");
        other[0].dpi = 144;
        check(!sameDisplays(m, other), "monitors: secondary DPI change alone triggers reconfiguration");
        other = m;
        other[1].refreshHz = 144;
        check(!sameDisplays(m, other), "monitors: refresh rate change is detected");
        other = m;
        other[1].primary = true;
        check(!validDisplays(other), "monitors: ignore transient dual-primary topology");
        other[0].primary = false;
        check(!sameDisplays(m, other) && primaryDisplay(other).device == L"left", "monitors: primary switched");
        other.pop_back();
        check(!sameDisplays(m, other), "monitors: detach detected");
        const RECT src{-2400,-80,-1200,780};
        const RECT normal = placementOnScreen(src, m[1].rect, m[1].work, false);
        const RECT tool = placementOnScreen(src, m[1].rect, m[1].work, true);
        check(normal.left == -2340 && normal.top == -38 && EqualRect(&tool, &src),
              "monitors: restore uses this display's own left/top reserves, tool windows stay in screen coordinates");
        bool fit = true;
        for (const auto& from : m) for (const auto& to : m) {
            const RECT r = fitToWorkArea(from.rect, to.work, to.scale / from.scale);
            RECT intersection{};
            fit &= IntersectRect(&intersection, &r, &to.work) && EqualRect(&intersection, &r);
        }
        check(fit, "monitors: recovered windows fit all 16 work-area and DPI combinations");
        check(dock_.testNarrowAxis(), "monitors: Dock fits at four widths, four DPI scales and three cursor positions");
        *epoch = displayEpoch_;
        for (int i = 0; i < 30; ++i) {
            SendMessageW(wnd_, WM_DISPLAYCHANGE, 32, 0);
            SendMessageW(wnd_, WM_APP_MONITOR_DPI, 0, 0);
        }
        check(displayEpoch_ == *epoch && !displayUpdating_, "monitors: burst does not tear down panels inside window callbacks");
        scheduleMonitorCheck(true);
    }});
    S.push_back({900, [=]() mutable {
        check(displayEpoch_ == *epoch + 1 && !displayUpdating_ && validDisplays(monitors_),
              "monitors: a burst and a forced rebuild produce just one replacement");
        check(primaryBar() && IsWindow(primaryBar()->window()) && dock_.monitorHandle() && !backdrops_.empty(),
              "monitors: menu bar, Dock and backdrops have live targets after rebuilding");
        shoot(L"after-rebuild", "db");
    }});
    section("backdrop-regions");
    S.push_back({300, [=]() mutable {
        Backdrop bg;
        if (!bg.startWallpaper(dev_, dockMonitor_.handle, RECT{0,0,128,128})) {
            check(false, "backdrop: temporary background available"); return;
        }
        std::array<unsigned, 65> counts{};
        for (size_t i = 0; i < counts.size(); ++i)
            bg.addRegion([&, i] { ++counts[i]; });
        bg.setRegionRect(64, {0,0,32,32});
        bg.update();
        check(counts[64] == 1 && counts[32] == 0 && counts[0] == 0 && bg.regionTexture(64),
              "backdrop: region 65 redraws without an aliased callback for 1 or 33");
        bg.setRegionRect(64, {});
        check(!bg.regionTexture(64) && !bg.regionSrv(64), "backdrop: hidden region releases texture and view");
        bg.removeRegion(32);
        int fresh = 0;
        const int slot = bg.addRegion([&] { ++fresh; bg.removeRegion(32); });
        bg.setRegionRect(slot, {8,8,24,24});
        bg.update();
        check(slot == 32 && fresh == 1 && counts[32] == 0 && !bg.regionTexture(slot),
              "backdrop: slots reused, old callbacks removed and self-removal safe");
    }});

    section("pin-memory");
    auto pinBufferTest = [this] {
        pinShot(std::vector<uint8_t>(1024 * 576 * 4, 255), 1024, 576);
    };
    S.push_back({100, [=]() mutable { pinBufferTest(); }});
    S.push_back({500, [=]() mutable {
        check(!pins_.empty() && pins_.back()->isOpen() && pins_.back()->testHasImage(), "pin: test image is ready");
        if (!pins_.empty()) pins_.back()->hide(true);
    }});
    S.push_back({1300, [=]() mutable {
        check(!pins_.empty() && !pins_.back()->testHasImage() && !pins_.back()->visualWindow(),
              "pin: closing releases pixels, bitmap and composition window after animation");
        pinBufferTest();
    }});
    S.push_back({500, [=]() mutable {
        check(!pins_.empty() && pins_.back()->testHasImage() && IsWindow(pins_.back()->visualWindow()),
              "pin: another image works on a reused slot");
        if (!pins_.empty()) pins_.back()->hide(false);
    }});
    S.push_back({250, [=]() mutable {
        check(!pins_.empty() && !pins_.back()->testHasImage(), "pin: immediate close also releases buffers");
    }});

    section("web-shelf");
    // Локальная картинка внутри ссылки на страницу, как при переносе из ленты. Без браузера и сети.
    auto webPhoto = [] {
        std::vector<uint8_t> bmp(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + 128 * 128 * 4);
        BITMAPFILEHEADER bf{0x4d42, (DWORD)bmp.size(), 0, 0, sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
        BITMAPINFOHEADER bi{sizeof(BITMAPINFOHEADER), 128, 128, 1, 32, BI_RGB, 128 * 128 * 4};
        memcpy(bmp.data(), &bf, sizeof(bf));
        memcpy(bmp.data() + sizeof(bf), &bi, sizeof(bi));
        for (unsigned y = 0; y < 128; ++y) for (unsigned x = 0; x < 128; ++x) {
            auto* pixel = bmp.data() + bf.bfOffBits + (128 * y + x) * 4;
            pixel[0] = (uint8_t)(60 + y);
            pixel[1] = (uint8_t)(45 + x);
            pixel[2] = (uint8_t)(220 - y);
            pixel[3] = 255;
        }
        DWORD n = 0;
        const DWORD mode = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
        CryptBinaryToStringA(bmp.data(), (DWORD)bmp.size(), mode, nullptr, &n);
        std::string encoded(n, 0);
        CryptBinaryToStringA(bmp.data(), (DWORD)bmp.size(), mode, encoded.data(), &n);
        encoded.resize(n);
        std::string html = "Version:1.0\r\n<html><!--StartFragment--><a href='https://www.pinterest.com/pin/0/'>"
                           "<img src=\"data:image/bmp;base64," + encoded + "\"></a><!--EndFragment--></html>";
        ComPtr<IDataObject> data;
        if (FAILED(SHCreateDataObject(nullptr, 0, nullptr, nullptr, IID_PPV_ARGS(&data)))) return data;
        FORMATETC fmt{(CLIPFORMAT)RegisterClipboardFormatW(L"HTML Format"), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM med{TYMED_HGLOBAL};
        med.hGlobal = GlobalAlloc(GMEM_MOVEABLE, html.size() + 1);
        if (!med.hGlobal) return ComPtr<IDataObject>{};
        memcpy(GlobalLock(med.hGlobal), html.c_str(), html.size() + 1);
        GlobalUnlock(med.hGlobal);
        if (FAILED(data->SetData(&fmt, &med, TRUE))) { GlobalFree(med.hGlobal); data.Reset(); }
        return data;
    };
    auto copyPath = std::make_shared<std::wstring>();
    S.push_back({200, [=]() mutable {
        cfg_.islandForTest() = IslandTheme{};
        cfg_.islandForTest().enabled = cfg_.islandForTest().shelf = cfg_.islandForTest().shelfPersist = true;
        island_.testSetMedia(MediaState{});
        island_.testReset();
        island_.configChanged();
        check(shelfimage::imageSource("<a href='https://www.pinterest.com/pin/0'><IMG src='https://i.pinimg.com/a.jpg?a=1&amp;b=2'></a>") ==
              L"https://i.pinimg.com/a.jpg?a=1&b=2", "web shelf: prefer the image, keep encoded query parameters");
        check(shelfimage::imageSource("<img src='file:///C:/local.jpg'>").empty() &&
              !shelfimage::publicUrl(L"https://127.0.0.1/1.png") && !shelfimage::publicUrl(L"https://u:p@host.com/"),
              "web shelf: reject file URLs, loopback and embedded credentials");
        check(island_.testShelfDrop(webPhoto().Get(), opts_.selfTestDir), "web shelf: OLE DragEnter/Over/Drop via island edge");
    }});
    S.push_back({1200, [=]() mutable {
        *copyPath = island_.testShelfLast();
        check(island_.testShelfCount() == 1 && copyPath->ends_with(L".bmp") && fileExists(*copyPath),
              "web shelf: decoded local copy has the real image extension");
        check(island_.testShelfThumbnail(), "web shelf: a tile has a thumbnail");
        islandShoot(L"web-shelf.png");
        island_.testReloadShelf();
        check(!copyPath->empty() && island_.testShelfLast() == *copyPath, "web shelf: restart restores the saved copy");
        island_.testOpen(Island::View::Expanded, Island::Page::Shelf);
        const auto pt = island_.testPoint("tile0");
        island_.testMouse(WM_MOUSEMOVE, (float)pt.x, (float)pt.y); // курсор вошёл до таймера сворачивания после Drop
    }});
    S.push_back({600, [=]() mutable {
        islandClick(island_.testPoint("tile0"));
        islandClick(island_.testPoint("tile0"));
        check(island_.testLog().find("open ") != std::string::npos, "web shelf: both clicks reached the tile");
    }});
    S.push_back({850, [=]() mutable {
        check(quickLook_.isOpen(), "web shelf: double click opens the built-in image viewer");
        check(quickLook_.testImage(), "web shelf: preview has a decoded image");
        if (quickLook_.isOpen()) { quickLook_.requestSnapshot(dir + L"web-preview.png", nullptr); requestFrame(); }
    }});
    S.push_back({250, [=]() mutable {
        if (quickLook_.isOpen()) {
            auto scaled = primaryDisplay(monitors_);
            scaled.dpi = 144;
            scaled.scale = 1.5f;
            quickLook_.relocate(scaled, nullptr);
            const auto rect = quickLook_.contentRect();
            RECT clip{};
            check(std::abs(quickLook_.scale() - cfg_.scaleFor(1.5f)) < 0.01f &&
                  IntersectRect(&clip, &rect, &scaled.work) && EqualRect(&clip, &rect),
                  "web shelf: preview on simulated 150% DPI stays within work area");
        }
        scheduleMonitorCheck(true);
    }});
    S.push_back({800, [=]() mutable {
        check(quickLook_.isOpen() && fileExists(*copyPath), "web shelf: open viewer and copy survive panel reconfiguration");
        quickLook_.hide(false);
        island_.testOpen(Island::View::Expanded, Island::Page::Shelf);
    }});
    S.push_back({600, [=]() mutable {
        const auto pt = island_.testPoint("tile0");
        island_.testMouse(WM_MOUSEMOVE, (float)pt.x, (float)pt.y);
        islandClick(island_.testPoint("untile0"));
        check(island_.testShelfCount() == 0 && !fileExists(*copyPath), "web shelf: close badge removes the saved copy");
        check(!quickLook_.testImage() && !quickLook_.inputWindow(), "web shelf: a closed preview releases its bitmap and surface");
        check(!island_.testShelfDrop(webPhoto().Get(), opts_.selfTestDir, DROPEFFECT_MOVE), "web shelf: never move the source image");
        check(island_.testShelfDrop(webPhoto().Get(), opts_.selfTestDir, DROPEFFECT_LINK), "web shelf: link-only browser drag after monitor change");
    }});
    S.push_back({900, [=]() mutable {
        const auto second = island_.testShelfLast();
        const auto original = opts_.configDir + L"\\theme.json";
        island_.testShelfAdd({original});
        island_.testShelfClear();
        island_.testReloadShelf();
        check(!second.empty() && !fileExists(second) && fileExists(original) && island_.testShelfCount() == 0,
              "web shelf: clear removes only the managed copy, normal local files survive");
        island_.testReset();
        island_.configChanged();
    }});

    section("end");
    // Итог
    S.push_back({300, [=]() mutable {
        char buf[96];
        snprintf(buf, sizeof(buf), "\nИТОГ: пройдено %d, не пройдено %d\n", testPass_, testFail_);
        testLog_ += buf;
        writeFileUtf8(opts_.selfTestDir + L"\\selftest.log", testLog_);
        if (lang::en()) {
            // Английская самопроверка: строки без перевода (кириллица, которой нет в config/lang/en.json)
            std::string text;
            for (const std::wstring& s : lang::missing()) text += narrow(s) + "\n";
            writeFileUtf8(opts_.selfTestDir + L"\\lang-missing.txt", text);
        }
        PostMessageW(wnd_, WM_CLOSE, 0, 0);
    }});

    // Разделы — в журнал (имя, шагов/секунд); --only — только выбранные (по началу имени)
    std::string list;
    auto range = [&](size_t i) {
        return std::pair<size_t, size_t>{sections[i].second, i + 1 < sections.size() ? sections[i + 1].second : S.size()};
    };
    for (size_t i = 0; i < sections.size(); ++i) {
        const auto [from, to] = range(i);
        int ms = 0;
        for (size_t k = from; k < to; ++k) ms += S[k].delayMs;
        char buf[96];
        snprintf(buf, sizeof(buf), "%s%s %zu/%.0f", list.empty() ? "" : ", ", sections[i].first.c_str(), to - from, ms / 1000.0);
        list += buf;
    }
    testLog_ += "Разделы (шагов/секунд): " + list + "\n";
    if (!opts_.selfTestOnly.empty()) {
        std::vector<std::string> want;
        std::string cur;
        for (wchar_t ch : opts_.selfTestOnly + L",") {
            if (ch == L',' || ch == L' ') {
                if (!cur.empty()) want.push_back(cur);
                cur.clear();
            } else {
                cur += (char)towlower(ch);
            }
        }
        std::vector<TestStep> kept;
        std::string ran;
        std::vector<bool> used(want.size(), false);
        for (size_t i = 0; i < sections.size(); ++i) {
            const std::string& name = sections[i].first;
            bool on = name == "dock-rest" || name == "end";
            for (size_t k = 0; k < want.size(); ++k)
                if (name.rfind(want[k], 0) == 0) on = used[k] = true;
            if (!on) continue;
            if (name != "dock-rest" && name != "end") ran += (ran.empty() ? "" : ", ") + name;
            const auto [from, to] = range(i);
            kept.insert(kept.end(), S.begin() + (ptrdiff_t)from, S.begin() + (ptrdiff_t)to);
        }
        testLog_ += "Только: " + (ran.empty() ? std::string("ничего") : ran) + "\n";
        for (size_t k = 0; k < want.size(); ++k)
            if (!used[k]) check(false, "--only: no section starts with \"" + want[k] + "\"");
        S = std::move(kept);
    }

    testIndex_ = 0;
    SetTimer(wnd_, kTimerSelfTest, testSteps_.front().delayMs, nullptr);
}

void App::runSelfTestStep() {
    if (testIndex_ >= testSteps_.size()) return;
    auto step = testSteps_[testIndex_++];
    step.fn();
    if (testIndex_ < testSteps_.size()) SetTimer(wnd_, kTimerSelfTest, testSteps_[testIndex_].delayMs, nullptr);
}

} // namespace tahoe
