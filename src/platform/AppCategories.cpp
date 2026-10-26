#include "platform/AppCategories.h"
#include "core/Config.h"
#include "core/Json.h"
#include "core/Log.h"

#include <mutex>

namespace tahoe::appcategories {

namespace {

struct Rule {
    enum class Kind { Words, Package, Exe } kind = Kind::Words;
    std::vector<std::wstring> words; // слова правила (Words) — подряд в названии или другом имени
    std::wstring text;               // начало AUMID (Package) или имя exe без «.exe» (Exe)
};

struct Category {
    int index = 0; // место в порядке плашек
    std::vector<Rule> rules;
};

std::mutex g_mutex;
std::string g_signature;
std::vector<std::wstring> g_names{L"Другое"};
std::vector<Category> g_categories;

// Слова строки: буквы и цифры подряд, строчными («7-Zip File Manager» → 7, zip, file, manager)
std::vector<std::wstring> words(const std::wstring& s) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : s) {
        if (iswalnum(c)) {
            cur += (wchar_t)towlower(c);
        } else if (!cur.empty()) {
            out.push_back(std::move(cur));
            cur.clear();
        }
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    for (auto& w : out)
        for (auto& c : w)
            if (c == L'ё') c = L'е';
    return out;
}

bool hasRun(const std::vector<std::wstring>& text, const std::vector<std::wstring>& run) {
    if (run.empty() || run.size() > text.size()) return false;
    for (size_t i = 0; i + run.size() <= text.size(); ++i) {
        size_t k = 0;
        while (k < run.size() && text[i + k] == run[k]) ++k;
        if (k == run.size()) return true;
    }
    return false;
}

} // namespace

void load(const std::wstring& configDir) {
    bool ok = false;
    const std::string text = readFileUtf8(configDir + L"\\app-categories.json", &ok);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (ok && text == g_signature) return;
    g_signature = text;
    g_names.clear();
    g_categories.clear();
    std::string err;
    const Json j = ok ? Json::parse(text, &err) : Json();
    for (const Json& n : j["order"].items())
        if (n.isString() && !n.str().empty()) g_names.push_back(widen(n.str()));
    if (g_names.empty() || g_names.back() != L"Другое") g_names.push_back(L"Другое");
    for (const Json& c : j["categories"].items()) {
        const std::wstring name = widen(c["name"].str(""));
        const auto at = std::find(g_names.begin(), g_names.end(), name);
        if (name.empty() || at == g_names.end()) continue;
        Category cat;
        cat.index = (int)(at - g_names.begin());
        for (const Json& m : c["match"].items()) {
            if (!m.isString() || m.str().empty()) continue;
            const std::wstring s = toLower(widen(m.str()));
            Rule r;
            if (s.rfind(L"pkg:", 0) == 0) {
                r.kind = Rule::Kind::Package;
                r.text = s.substr(4);
            } else if (s.rfind(L"exe:", 0) == 0) {
                r.kind = Rule::Kind::Exe;
                r.text = s.substr(4);
            } else {
                r.words = words(s);
                if (r.words.empty()) continue;
            }
            cat.rules.push_back(std::move(r));
        }
        g_categories.push_back(std::move(cat));
    }
    if (!ok) TLOG("app categories: no config/app-categories.json");
}

const std::vector<std::wstring>& names() { return g_names; }

int of(const SearchItem& app) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const int other = (int)g_names.size() - 1;
    // Имена программы: название и другие имена (английское имя ярлыка, описание exe, имя пакета) словами; AUMID — целиком
    std::vector<std::vector<std::wstring>> names{words(app.title)};
    for (const std::wstring& a : app.aliases) names.push_back(words(a));
    std::wstring id = toLower(app.target.rfind(L"aumid:", 0) == 0 ? app.target.substr(6) : app.target);
    std::wstring exe;
    if (const size_t slash = id.find_last_of(L"\\/"); slash != std::wstring::npos) exe = id.substr(slash + 1);
    else exe = id;
    if (exe.size() > 4 && exe.compare(exe.size() - 4, 4, L".exe") == 0) exe.resize(exe.size() - 4);
    else exe.clear();
    for (const Category& c : g_categories)
        for (const Rule& r : c.rules) {
            switch (r.kind) {
            case Rule::Kind::Package:
                if (id.rfind(r.text, 0) == 0) return c.index;
                break;
            case Rule::Kind::Exe:
                if (!exe.empty() && exe == r.text) return c.index;
                break;
            case Rule::Kind::Words:
                for (const auto& n : names)
                    if (hasRun(n, r.words)) return c.index;
                break;
            }
        }
    return other;
}

} // namespace tahoe::appcategories
