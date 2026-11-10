#include "platform/AppleIcons.h"
#include "core/Json.h"
#include "core/Log.h"
#include "core/Paths.h"

#include <shlobj.h>
#include <wincodec.h>

#include <algorithm>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace tahoe::appleicons {

namespace {

constexpr int kStyles = 6;
const wchar_t* kStyleDirs[kStyles] = {L"Default", L"Dark", L"Clear", L"Tinted", L"ClearDark", L"TintedDark"};

// Виды значков выгрузки: подпапка стиля, размеры картинок (icon@N.png), видимый размер значка в холсте N
enum KindId { Apps, Settings, Types, Bundles, KindCount };
const wchar_t* kKindDirs[KindCount] = {L"apps", L"settings", L"types", L"bundles"};
struct Kind {
    std::vector<int> sizes;             // по возрастанию
    std::unordered_map<int, int> visible; // холст → видимый значок (сквиркл без полей; у мелких поля меньше: 20 → 16, 24 → 20)
};

struct StyleData {
    bool present = false;
    std::unordered_map<std::wstring, std::wstring> apps;     // ключ названия → папка программы
    std::unordered_map<std::wstring, std::wstring> settings; // ключ → папка пакета Настроек
};

std::mutex g_mutex;
std::wstring g_root;
std::string g_signature; // какие файлы прочитаны (путь, таблица, размеры и даты указателей)
// По каким образцам и указателям «По умолчанию» сняты размеры (g_kinds) и заглушки: значок из App Store меняет только
// index-extra.json, а пересчёт (чтение эталонных PNG и хэши всех типов) на каждый такой значок дёргал Dock
std::string g_measuredFrom;
int g_generation = 0;
StyleData g_styles[kStyles];
Kind g_kinds[KindCount];
std::unordered_map<std::wstring, std::wstring> g_bundles; // ключ названия → папка графического пакета (types.json)
// Типы, которые Mac не зарегистрировал для всей системы: NSWorkspace отдал за них одну и ту же заглушку (белый
// документ) — таких значков в выгрузке нет
std::unordered_set<std::wstring> g_placeholders;
// exe / AUMID / пакет Windows → программы Mac по порядку (первая, что есть в выгрузке); «-» — двойника нет
std::unordered_map<std::wstring, std::vector<std::wstring>> g_windows;
int g_extra = 0, g_store = 0, g_mac = 0; // программ из архива с Mac и из App Store (index-extra.json), из выгрузки Mac
bool g_appStore = false;    // значки из App Store включены (theme.appStoreIcons)
// Найденные значки: описание, стиль и размер → картинка и холст. Значки рисуются в каждом кадре (боковая панель Настроек,
// галерея, Spotlight), а поиск картинки — проверки файлов на диске (около 30 мкс каждая): 60 значков по 5 размеров —
// 10 мс на кадр, прокрутка при 240 Гц не успевала. Сбрасывается, когда меняется выгрузка или цвет «Однотонного»
struct FoundIcon {
    std::wstring path;
    float canvas = 0;
};
std::unordered_map<std::wstring, FoundIcon> g_found;
std::wstring g_configDir;   // для перечитывания из setAppStore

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
    for (const wchar_t* ext : {L".appex", L".app", L".prefpane", L".exe", L".bundle"})
        if (s.size() > wcslen(ext) && s.compare(s.size() - wcslen(ext), wcslen(ext), ext) == 0) s.resize(s.size() - wcslen(ext));
    for (const wchar_t* tail : {L" desktop", L" browser", L" app"})
        if (s.size() > wcslen(tail) && s.compare(s.size() - wcslen(tail), wcslen(tail), tail) == 0) s.resize(s.size() - wcslen(tail));
    std::wstring out;
    for (wchar_t c : s)
        if (iswalnum(c)) out += c;
    return out;
}

