// --menu-check <файл> <программа.exe | desktop> [«Меню>Пункт»…]: меню строки меню для окна запущенной программы — как
// их собирает оболочка (профиль, Win32-меню, UI Automation, состояние окна Проводника), с серыми пунктами, галочками
// и сочетаниями; пункты из аргументов — выполнить (настоящая команда программы). Проверка без мыши и без оболочки
// (docs/architecture.md → «Menu Bar»).
#include "core/Config.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "platform/AppIdentity.h"
#include "ui/MenuProvider.h"

namespace tahoe {

namespace {

LRESULT CALLBACK checkProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_APP_DESKTOP) {
        std::unique_ptr<std::function<void()>> fn(reinterpret_cast<std::function<void()>*>(lp));
        if (fn && *fn) (*fn)();
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// Прокачать сообщения ms миллисекунд (или пока done не станет true)
void pump(DWORD ms, const bool* done = nullptr) {
    const ULONGLONG until = GetTickCount64() + ms;
    while (GetTickCount64() < until && !(done && *done)) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
}

HWND findWindowOf(const std::wstring& exe) {
    struct Ctx {
        std::wstring exe;
        HWND found = nullptr;
    } c{toLower(exe)};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) || GetWindowTextLengthW(h) == 0) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            std::wstring path = toLower(exePathForPid(pid));
            const size_t slash = path.find_last_of(L'\\');
            if (slash != std::wstring::npos) path = path.substr(slash + 1);
            if (path != c->exe) return TRUE;
            c->found = h;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&c));
    return c.found;
}

std::wstring shown(const MenuItem& m) { return m.raw ? m.title : lang::tr(m.title); }

void dump(std::string& out, const std::vector<MenuItem>& items, int depth) {
    for (const MenuItem& m : items) {
        std::string line(depth * 2 + 2, ' ');
        if (m.separator) line += "----";
        else if (m.search) line += "[поиск]";
        else {
            line += (m.checked ? "✓ " : "") + narrow(shown(m));
            if (!m.shortcut.empty()) line += "   " + narrow(lang::tr(m.shortcut));
            if (!m.enabled && !m.header) line += "   (серый)";
            if (m.header) line += "   (заголовок)";
            if (m.populateAsync) line += "   ›…";
        }
        out += line + "\n";
        if (depth < 2 && (!m.children.empty() || m.populate)) dump(out, !m.children.empty() ? m.children : m.populate(), depth + 1);
    }
}

} // namespace

int runMenuCheck(const std::wstring& configDir, const std::wstring& outPath, const std::wstring& target,
                 const std::vector<std::wstring>& run) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    logInit(appDataDir() + L"\\menu-check-log.txt");
    Config cfg;
    cfg.load(configDir);
    WNDCLASSW wc{};
    wc.lpfnWndProc = checkProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"TahoeMenuCheck";
    RegisterClassW(&wc);
    HWND ui = CreateWindowW(wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);

    AppContext ctx;
    std::string out;
    if (toLower(target) == L"desktop") {
        wchar_t win[MAX_PATH];
        GetWindowsDirectoryW(win, MAX_PATH);
        ctx.app.exePath = toLower(std::wstring(win) + L"\\explorer.exe");
    } else {
        ctx.hwnd = findWindowOf(target);
        if (!ctx.hwnd) {
            writeFileUtf8(outPath, "нет окна у " + narrow(target) + "\n");
            return 1;
        }
        ctx.hwnd = GetAncestor(ctx.hwnd, GA_ROOTOWNER);
        ctx.app = identifyWindow(ctx.hwnd);
        wchar_t title[256] = {};
        GetWindowTextW(ctx.hwnd, title, (int)std::size(title));
        out += "окно: " + narrow(title) + "\n";
    }
    MenuProvider provider;
    provider.load(configDir, &cfg, nullptr);
    bool refreshed = false;
    provider.setHost(ui, nullptr);
    provider.setRefresh([&refreshed](HWND) { refreshed = true; });
    ctx.name = provider.profileName(ctx.app);
    if (ctx.name.empty()) ctx.name = displayNameForExe(ctx.app.exePath);
    auto titles = provider.build(ctx);
    pump(2500, &refreshed); // строка меню через UI Automation приходит позже
    if (refreshed) titles = provider.build(ctx);

    for (size_t i = 1; i < titles.size(); ++i) {
        std::vector<MenuItem> items = titles[i].build ? titles[i].build() : std::vector<MenuItem>{};
        if (titles[i].buildAsync) {
            bool done = false;
            titles[i].buildAsync([&](std::vector<MenuItem> fresh) {
                items = std::move(fresh);
                done = true;
            });
            pump(4000, &done);
            if (!done) out += "  (пункты из другого потока не пришли)\n";
        }
        out += "== " + narrow(titles[i].title) + (titles[i].buildAsync ? "   [async]" : "") + "\n";
        dump(out, items, 0);
    }
    // Выполнить пункты: «Меню>Пункт» (названия как на экране)
    for (const std::wstring& path : run) {
        const size_t gt = path.find(L'>');
        const std::wstring menu = path.substr(0, gt), item = gt == std::wstring::npos ? L"" : path.substr(gt + 1);
        bool ran = false;
        for (size_t i = 1; i < titles.size() && !ran; ++i) {
            if (titles[i].title != menu) continue;
            std::vector<MenuItem> items = titles[i].build();
            if (titles[i].buildAsync) {
                bool done = false;
                titles[i].buildAsync([&](std::vector<MenuItem> fresh) {
                    items = std::move(fresh);
                    done = true;
                });
                pump(4000, &done);
            }
            for (const MenuItem& m : items)
                if (shown(m) == item && m.action && m.enabled) {
                    if (ctx.hwnd) SetForegroundWindow(ctx.hwnd);
                    m.action();
                    ran = true;
                    break;
                }
        }
        out += "run " + narrow(path) + ": " + (ran ? "выполнено" : "не найдено или серый") + "\n";
        pump(2000);
    }
    writeFileUtf8(outPath, out);
    uiamenu::Reader::get().stop();
    finder::stop();
    DestroyWindow(ui);
    CoUninitialize();
    return 0;
}

} // namespace tahoe
