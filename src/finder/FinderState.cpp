// Состояние окон Finder на диске (finder/FinderState.h)
#include "finder/FinderState.h"
#include "finder/FinderLink.h"
#include "platform/LocalPreview.h"
#include "core/Config.h"
#include "core/Json.h"

namespace tahoe::finder {

SessionState readSession(const std::wstring& path) {
    SessionState s;
    WIN32_FILE_ATTRIBUTE_DATA file{};
    if(!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&file) || !preview::present(file.dwFileAttributes) ||
       file.nFileSizeHigh || file.nFileSizeLow>1024*1024) return s;
    bool ok = false;
    const Json j = Json::parse(readFileUtf8(path, &ok));
    // Прежний файл (место одного окна {x, y, w, h}) или чужой — как будто его нет
    if (!ok || !j.isObject() || !j["windows"].isArray() || j["version"].num()!=1 || j["windows"].size()>kWindows || j["strikes"].size()>kWindows) return s;
    s.clean = j["clean"].boolean(true);
    for (const Json& w : j["windows"].items()) {
        const std::string folder = w["folder"].str("");
        if (folder.empty() || !w["w"].isNumber() || !w["h"].isNumber()) continue;
        SavedWindow sw;
        sw.folder = widen(folder);
        if(!validAddress(sw.folder) || sw.folder.starts_with(L"\\\\") ||
           !(std::abs(w["x"].num())<=100000 && std::abs(w["y"].num())<=100000 &&
             w["w"].num()>=0 && w["w"].num()<=32768 && w["h"].num()>=0 && w["h"].num()<=32768 &&
             w["scale"].num(1)>=.25 && w["scale"].num(1)<=6)) continue;
        sw.rect.left = (LONG)w["x"].num();
        sw.rect.top = (LONG)w["y"].num();
        sw.rect.right = sw.rect.left + (LONG)w["w"].num();
        sw.rect.bottom = sw.rect.top + (LONG)w["h"].num();
        sw.scale = (float)w["scale"].num(1);
        sw.settled = w["settled"].boolean(false);
        s.windows.push_back(std::move(sw));
    }
    for (const Json& k : j["strikes"].items()) {
        const std::string folder = k["folder"].str("");
        if(!(k["count"].num()>0 && k["count"].num()<=10)) continue;
        const int n = (int)k["count"].num(0);
        if (!folder.empty() && n > 0) s.strikes.emplace_back(widen(folder), n);
    }
    return s;
}

bool writeSession(const std::wstring& path, const SessionState& s) {
    if(s.windows.size()>kWindows || s.strikes.size()>kWindows) return false;
    Json j = Json::object();
    j.set("version", Json(1));
    j.set("clean", Json(s.clean));
    Json wins = Json::array();
    for (const SavedWindow& w : s.windows) {
        Json o = Json::object();
        o.set("folder", Json(narrow(w.folder)));
        o.set("x", Json((double)w.rect.left));
        o.set("y", Json((double)w.rect.top));
        o.set("w", Json((double)(w.rect.right - w.rect.left)));
        o.set("h", Json((double)(w.rect.bottom - w.rect.top)));
        o.set("scale", Json((double)w.scale));
        o.set("settled", Json(w.settled));
        wins.push(std::move(o));
    }
    j.set("windows", std::move(wins));
    Json strikes = Json::array();
    for (const auto& [folder, n] : s.strikes) {
        Json o = Json::object();
        o.set("folder", Json(narrow(folder)));
        o.set("count", Json(n));
        strikes.push(std::move(o));
    }
    j.set("strikes", std::move(strikes));
    return writeFileUtf8(path, j.dump(2));
}

} // namespace tahoe::finder