// Имя папки в выгрузке — как safe() в скриптах tools/mac
std::wstring safeName(std::wstring s) {
    for (wchar_t& c : s)
        if (wcschr(L"/\\:*?\"<>|=,", c)) c = L'_';
    return s;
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

// Отпечаток файла (FNV-1a) — найти одинаковые картинки
uint64_t fileHash(const std::wstring& path) {
    const std::string s = readFile(path);
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return s.empty() ? 0 : h;
}

// Заглушки среди типов: картинка, которая повторяется у многих типов сразу (у настоящих значков такого нет)
void findPlaceholders(const std::wstring& typesDir) {
    g_placeholders.clear();
    std::unordered_map<uint64_t, std::vector<std::wstring>> byHash;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((typesDir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        if (const uint64_t x = fileHash(typesDir + L"\\" + fd.cFileName + L"\\icon@64.png")) byHash[x].push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    for (const auto& [x, names] : byHash)
        if (names.size() >= 8)
            for (const std::wstring& n : names) g_placeholders.insert(n);
}

// Размеры вида и видимый значок в каждом — по образцу (у всех значков вида сетка одна)
void measure(Kind& k, const std::wstring& ref) {
    k.sizes = sizesIn(ref);
    k.visible.clear();
    for (int s : k.sizes) k.visible[s] = opaqueWidth(ref + L"\\icon@" + std::to_wstring(s) + L".png");
}

// Стиль, затем его второй вариант (тёмное прозрачное — светлое), затем «По умолчанию». «Однотонное» — из прозрачного
std::vector<Style> chain(Style s) {
    if (s == Style::Tinted) s = Style::Clear;
    if (s == Style::TintedDark) s = Style::ClearDark;
    std::vector<Style> c{s};
    if (s == Style::ClearDark) c.push_back(Style::Clear);
    if (s == Style::Clear) c.push_back(Style::ClearDark);
    if (s != Style::Default) c.push_back(Style::Default);
    return c;
}

// «Однотонное» у Mac — прозрачный значок, перекрашенный цветом оттенка (акцента): тон и насыщенность — оттенка,
// светлота — значка (смешение «цвет»; сверено с плиткой «Однотонное» на Mac пользователя). Перекрашенная картинка —
// в кэше рядом с выгрузкой (AppleIcons\cache\tint-RRGGBB\…), один раз на значок и цвет
float g_tint[3] = {0.0f, 0.478f, 1.0f};

void rgbToHls(float r, float g, float b, float& h, float& l, float& s) {
    const float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    l = (mx + mn) * 0.5f;
    if (d <= 0) {
        h = s = 0;
        return;
    }
    s = l > 0.5f ? d / (2 - mx - mn) : d / (mx + mn);
    if (mx == r) h = (g - b) / d + (g < b ? 6.0f : 0.0f);
    else if (mx == g) h = (b - r) / d + 2;
    else h = (r - g) / d + 4;
    h /= 6;
}

float hueToRgb(float p, float q, float t) {
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0f / 6) return p + (q - p) * 6 * t;
    if (t < 0.5f) return q;
    if (t < 2.0f / 3) return p + (q - p) * (2.0f / 3 - t) * 6;
    return p;
}

void hlsToRgb(float h, float l, float s, float& r, float& g, float& b) {
    if (s <= 0) {
        r = g = b = l;
        return;
    }
    const float q = l < 0.5f ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
    r = hueToRgb(p, q, h + 1.0f / 3);
    g = hueToRgb(p, q, h);
    b = hueToRgb(p, q, h - 1.0f / 3);
}

// Перекрасить PNG src в dst (через временный файл — другой поток мог писать тот же)
bool writeTinted(const std::wstring& src, const std::wstring& dst) {
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateDecoderFromFilename(src.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(dec->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    std::vector<uint8_t> px((size_t)w * h * 4);
    if (FAILED(conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()))) return false;
    float th, tl, ts;
    rgbToHls(g_tint[0], g_tint[1], g_tint[2], th, tl, ts);
    for (size_t i = 0; i + 3 < px.size(); i += 4) {
        if (!px[i + 3]) continue;
        float hh, l, s, r, g, b;
        rgbToHls(px[i + 2] / 255.0f, px[i + 1] / 255.0f, px[i] / 255.0f, hh, l, s);
        hlsToRgb(th, l, ts, r, g, b);
        px[i + 2] = (uint8_t)std::lround(std::clamp(r, 0.0f, 1.0f) * 255);
        px[i + 1] = (uint8_t)std::lround(std::clamp(g, 0.0f, 1.0f) * 255);
        px[i] = (uint8_t)std::lround(std::clamp(b, 0.0f, 1.0f) * 255);
    }
    ComPtr<IWICBitmap> bmp;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> out;
    const std::wstring tmp = dst + L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    bool ok = SUCCEEDED(wic->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGRA, w * 4, (UINT)px.size(), px.data(), &bmp)) &&
              SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(tmp.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
              SUCCEEDED(enc->CreateNewFrame(&out, nullptr)) && SUCCEEDED(out->Initialize(nullptr)) && SUCCEEDED(out->SetSize(w, h)) &&
              SUCCEEDED(out->SetPixelFormat(&fmt)) && SUCCEEDED(out->WriteSource(bmp.Get(), nullptr)) && SUCCEEDED(out->Commit()) &&
              SUCCEEDED(enc->Commit());
    out.Reset();
    enc.Reset();
    stream.Reset();
    if (ok) ok = MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

// Перекрашенная копия значка выгрузки (src — внутри g_root); не вышло — пусто
std::wstring tinted(const std::wstring& src) {
    if (src.size() <= g_root.size() || src.compare(0, g_root.size(), g_root) != 0) return {};
    wchar_t hex[16];
    swprintf_s(hex, L"%02x%02x%02x", (int)std::lround(g_tint[0] * 255), (int)std::lround(g_tint[1] * 255), (int)std::lround(g_tint[2] * 255));
    const std::wstring dst = g_root + L"\\cache\\tint-" + hex + src.substr(g_root.size());
    if (fileExists(dst)) return dst;
    SHCreateDirectoryExW(nullptr, dst.substr(0, dst.find_last_of(L'\\')).c_str(), nullptr);
    return writeTinted(src, dst) ? dst : std::wstring();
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

// Папка значка вида в стиле: программы и пакеты Настроек — по указателю стиля, типы — по имени, графические пакеты —
// по types.json
std::wstring folderOf(KindId kind, const std::wstring& name, Style s) {
    const StyleData& d = g_styles[(int)s];
    if (!d.present) return {};
    std::wstring sub;
    if (kind == Apps || kind == Settings) {
        const auto& map = kind == Apps ? d.apps : d.settings;
        auto it = map.find(key(name));
        if (it == map.end()) it = map.find(lower(name));
        if (it == map.end()) return {};
        sub = it->second;
    } else if (kind == Types) {
        sub = safeName(name);
        if (g_placeholders.count(sub)) return {};
    } else {
        auto it = g_bundles.find(key(name));
        if (it == g_bundles.end()) it = g_bundles.find(lower(name));
        if (it == g_bundles.end()) return {};
        sub = it->second;
    }
    return g_root + L"\\" + kStyleDirs[(int)s] + L"\\" + kKindDirs[kind] + L"\\" + sub;
}

std::wstring lookup(KindId kind, const std::wstring& name, Style style, int px) {
    if (name.empty()) return {};
    std::lock_guard<std::mutex> l(g_mutex);
    const bool tint = style == Style::Tinted || style == Style::TintedDark;
    for (Style s : chain(style)) {
        const std::wstring dir = folderOf(kind, name, s);
        if (dir.empty()) continue;
        const std::wstring p = sized(dir, px, g_kinds[kind].sizes);
        if (p.empty()) continue;
        // «Однотонное» — прозрачный, перекрашенный цветом оттенка (не нашёлся прозрачный — «По умолчанию» как есть)
        if (tint && s != Style::Default)
            if (std::wstring t = tinted(p); !t.empty()) return t;
        return p;
    }
    return {};
}

// Холст, в котором видимый значок ровно visiblePx; такого нет — ближайший больший (уменьшится при рисовании)
int canvasFor(KindId kind, int visiblePx, int* visibleOut) {
    std::lock_guard<std::mutex> l(g_mutex);
    const Kind& k = g_kinds[kind];
    for (int s : k.sizes)
        if (k.visible.count(s) && k.visible.at(s) == visiblePx) return *visibleOut = visiblePx, s;
    for (int s : k.sizes)
        if (k.visible.count(s) && k.visible.at(s) > visiblePx) return *visibleOut = k.visible.at(s), s;
    if (k.sizes.empty()) return *visibleOut = 0, 0;
    *visibleOut = k.visible.count(k.sizes.back()) ? k.visible.at(k.sizes.back()) : 0;
    return k.sizes.back();
}

std::wstring kindIcon(KindId kind, const std::wstring& name, Style style, int visiblePx, float* canvasPx) {
    int vis = 0;
    const int canvas = canvasFor(kind, visiblePx, &vis);
    if (!canvas) return {};
    const std::wstring p = lookup(kind, name, style, canvas);
    if (!p.empty() && canvasPx) *canvasPx = vis > 0 ? canvas * (float)visiblePx / vis : visiblePx / 0.8047f;
    return p;
}

} // namespace

Style styleFrom(const std::string& s, bool darkMode) {
    if (s == "dark") return Style::Dark;
    if (s == "clear") return darkMode ? Style::ClearDark : Style::Clear;
    if (s == "tinted") return darkMode ? Style::TintedDark : Style::Tinted;
    return Style::Default;
}

void load(const std::wstring& configDir) {
    std::lock_guard<std::mutex> l(g_mutex);
    std::wstring root = appDataDir() + L"\\AppleIcons";
    // Архив могли распаковать с вложенной папкой TahoeIcons
    if (!fileExists(root + L"\\index-Default.json") && dirExists(root + L"\\TahoeIcons")) root += L"\\TahoeIcons";
    // Переносная версия (tools/package-portable.ps1): своей выгрузки в папке данных нет — значки из папки программы.
    // Там же — кэш перекрашенных значков и значки из App Store (папка программы должна быть доступна для записи).
    // Проверка на этом ПК — переменная окружения TAHOE_PORTABLE_TEST: своя выгрузка как будто не найдена
    wchar_t portableTest[8] = {};
    const bool portable = GetEnvironmentVariableW(L"TAHOE_PORTABLE_TEST", portableTest, (DWORD)std::size(portableTest)) > 0;
    if ((portable || !fileExists(root + L"\\index-Default.json")) && fileExists(exeDir() + L"\\AppleIcons\\index-Default.json"))
        root = exeDir() + L"\\AppleIcons";
    // Те же файлы, что в прошлый раз (перечитали настройки) — ничего не делаем
    g_configDir = configDir;
    std::string sig = narrow(root) + (g_appStore ? "|appstore|" : "|") + readFile(configDir + L"\\apple-icons.json");
    auto stamp = [](const std::wstring& f) -> std::string {
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if (GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &a))
            return "|" + std::to_string(a.nFileSizeLow) + ":" + std::to_string(a.ftLastWriteTime.dwLowDateTime);
        return "|-";
    };
    std::vector<std::wstring> watched;
    for (const wchar_t* d : kStyleDirs) watched.push_back(root + L"\\index-" + d + L".json");
    watched.push_back(root + L"\\types.json");
    watched.push_back(root + L"\\index-extra.json");
    for (const std::wstring& f : watched) sig += stamp(f);
    if (sig == g_signature) return;
    g_signature = sig;
    g_found.clear();
    ++g_generation;
    g_root = root;
    int found = 0;
    g_mac = 0;
    for (int i = 0; i < kStyles; ++i) {
        g_styles[i] = StyleData{};
        const std::string text = readFile(g_root + L"\\index-" + kStyleDirs[i] + L".json");
        if (text.empty()) continue;
        const Json j = Json::parse(text);
        if (!j.isObject()) continue;
        for (const Json& e : j["apps"].items()) addKeys(g_styles[i].apps, e);
        for (const Json& e : j["settings"].items()) addKeys(g_styles[i].settings, e);
        if (i == 0) g_mac = (int)j["apps"].items().size();
        g_styles[i].present = true;
        ++found;
    }
    // Программы этого ПК, снятые с их Mac-версий (platform/MacIcons, index-extra.json): ключи — как у программ Mac, и
    // ещё название и exe программы Windows. Программы самого Mac важнее (emplace не заменяет)
    g_extra = g_store = 0;
    const Json extra = Json::parse(readFile(g_root + L"\\index-extra.json"));
    for (const Json& e : extra.items()) {
        const std::wstring folder = widen(e["folder"].str(""));
        const bool store = e["source"].str("") == "appstore";
        // Выключен пользователем (не та программа) или из App Store, а App Store выключен
        if (folder.empty() || e["off"].boolean(false) || (store && !g_appStore)) continue;
        bool any = false;
        for (int i = 0; i < kStyles; ++i) {
            if (!dirExists(g_root + L"\\" + kStyleDirs[i] + L"\\apps\\" + folder)) continue;
            addKeys(g_styles[i].apps, e);
            for (const char* f : {"windows", "exe"}) {
                const std::wstring k = key(widen(e[f].str("")));
                if (!k.empty()) g_styles[i].apps.emplace(k, folder);
            }
            if (!g_styles[i].present) ++found;
            g_styles[i].present = true;
            any = true;
        }
        if (any) ++(store ? g_store : g_extra);
    }
    // Графические пакеты (элементы Пункта управления и т. п.) — из types.json третьей выгрузки
    g_bundles.clear();
    {
        const Json t = Json::parse(readFile(g_root + L"\\types.json"));
        for (const Json& b : t["bundles"].items()) addKeys(g_bundles, b);
    }
    // Размеры и видимый значок — по выгрузке «По умолчанию»: Finder, Wi-Fi (есть на любом Mac), тип Wi-Fi. Те же
    // образцы и тот же указатель «По умолчанию», что в прошлый раз, — снятое тогда верно и сейчас
    if (g_styles[0].present) {
        const std::wstring base = g_root + L"\\Default";
        auto ref = [&](const wchar_t* sub, const wchar_t* preferred) {
            const std::wstring p = base + L"\\" + sub + L"\\" + preferred;
            return dirExists(p) ? p : firstDir(base + L"\\" + sub);
        };
        const std::wstring refs[4] = {ref(L"apps", L"Finder.app"), ref(L"settings", L"Wi-Fi.appex"), ref(L"types", L"com.apple.graphic-icon.wifi"),
                                      firstDir(base + L"\\bundles")};
        std::string from = narrow(g_root) + stamp(g_root + L"\\index-Default.json") + stamp(g_root + L"\\types.json");
        for (const std::wstring& r : refs) from += "|" + narrow(r);
        if (from != g_measuredFrom) {
            g_measuredFrom = from;
            for (Kind& k : g_kinds) k = Kind{};
            measure(g_kinds[Apps], refs[0]);
            measure(g_kinds[Settings], refs[1]);
            measure(g_kinds[Types], refs[2]);
            measure(g_kinds[Bundles], refs[3]);
            findPlaceholders(base + L"\\types");
        }
    } else {
        g_measuredFrom.clear();
        for (Kind& k : g_kinds) k = Kind{};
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
    TLOG("appleicons: %d styles at %s, %zu Windows mappings, sizes apps %zu settings %zu types %zu, %zu placeholder types, %d PC apps",
         found, narrow(g_root).c_str(), g_windows.size(), g_kinds[Apps].sizes.size(), g_kinds[Settings].sizes.size(),
         g_kinds[Types].sizes.size(), g_placeholders.size(), g_extra);
}

void setAppStore(bool on) {
    std::wstring dir;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        if (on == g_appStore) return;
        g_appStore = on;
        dir = g_configDir;
    }
    if (!dir.empty()) load(dir);
}

std::wstring root() {
    std::lock_guard<std::mutex> l(g_mutex);
    return g_root.empty() ? appDataDir() + L"\\AppleIcons" : g_root;
}

int extraApps() {
    std::lock_guard<std::mutex> l(g_mutex);
    return g_extra;
}

int macApps() {
    std::lock_guard<std::mutex> l(g_mutex);
    return g_mac;
}

int appStoreApps() {
    std::lock_guard<std::mutex> l(g_mutex);
    return g_store;
}

bool available() {
    std::lock_guard<std::mutex> l(g_mutex);
    return g_styles[0].present;
}

int generation() {
    std::lock_guard<std::mutex> l(g_mutex);
    return g_generation;
}

bool hasStyle(Style style) {
    std::lock_guard<std::mutex> l(g_mutex);
    auto present = [](Style s) { return g_styles[(int)s].present; };
    if (style == Style::Clear || style == Style::ClearDark) return present(Style::Clear) || present(Style::ClearDark);
    // «Однотонное» — перекрашенное прозрачное
    if (style == Style::Tinted || style == Style::TintedDark) return present(Style::Clear) || present(Style::ClearDark);
    return present(style);
}

void setTint(float r, float g, float b) {
    std::lock_guard<std::mutex> l(g_mutex);
    const float t[3] = {std::clamp(r, 0.0f, 1.0f), std::clamp(g, 0.0f, 1.0f), std::clamp(b, 0.0f, 1.0f)};
    if (t[0] == g_tint[0] && t[1] == g_tint[1] && t[2] == g_tint[2]) return;
    std::copy(t, t + 3, g_tint);
    g_found.clear(); // перекрашенные значки — другие файлы
}

namespace {

std::wstring findIcon(const std::wstring& spec, Style style, int visiblePx, float* canvasPx) {
    size_t start = 0;
    while (start <= spec.size()) {
        size_t bar = spec.find(L'|', start);
        if (bar == std::wstring::npos) bar = spec.size();
        const std::wstring one = spec.substr(start, bar - start);
        start = bar + 1;
        const size_t colon = one.find(L':');
        const std::wstring kind = colon == std::wstring::npos ? L"settings" : one.substr(0, colon);
        const std::wstring name = colon == std::wstring::npos ? one : one.substr(colon + 1);
        // Папки и Корзина — не сквирклы: холст сетки Apple, как у значков Dock
        if (kind == L"folder" || kind == L"trash") {
            const float canvas = visiblePx / 0.8047f;
            const std::wstring p = kind == L"folder" ? folder(narrow(name), {}, (int)std::ceil(canvas))
                                                     : trash(name == L"full", style, (int)std::ceil(canvas));
            if (!p.empty()) {
                if (canvasPx) *canvasPx = canvas;
                return p;
            }
            continue;
        }
        KindId k = Settings;
        if (kind == L"app") k = Apps;
        else if (kind == L"type") k = Types;
        else if (kind == L"bundle") k = Bundles;
        const std::wstring p = kindIcon(k, name, style, visiblePx, canvasPx);
        if (!p.empty()) return p;
    }
    return {};
}

} // namespace

std::wstring icon(const std::wstring& spec, Style style, int visiblePx, float* canvasPx) {
    const std::wstring key = spec + L'\x1f' + std::to_wstring((int)style) + L'\x1f' + std::to_wstring(visiblePx);
    {
        std::lock_guard<std::mutex> l(g_mutex);
        if (auto it = g_found.find(key); it != g_found.end()) {
            if (canvasPx && !it->second.path.empty()) *canvasPx = it->second.canvas;
            return it->second.path;
        }
    }
    float canvas = 0;
    const std::wstring p = findIcon(spec, style, visiblePx, &canvas);
    std::lock_guard<std::mutex> l(g_mutex);
    g_found[key] = FoundIcon{p, canvas};
    if (canvasPx && !p.empty()) *canvasPx = canvas;
    return p;
}

std::wstring app(const std::wstring& macName, Style style, int px) { return lookup(Apps, macName, style, px); }

std::wstring settings(const std::wstring& bundle, Style style, int px) { return lookup(Settings, bundle, style, px); }

std::wstring settingsIcon(const std::wstring& bundle, Style style, int visiblePx, float* canvasPx) {
    return kindIcon(Settings, bundle, style, visiblePx, canvasPx);
}

std::wstring macTwin(const std::wstring& name, const std::wstring& exe, const std::wstring& aumid) {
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
        if (!app(m, Style::Default, 32).empty()) return m;
    }
    // 2) Та же программа на Mac — по названию; имя exe — только если названия нет (у пакетов оно бывает чужим:
    // Codex из Store запускается как chatgpt.exe)
    const std::wstring own = name.empty() ? exeName : name;
    return !own.empty() && !app(own, Style::Default, 32).empty() ? own : std::wstring();
}

std::wstring forWindowsApp(const std::wstring& name, const std::wstring& exe, const std::wstring& aumid, Style style, int px) {
    const std::wstring mac = macTwin(name, exe, aumid);
    return mac.empty() ? std::wstring() : app(mac, style, px);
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

std::string folderKind(const std::wstring& path) {
    static const std::pair<const KNOWNFOLDERID*, const char*> kKnown[] = {
        {&FOLDERID_Downloads, "downloads"}, {&FOLDERID_Documents, "documents"}, {&FOLDERID_Desktop, "desktop"}, {&FOLDERID_Profile, "home"}};
    std::wstring p = path;
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    for (const auto& [id, kind] : kKnown) {
        PWSTR known = nullptr;
        if (FAILED(SHGetKnownFolderPath(*id, 0, nullptr, &known))) continue;
        const bool same = _wcsicmp(known, p.c_str()) == 0;
        CoTaskMemFree(known);
        if (same) return kind;
    }
    return "folder";
}

std::string folderColor(const std::string& setting, const std::string& accent) {
    const std::string c = setting == "auto" || setting.empty() ? accent : setting;
    return c == "multicolor" || c == "blue" || c == "auto" ? std::string() : c;
}

std::wstring folder(const std::string& kind, const std::string& color, int px) {
    std::lock_guard<std::mutex> l(g_mutex);
    if (!g_styles[0].present) return {};
    // Третья выгрузка: folders\<цвет>\<вид> (цвета — через IconServices), folders\Default\<вид> — как рисует Finder
    std::vector<std::wstring> dirs;
    if (!color.empty()) dirs.push_back(g_root + L"\\folders\\" + widen(color) + L"\\" + widen(kind));
    dirs.push_back(g_root + L"\\folders\\Default\\" + widen(kind));
    // Первая выгрузка: Default\folders\<вид> («folder» там — «Библиотека», не обычная папка)
    if (kind != "folder") dirs.push_back(g_root + L"\\Default\\folders\\" + widen(kind));
    for (const std::wstring& d : dirs) {
        const std::wstring p = sized(d, px, sizesIn(d));
        if (!p.empty()) return p;
    }
    return {};
}

} // namespace tahoe::appleicons
