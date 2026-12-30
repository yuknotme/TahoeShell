#include "platform/SteamClient.h"

namespace tahoe::steam {
namespace {
bool hasName(std::wstring_view path, std::wstring_view leaf) {
    const size_t begin = path.find_last_of(L"\\/");
    const std::wstring_view name = begin == path.npos ? path : path.substr(begin + 1);
    return name.size() == leaf.size() && _wcsnicmp(name.data(), leaf.data(), leaf.size()) == 0;
}
}

bool isClient(std::wstring_view path) { return hasName(path, L"steam.exe"); }

std::wstring clientForHelper(const std::wstring& path) {
    if (!hasName(path, L"steamwebhelper.exe")) return {};
    // Не подменяем одноимённый файл из произвольной папки, оверлей или игру в steamapps.
    // Старые версии лежали прямо в bin\cef, новые — в bin\cef\cef.win64 (или win32).
    std::wstring p = toLower(path);
    std::replace(p.begin(), p.end(), L'/', L'\\');
    if (p.size() < 4 || p[1] != L':' || p[2] != L'\\' || p.find(L"\\..\\") != p.npos) return {};
    const size_t bin = p.rfind(L"\\bin\\cef\\");
    if (bin == p.npos || bin <= 2) return {};
    const size_t dir = bin + 9;
    const size_t last = p.rfind(L'\\');
    if (last >= dir) {
        auto arch = p.substr(dir, last - dir);
        if (arch != L"cef.win64" && arch != L"cef.win32" && arch != L"cef.win7x64" && arch != L"cef.win7") return {};
    }
    return p.substr(0, bin) + L"\\steam.exe";
}

void normalizeWindow(AppIdentity& app) {
    if (auto client = clientForHelper(app.exePath); !client.empty()) app.exePath = std::move(client);
    else if (!isClient(app.exePath)) return;
    // У клиента, друзей и магазина могут быть разные AppUserModelID. Общий ключ — путь установки.
    app.aumid.clear();
}

bool isGameCommand(const std::wstring& command) {
    const auto s = toLower(command);
    return s.find(L"steam://run/") != s.npos || s.find(L"steam://rungameid/") != s.npos ||
           s.find(L"steam://launch/") != s.npos || s.find(L"-applaunch") != s.npos;
}

HWND mainWindow(const std::vector<HWND>& windows) {
    // У друзей, чатов и всплывающих окон тот же процесс. Не поднимать их вместо клиента,
    // даже если окно друзей — верхнее или основное окно сейчас свёрнуто.
    for (HWND w : windows) {
        if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER)) continue;
        wchar_t title[64] = {};
        if (GetWindowTextW(w, title, (int)std::size(title)) == 5 && !_wcsicmp(title, L"Steam")) return w;
    }
    return nullptr;
}

} // namespace tahoe::steam
