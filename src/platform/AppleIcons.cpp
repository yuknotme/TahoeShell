#include "platform/AppleIcons.h"
#include "core/Json.h"
#include "core/Log.h"
#include "core/Paths.h"

#include <wincodec.h>

#include <algorithm>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace tahoe::appleicons {

namespace {

const wchar_t* kStyleDirs[4] = {L"Default", L"Dark", L"Clear", L"Tinted"};

struct StyleData {
    bool present = false;
    std::unordered_map<std::wstring, std::wstring> apps;     // ключ названия → папка программы
    std::unordered_map<std::wstring, std::wstring> settings; // ключ → папка пакета Настроек
};

std::mutex g_mutex;
std::wstring g_root;
std::string g_signature; // какие файлы прочитаны (путь, таблица, размеры и даты указателей)
int g_generation = 0;
StyleData g_styles[4];
// exe / AUMID / пакет Windows → программы Mac по порядку (первая, что есть в выгрузке); «-» — двойника нет
std::unordered_map<std::wstring, std::vector<std::wstring>> g_windows;
// Размеры картинок выгрузки (icon@N.png) у программ, пакетов Настроек и папок — по возрастанию
std::vector<int> g_appSizes, g_settingsSizes, g_folderSizes;
// Видимый значок пакета Настроек (сквиркл без полей сетки Apple) в холсте N px. Поля у мелких размеров меньше:
// 20 → 16, 24 → 20, 64 → 52 — поэтому значок «20 pt» у Mac — это холст 24
std::unordered_map<int, int> g_visible;

std::string readFile(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF) s.erase(0, 3);
    return s;
}

std::wstring lower(std::wstring s) { return toLower(std::move(s)); }

// Ключ названия: строчные буквы и цифры без знаков; «.app», «Desktop», «Browser» на конце не в счёт
// («Telegram Desktop» = «Telegram», «Zen Browser» = «Zen»)
std::wstring key(std::wstring s) {
    s = lower(std::move(s));
    for (const wchar_t* ext : {L".appex", L".app", L".prefpane", L".exe"})
        if (s.size() > wcslen(ext) && s.compare(s.size() - wcslen(ext), wcslen(ext), ext) == 0) s.resize(s.size() - wcslen(ext));
    for (const wchar_t* tail : {L" desktop", L" browser", L" app"})
        if (s.size() > wcslen(tail) && s.compare(s.size() - wcslen(tail), wcslen(tail), tail) == 0) s.resize(s.size() - wcslen(tail));
    std::wstring out;
    for (wchar_t c : s)
        if (iswalnum(c)) out += c;
    return out;
}

std::wstring fileName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

void addKeys(std::unordered_map<std::wstring, std::wstring>& map, const Json& e) {
    const std::wstring folder = widen(e["folder"].str(""));
    if (folder.empty()) return;
    for (const char* f : {"folder", "name", "displayName", "display"}) {
        const std::wstring k = key(widen(e[f].str("")));
        if (!k.empty()) map.emplace(k, folder);
    }
    const std::wstring id = lower(widen(e["id"].str("")));
    if (!id.empty()) map.emplace(id, folder);
}

// Какие icon@N.png лежат в папке
std::vector<int> sizesIn(const std::wstring& dir) {
    std::vector<int> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\icon@*.png").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        const int n = _wtoi(fd.cFileName + 5);
        if (n > 0) out.push_back(n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}

// Первая подпапка (первый пакет или программа выгрузки)
std::wstring firstDir(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::wstring found;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.') found = dir + L"\\" + fd.cFileName;
    } while (found.empty() && FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

// Ширина непрозрачной части картинки (альфа > 50 %)
int opaqueWidth(const std::wstring& path) {
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(dec->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return 0;
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    std::vector<uint8_t> px((size_t)w * h * 4);
    if (FAILED(conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()))) return 0;
    int minX = (int)w, maxX = -1;
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x)
            if (px[((size_t)y * w + x) * 4 + 3] > 128) {
                minX = std::min(minX, (int)x);
                maxX = std::max(maxX, (int)x);
            }
    return maxX >= minX ? maxX - minX + 1 : 0;
}

// Файл значка ближайшего размера не меньше px (или самый большой)
std::wstring sized(const std::wstring& dir, int px, const std::vector<int>& sizes) {
    std::wstring best;
    for (int s : sizes) {
        const std::wstring p = dir + L"\\icon@" + std::to_wstring(s) + L".png";
        if (!fileExists(p)) continue;
        best = p;
        if (s >= px) break;
    }
    return best;
}

std::wstring lookup(bool settings, const std::wstring& name, Style style, int px) {
    // Название («Калькулятор», «Calculator.app») или id пакета («com.apple.calculator»)
    const std::wstring keys[2] = {key(name), lower(name)};
    if (keys[0].empty() && keys[1].empty()) return {};
    std::lock_guard<std::mutex> l(g_mutex);
    for (Style s : {style, Style::Default}) {
        const StyleData& d = g_styles[(int)s];
        const auto& map = settings ? d.settings : d.apps;
        auto it = map.find(keys[0]);
        if (it == map.end()) it = map.find(keys[1]);
        if (it == map.end()) continue;
        const std::wstring dir = g_root + L"\\" + kStyleDirs[(int)s] + (settings ? L"\\settings\\" : L"\\apps\\") + it->second;
        const std::wstring p = sized(dir, px, settings ? g_settingsSizes : g_appSizes);
        if (!p.empty()) return p;
    }
    return {};
}

} // namespace

Style styleFrom(const std::string& s) {
    if (s == "dark") return Style::Dark;
    if (s == "clear") return Style::Clear;
    if (s == "tinted") return Style::Tinted;
    return Style::Default;
}

void load(const std::wstring& configDir) {
    std::lock_guard<std::mutex> l(g_mutex);
    std::wstring root = appDataDir() + L"\\AppleIcons";
    // Архив могли распаковать с вложенной папкой TahoeIcons
    if (!fileExists(root + L"\\index-Default.json") && dirExists(root + L"\\TahoeIcons")) root += L"\\TahoeIcons";
    // Те же файлы, что в прошлый раз (перечитали настройки) — ничего не делаем
    std::string sig = narrow(root) + "|" + readFile(configDir + L"\\apple-icons.json");
    for (int i = 0; i < 4; ++i) {
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if (GetFileAttributesExW((root + L"\\index-" + kStyleDirs[i] + L".json").c_str(), GetFileExInfoStandard, &a))
            sig += "|" + std::to_string(a.nFileSizeLow) + ":" + std::to_string(a.ftLastWriteTime.dwLowDateTime);
        else
            sig += "|-";
    }
    if (sig == g_signature) return;
    g_signature = sig;
    ++g_generation;
    g_root = root;
    int found = 0;
    for (int i = 0; i < 4; ++i) {
        g_styles[i] = StyleData{};
        const std::string text = readFile(g_root + L"\\index-" + kStyleDirs[i] + L".json");
        if (text.empty()) continue;
        const Json j = Json::parse(text);
        if (!j.isObject()) continue;
        for (const Json& e : j["apps"].items()) addKeys(g_styles[i].apps, e);
        for (const Json& e : j["settings"].items()) addKeys(g_styles[i].settings, e);
        g_styles[i].present = true;
        ++found;
    }
    // Размеры — по выгрузке «По умолчанию»; видимый размер значков Настроек — по Wi-Fi (он есть на любом Mac)
    g_appSizes.clear();
    g_settingsSizes.clear();
    g_folderSizes.clear();
    g_visible.clear();
    if (g_styles[0].present) {
        const std::wstring base = g_root + L"\\Default";
        g_appSizes = sizesIn(firstDir(base + L"\\apps"));
        g_folderSizes = sizesIn(firstDir(base + L"\\folders"));
        std::wstring ref = base + L"\\settings\\Wi-Fi.appex";
        if (!dirExists(ref)) ref = firstDir(base + L"\\settings");
        g_settingsSizes = sizesIn(ref);
        for (int s : g_settingsSizes) g_visible[s] = opaqueWidth(ref + L"\\icon@" + std::to_wstring(s) + L".png");
    }
    g_windows.clear();
    const std::string map = readFile(configDir + L"\\apple-icons.json");
    if (!map.empty()) {
        const Json j = Json::parse(map);
        for (const auto& [k, v] : j["apps"].fields()) {
            std::vector<std::wstring>& list = g_windows[lower(widen(k))];
            if (v.isString()) list.push_back(widen(v.str()));
            for (const Json& x : v.items())
                if (x.isString()) list.push_back(widen(x.str()));
        }
    }
    TLOG("appleicons: %d styles at %s, %zu Windows mappings, %zu settings sizes", found, narrow(g_root).c_str(), g_windows.size(),
         g_settingsSizes.size());
}

bool available() {
    std::lock_guard<std::mutex> l(g_mutex);
    return g_styles[0].present;
}

int generation() {
    std::lock_guard<std::mutex> l(g_mutex);
    return g_generation;
}

std::wstring app(const std::wstring& macName, Style style, int px) { return lookup(false, macName, style, px); }

std::wstring settings(const std::wstring& bundle, Style style, int px) { return lookup(true, bundle, style, px); }

std::wstring settingsIcon(const std::wstring& bundle, Style style, int visiblePx, float* canvasPx) {
    // Холст, в котором сквиркл ровно visiblePx; такого нет — ближайший больший (уменьшится при рисовании)
    int best = 0, bestVisible = 0;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        for (int s : g_settingsSizes) {
            const int v = g_visible.count(s) ? g_visible.at(s) : 0;
            if (v == visiblePx) {
                best = s, bestVisible = v;
                break;
            }
        }
        if (!best)
            for (int s : g_settingsSizes) {
                const int v = g_visible.count(s) ? g_visible.at(s) : 0;
                if (v > visiblePx) {
                    best = s, bestVisible = v;
                    break;
                }
            }
        if (!best && !g_settingsSizes.empty()) {
            best = g_settingsSizes.back();
            bestVisible = g_visible.count(best) ? g_visible.at(best) : 0;
        }
    }
    if (!best) return {};
    const std::wstring p = lookup(true, bundle, style, best);
    if (canvasPx) *canvasPx = bestVisible > 0 ? best * (float)visiblePx / bestVisible : visiblePx / 0.8047f;
    return p;
}

std::wstring forWindowsApp(const std::wstring& name, const std::wstring& exe, const std::wstring& aumid, Style style, int px) {
    if (!available()) return {};
    // 1) Таблица: имя exe, AUMID целиком или имя пакета (до «_»). У классических программ AUMID бывает путём
    // («{GUID}\Microsoft Office\…\WINWORD.EXE») — тогда имя exe берём из его конца
    const std::wstring aum = lower(aumid.rfind(L"aumid:", 0) == 0 ? aumid.substr(6) : aumid);
    std::wstring exeName = lower(fileName(exe));
    if (exeName.empty() && aum.find_first_of(L"\\/") != std::wstring::npos) exeName = fileName(aum);
    const std::wstring pkg = aum.substr(0, aum.find(L'_'));
    std::vector<std::wstring> mac;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        for (const std::wstring& k : {exeName, aum, pkg}) {
            if (k.empty()) continue;
            auto it = g_windows.find(k);
            if (it != g_windows.end()) {
                mac = it->second;
                break;
            }
        }
    }
    for (const std::wstring& m : mac) {
        if (m == L"-") return {}; // нарочно без двойника
        std::wstring p = app(m, style, px);
        if (!p.empty()) return p;
    }
    // 2) Та же программа на Mac — по названию; имя exe — только если названия нет (у пакетов оно бывает чужим:
    // Codex из Store запускается как chatgpt.exe)
    return app(name.empty() ? exeName : name, style, px);
}

std::wstring trash(bool full, Style style, int px) {
    (void)style; // стили Корзины — когда будут в выгрузке
    std::lock_guard<std::mutex> l(g_mutex);
    if (!g_styles[0].present) return {};
    const std::wstring base = g_root + L"\\assets\\CoreTypes-icns\\" + (full ? L"FullTrashIcon" : L"TrashIcon");
    std::wstring best;
    for (int s : {32, 64, 128, 256}) {
        const std::wstring p = base + L"@" + std::to_wstring(s) + L".png";
        if (!fileExists(p)) continue;
        best = p;
        if (s >= px) break;
    }
    return best;
}

std::wstring asset(const std::wstring& bundle, const std::wstring& file) {
    std::lock_guard<std::mutex> l(g_mutex);
    if (!g_styles[0].present) return {};
    const std::wstring p = g_root + L"\\assets\\" + bundle + L"\\" + file;
    return fileExists(p) ? p : std::wstring();
}

bool hasStyle(Style style) {
    std::lock_guard<std::mutex> l(g_mutex);
    return g_styles[(int)style].present;
}

std::wstring folder(const std::string& kind, Style style, int px) {
    std::lock_guard<std::mutex> l(g_mutex);
    for (Style s : {style, Style::Default}) {
        if (!g_styles[(int)s].present) continue;
        const std::wstring p = sized(g_root + L"\\" + kStyleDirs[(int)s] + L"\\folders\\" + widen(kind), px, g_folderSizes);
        if (!p.empty()) return p;
    }
    return {};
}

} // namespace tahoe::appleicons
