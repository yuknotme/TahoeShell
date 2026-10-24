// Spotlight: панели режимов Tahoe — «Программы», «Файлы», «Действия», «Буфер обмена» (ui/Spotlight.h)
#include "ui/Spotlight.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "render/Draw2D.h"

#include <thread>

namespace tahoe {

namespace {

D2D1_COLOR_F col(Color c, float a) { return D2D1::ColorF(c.r, c.g, c.b, c.a * a); }

bool sameText(const std::wstring& a, const std::wstring& b) {
    return !a.empty() && CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE, a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), nullptr,
                                         nullptr, 0) == CSTR_EQUAL;
}

bool containsText(const std::wstring& text, const std::wstring& part) {
    return FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_FROMSTART | LINGUISTIC_IGNORECASE, text.c_str(), (int)text.size(), part.c_str(),
                           (int)part.size(), nullptr, nullptr, nullptr, 0) >= 0;
}

std::wstring fileStem(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    std::wstring f = slash == std::wstring::npos ? path : path.substr(slash + 1);
    const size_t dot = f.find_last_of(L'.');
    return dot == std::wstring::npos ? f : f.substr(0, dot);
}

std::wstring extensionOf(const std::wstring& path) {
    const size_t dot = path.find_last_of(L'.'), slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return {};
    return toLower(path.substr(dot));
}

// Папка файла — как её называет Проводник («Загрузки», «Рабочий стол»)
std::wstring folderName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    const std::wstring dir = path.substr(0, slash);
    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(dir.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) && sfi.szDisplayName[0]) return sfi.szDisplayName;
    const size_t up = dir.find_last_of(L"\\/");
    return up == std::wstring::npos ? dir : dir.substr(up + 1);
}

// Недавняя программа журнала запусков — та же, что в списке программ: по AUMID, названию, другим именам или имени exe
bool sameApp(const SearchItem& a, const RecentItem& r) {
    if (r.launch.rfind(L"aumid:", 0) == 0) return _wcsicmp(a.target.c_str(), r.launch.c_str()) == 0;
    if (sameText(a.title, r.name)) return true;
    const std::wstring stem = fileStem(r.launch);
    for (const std::wstring& alias : a.aliases)
        if (sameText(alias, r.name) || sameText(alias, stem)) return true;
    return false;
}

// Заголовок записи буфера: первая непустая строка, пробелы и табуляции — по одному
std::wstring firstLine(const std::wstring& s) {
    std::wstring out;
    bool space = false;
    for (wchar_t c : s) {
        if (c == L'\r' || c == L'\n') {
            if (!out.empty()) break;
            continue;
        }
        if (c == L'\t' || c == L' ' || c == 0xA0) {
            space = !out.empty();
            continue;
        }
        if (space) out += L' ';
        space = false;
        out += c;
        if (out.size() >= 200) break;
    }
    return out;
}

} // namespace

// ───────────────────────────── режим и данные ─────────────────────────────

void Spotlight::setMode(Mode m) {
    if (m == mode_) return;
    endQuickEdit(true); // набранные быстрые клавиши сохраняются, как при уходе фокуса
    const auto& t = env_.cfg->theme().spotlight;
    const auto& mo = env_.cfg->motion().spotlight;
    const Mode was = mode_;
    mode_ = m;
    hoverButton_ = pressButton_ = -1;
    chip_ = bsel_ = pressCell_ = copyHover_ = copyPressed_ = copied_ = -1;
    hoverMenu_ = pressMenu_ = pressEnable_ = false;
    scroll_.jumpTo(0);
    holdHover();
    modeFiles_.clear();
    modeFileGen_ = 0;
    modeFilesDone_ = false;
    blink_.restart();
    if (was == Mode::Clipboard) {
        // Содержимое журнала не держим дольше, чем оно на экране
        clips_.clear();
        clipThumbs_.clear();
    }
    query_.clear();
    quick_.clear();
    files_.clear();
    results_.clear();
    sel_ = 0;
    if (m == Mode::Search) {
        // Назад к строке поиска — пустой, как после Esc
        cells_.clear();
        sections_.clear();
        filter_.clear();
        edit_.set(L"");
        rebuild();
        buttons_.setTarget(buttonsTarget(), mo.buttons);
        updateHitRegion();
        invalidate();
        return;
    }
    // В режим: набранное в строке поиска становится фильтром его панели
    filter_ = edit_.text();
    if (m == Mode::Clipboard && clipboard_) clipboard_->refresh(); // журнал Windows отдаёт программе впереди — Spotlight впереди
    if (m == Mode::Files && search_ && !filter_.empty()) modeFileGen_ = search_->requestFiles(filter_);
    if (m == Mode::Actions) actionStates_.clear(); // переключатели — какие они сейчас
    rebuildBrowse();
    height_.setTarget(t.browseHeight, mo.expand);
    width_.setTarget(t.width, mo.expand);
    buttons_.setTarget(0, mo.buttons); // кнопки уходят в строку, строка раскрывается в панель
    updateHitRegion();
    invalidate();
}

void Spotlight::startRecent() {
    if (!notify_) return;
    const uint64_t gen = ++recentGen_;
    const HWND notify = notify_;
    recentAt_ = GetTickCount64();
    // Журнал запусков, ярлыки «Недавних» и программы документов — в своём потоке (оболочка отвечает не мгновенно)
    std::thread([gen, notify] {
        SetThreadDescription(GetCurrentThread(), L"TahoeShell Spotlight recent");
        const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        auto r = std::make_unique<SpotlightRecent>();
        r->generation = gen;
        r->lists = readRecentItems(12, 120, 0);
        for (const RecentItem& d : r->lists.docs) {
            r->docApps.push_back(defaultAppName(d.launch));
            r->docFolders.push_back(folderName(d.launch)); // оболочка (и сетевые папки) — не в потоке интерфейса
        }
        if (SUCCEEDED(co)) CoUninitialize();
        if (PostMessageW(notify, WM_APP_BROWSE, 0, reinterpret_cast<LPARAM>(r.get()))) r.release();
    }).detach();
}

void Spotlight::recentReady(std::unique_ptr<SpotlightRecent> recent) {
    if (!recent || recent->generation != recentGen_) return;
    recent_ = std::move(recent);
    for (size_t i = 0; i < recent_->lists.docs.size() && i < recent_->docApps.size(); ++i) {
        const std::wstring ext = extensionOf(recent_->lists.docs[i].launch);
        if (!ext.empty() && !recent_->docApps[i].empty()) extApps_[ext] = recent_->docApps[i];
    }
    if (mode_ == Mode::Apps || mode_ == Mode::Files) rebuildBrowse(true);
}

void Spotlight::clipboardReady() {
    if (!clipboard_ || mode_ != Mode::Clipboard || clipTest_) return;
    takeClips(clipboard_->items(), clipboard_->status());
}

void Spotlight::testSetRecent(std::unique_ptr<SpotlightRecent> r) {
    if (!r) return;
    r->generation = ++recentGen_; // ответ настоящего потока, если он ещё в пути, уже не примется
    recentReady(std::move(r));
}

void Spotlight::testSetClips(std::vector<ClipItem> clips, ClipboardHistory::Status status) {
    clipTest_ = true;
    takeClips(std::move(clips), status);
}

void Spotlight::takeClips(std::vector<ClipItem> items, ClipboardHistory::Status status) {
    clips_ = std::move(items);
    clipStatus_ = status;
    ++clipGen_;
    // Превью картинок — один раз на запись; пиксели после этого не нужны
    std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap>> thumbs;
    for (ClipItem& c : clips_) {
        if (c.thumb.empty()) continue;
        if (auto old = clipThumbs_.find(c.id); old != clipThumbs_.end()) {
            thumbs[c.id] = old->second;
        } else {
            ComPtr<ID2D1Bitmap> bmp;
            if (SUCCEEDED(env_.dev->d2d->CreateBitmap(D2D1::SizeU(c.thumbW, c.thumbH), c.thumb.data(), c.thumbW * 4,
                                                      D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                                      &bmp)))
                thumbs[c.id] = bmp;
        }
        c.thumb.clear();
        c.thumb.shrink_to_fit();
    }
    clipThumbs_ = std::move(thumbs);
    rebuildBrowse(true);
}

std::wstring Spotlight::appForFile(const std::wstring& path) {
    const std::wstring ext = extensionOf(path);
    if (ext.empty()) return {};
    if (auto it = extApps_.find(ext); it != extApps_.end()) return it->second;
    return extApps_[ext] = defaultAppName(path);
}

void Spotlight::computeChips() {
    chips_.clear();
    if (!recent_ || mode_ != Mode::Files) return;
    const auto& t = env_.cfg->theme().spotlight;
    // Программы недавних документов — чьих документов больше (при равенстве — чей документ свежее): ими и фильтруют
    std::vector<std::pair<std::wstring, int>> apps;
    for (const std::wstring& app : recent_->docApps) {
        if (app.empty()) continue;
        auto it = std::find_if(apps.begin(), apps.end(), [&](const auto& p) { return p.first == app; });
        if (it == apps.end()) apps.push_back({app, 1});
        else ++it->second;
    }
    if (apps.size() < 2) return; // одна программа — фильтровать нечего
    std::stable_sort(apps.begin(), apps.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    Font f = design().font(t.chipSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    const float avail = pt(t.width - 2 * t.browseInset), gap = pt(t.chipGap);
    // Плашки по ширине названия, но не уже chipMinWidth; сколько влезает в строку
    float x = pt(t.browseInset);
    for (const auto& [name, n] : apps) {
        const float w = std::max(pt(t.chipMinWidth), design().measureRaw(f, name) + pt(t.chipPadH) * 2);
        if (x + w > pt(t.browseInset) + avail) break;
        chips_.push_back(Chip{name, RectF{x, pt(t.barHeight + t.chipTop), w, pt(t.chipHeight)}});
        x += w + gap;
    }
    if (chips_.size() < 2) chips_.clear();
}

void Spotlight::rebuildBrowse(bool keepScroll) {
    const auto& t = env_.cfg->theme().spotlight;
    auto keyOf = [](const Cell& c) { return c.item.target + L"|" + std::to_wstring(c.clip); };
    const std::wstring selKey = bsel_ >= 0 && bsel_ < (int)cells_.size() ? keyOf(cells_[bsel_]) : std::wstring();
    const std::wstring quickKey = quickEditCell_ >= 0 && quickEditCell_ < (int)cells_.size() ? keyOf(cells_[quickEditCell_]) : std::wstring();
    quickEditCell_ = quickHover_ = -1;
    cells_.clear();
    sections_.clear();
    computeChips(); // плашки — только у «Файлов»
    auto begin = [&](std::wstring title) {
        Section s;
        s.title = std::move(title);
        s.first = (int)cells_.size();
        sections_.push_back(std::move(s));
    };
    auto add = [&](SearchItem it, std::wstring right = {}, int clip = -1) {
        Cell c;
        c.item = std::move(it);
        c.right = std::move(right);
        c.clip = clip;
        cells_.push_back(std::move(c));
        ++sections_.back().count;
    };
    switch (mode_) {
    case Mode::Apps: {
        std::vector<SearchItem> all = search_ ? search_->browseApps(filter_) : std::vector<SearchItem>{};
        if (filter_.empty() && recent_) {
            // Первый ряд — недавние программы (журнал запусков Windows), как «Предложения» у Mac; только те, что есть
            // в списке программ
            std::vector<SearchItem> rec;
            for (const RecentItem& r : recent_->lists.apps) {
                if ((int)rec.size() >= t.gridColumns) break;
                for (const SearchItem& a : all)
                    if (sameApp(a, r)) {
                        if (std::none_of(rec.begin(), rec.end(), [&](const SearchItem& x) { return x.target == a.target; })) rec.push_back(a);
                        break;
                    }
            }
            if (!rec.empty()) {
                begin(L"");
                for (SearchItem& a : rec) add(std::move(a));
            }
        }
        begin(L"");
        for (SearchItem& a : all) add(std::move(a));
        break;
    }
    case Mode::Files: {
        if (chip_ >= (int)chips_.size()) chip_ = -1;
        const std::wstring chipApp = chip_ >= 0 ? chips_[chip_].title : std::wstring();
        auto file = [&](SearchItem it) {
            it.icon = L"thumb:" + it.target; // превью (картинки, PDF, документы Office) или значок файла
            add(std::move(it));
        };
        if (!filter_.empty()) {
            // Набранное — поиск по всем файлам (индекс Windows), как у Mac
            begin(L"");
            for (const SearchItem& f : modeFiles_) {
                if (f.kind != SearchItem::Kind::File && f.kind != SearchItem::Kind::Folder) continue;
                if (!chipApp.empty() && appForFile(f.target) != chipApp) continue;
                file(f);
            }
        } else if (recent_) {
            begin(L"Недавние");
            const auto& docs = recent_->lists.docs;
            for (size_t i = 0; i < docs.size(); ++i) {
                if (!chipApp.empty() && (i >= recent_->docApps.size() || recent_->docApps[i] != chipApp)) continue;
                SearchItem it;
                it.kind = SearchItem::Kind::File;
                it.title = docs[i].name;
                it.target = docs[i].launch;
                if (i < recent_->docFolders.size()) it.subtitle = recent_->docFolders[i];
                file(std::move(it));
            }
        }
        break;
    }
    case Mode::Actions: {
        const std::vector<SearchItem> acts = search_ ? search_->browseActions(filter_) : std::vector<SearchItem>{};
        // Справа — включено ли (у переключателей Пункта управления), как на момент входа в режим
        auto state = [&](const SearchItem& a) -> std::wstring {
            if (!actionState) return {};
            auto it = actionStates_.find(a.target);
            const int st = it != actionStates_.end() ? it->second : (actionStates_[a.target] = actionState(a.target));
            return st == 1 ? L"Вкл." : st == 0 ? L"Выкл." : L"";
        };
        // Раздел — программа, которой принадлежит действие (как у Mac: «Часы», «Заметки»); у своих — «Система»
        auto group = [](const SearchItem& a) -> std::wstring {
            if (!a.subtitle.empty()) return a.subtitle;
            if (!a.detail.empty() && a.detail != L"Действие") return a.detail;
            return L"Система";
        };
        auto withGroup = [&](const SearchItem& a) {
            SearchItem it = a;
            it.subtitle = group(a);
            return it;
        };
        if (!filter_.empty()) {
            begin(L"");
            for (const SearchItem& a : acts) add(withGroup(a), state(a));
        } else {
            // «Предложения» — чаще и недавно выполняемые; пока их мало — то, что нужно чаще всего (у Mac — предложения Siri)
            std::vector<std::pair<double, const SearchItem*>> used;
            if (search_)
                for (const SearchItem& a : acts)
                    if (const double u = search_->usage(a.target); u > 0) used.push_back({u, &a});
            std::stable_sort(used.begin(), used.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            std::vector<const SearchItem*> sug;
            for (const auto& [u, a] : used)
                if (sug.size() < 5) sug.push_back(a);
            static const wchar_t* kDefaults[] = {L"lock", L"screenshot", L"control:appearance", L"control:focus", L"control:showDesktop"};
            for (const wchar_t* d : kDefaults) {
                if (sug.size() >= 5) break;
                for (const SearchItem& a : acts)
                    if (a.target == d && std::find(sug.begin(), sug.end(), &a) == sug.end()) sug.push_back(&a);
            }
            if (!sug.empty()) {
                begin(L"Предложения");
                for (const SearchItem* a : sug) add(withGroup(*a), state(*a));
            }
            // Остальные — разделами по программе, в порядке каталога
            std::vector<std::wstring> groups;
            for (const SearchItem& a : acts)
                if (std::find(groups.begin(), groups.end(), group(a)) == groups.end()) groups.push_back(group(a));
            for (const std::wstring& g : groups) {
                begin(g);
                for (const SearchItem& a : acts)
                    if (group(a) == g) add(withGroup(a), state(a));
            }
        }
        break;
    }
    case Mode::Clipboard: {
        begin(L"");
        for (size_t i = 0; i < clips_.size(); ++i) {
            const ClipItem& c = clips_[i];
            if (!filter_.empty() && !containsText(c.text, filter_)) continue;
            SearchItem it;
            it.kind = SearchItem::Kind::File;
            it.target = c.id;
            switch (c.kind) {
            case ClipItem::Kind::Image: it.title = lang::tr(L"Изображение"); break;
            case ClipItem::Kind::Files:
                it.title = c.text;
                if (!c.path.empty()) it.icon = L"thumb:" + c.path;
                break;
            case ClipItem::Kind::Link:
                it.title = firstLine(c.text);
                it.icon = L"ext:.url";
                break;
            default:
                it.title = firstLine(c.text);
                it.icon = L"ext:.txt";
                break;
            }
            it.subtitle = clipSubtitle(c);
            add(std::move(it), {}, (int)i);
        }
        break;
    }
    default: break;
    }
    std::erase_if(sections_, [](const Section& s) { return s.count == 0; });
    bsel_ = -1;
    for (size_t i = 0; i < cells_.size(); ++i) {
        if (!selKey.empty() && keyOf(cells_[i]) == selKey) bsel_ = (int)i;
        if (!quickKey.empty() && keyOf(cells_[i]) == quickKey) quickEditCell_ = (int)i;
    }
    // Набрали — первое подходящее выбрано сразу: ↩ его и откроет
    if (bsel_ < 0 && !filter_.empty() && !cells_.empty()) bsel_ = 0;
    layoutBrowse();
    if (!keepScroll) {
        scroll_.jumpTo(0);
        holdHover();
    }
    invalidate();
}

std::wstring Spotlight::clipSubtitle(const ClipItem& c) const {
    std::wstring kind;
    switch (c.kind) {
    case ClipItem::Kind::Text: kind = lang::tr(L"Текст"); break;
    case ClipItem::Kind::Link: kind = lang::tr(L"Ссылка"); break;
    case ClipItem::Kind::Image: kind = c.format.empty() ? lang::tr(L"Изображение") : lang::trf(L"Изображение {0}", {c.format}); break;
    case ClipItem::Kind::Files: kind = c.files > 1 ? lang::plural(c.files, L"файл", L"файла", L"файлов", L"file", L"files") : lang::tr(L"Файл"); break;
    default: break;
    }
    // Когда скопировано: сегодня — время, раньше — дата и время («Скопировано 8:17», как «Copied 8:17 AM» у Mac)
    std::wstring when;
    FILETIME utc{(DWORD)c.time, (DWORD)(c.time >> 32)}, local{};
    SYSTEMTIME st{}, now{};
    if (c.time && FileTimeToLocalFileTime(&utc, &local) && FileTimeToSystemTime(&local, &st)) {
        GetLocalTime(&now);
        wchar_t buf[64] = {};
        if (st.wYear != now.wYear || st.wMonth != now.wMonth || st.wDay != now.wDay) {
            if (GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, buf, (int)std::size(buf), nullptr)) when = std::wstring(buf) + L" ";
        }
        if (GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, buf, (int)std::size(buf))) when += buf;
    }
    std::wstring out = kind;
    if (!when.empty()) out += (out.empty() ? L"" : L" · ") + lang::tr(L"Скопировано") + L" " + when;
    return out;
}

// ───────────────────────────── раскладка ─────────────────────────────

bool Spotlight::gridLayout() const { return (mode_ == Mode::Apps && !appsList_) || (mode_ == Mode::Files && !filesList_); }

float Spotlight::browseTop(const RectF& r) const {
    const auto& t = env_.cfg->theme().spotlight;
    return r.y + pt(t.barHeight) + (!chips_.empty() && mode_ == Mode::Files ? pt(t.chipTop + t.chipHeight) : 0.0f);
}

void Spotlight::layoutBrowse() {
    const auto& t = env_.cfg->theme().spotlight;
    const float W = pt(t.width);
    float y = 0;
    if (gridLayout()) {
        // Сетка: колонки по (ширина − 2·поле) / 5; раздел — заголовок (если есть) и ряды; между разделами — линия
        const bool files = mode_ == Mode::Files;
        const int cols = t.gridColumns;
        const float colW = (W - 2 * pt(t.gridInset)) / (float)cols;
        const float rowH = pt(files ? t.fileRow : t.appRow);
        y = pt(t.contentTop);
        for (size_t s = 0; s < sections_.size(); ++s) {
            Section& sec = sections_[s];
            sec.line = -1;
            if (s > 0) {
                y += pt(files ? t.fileSepAbove : t.appSepAbove);
                sec.line = y;
                y += pt(files ? t.fileSepBelow : t.appSepBelow);
            }
            sec.top = y;
            if (!sec.title.empty()) y += pt(t.sectionHeight);
            for (int k = 0; k < sec.count; ++k)
                cells_[sec.first + k].rect = RectF{pt(t.gridInset) + (float)(k % cols) * colW, y + (float)(k / cols) * rowH, colW, rowH};
            y += (float)((sec.count + cols - 1) / cols) * rowH;
        }
    } else {
        // Список: строки по 56; заголовок раздела — строка с линией внизу; раздел без заголовка — отделён линией
        const float rowH = pt(t.listRow);
        for (size_t s = 0; s < sections_.size(); ++s) {
            Section& sec = sections_[s];
            sec.top = y;
            sec.line = -1;
            if (!sec.title.empty()) {
                y += pt(t.listHeader);
                sec.line = y;
            } else if (s > 0) {
                y += pt(t.appSepAbove);
                sec.line = y;
                y += pt(t.appSepAbove);
            }
            for (int k = 0; k < sec.count; ++k) cells_[sec.first + k].rect = RectF{0, y + (float)k * rowH, W, rowH};
            y += (float)sec.count * rowH;
        }
    }
    contentH_ = y + pt(t.listPad);
    const RectF r = panelRect(1.0f);
    scroll_.setMax(contentH_ - (r.y + pt(t.browseHeight) - browseTop(r)));
}

// ───────────────────────────── рисование ─────────────────────────────

void Spotlight::drawBrowse(ID2D1DeviceContext* d2d, const RectF& r, float a) {
    const auto& t = env_.cfg->theme().spotlight;
    const Palette& pal = env_.cfg->palette();
    const float barH = pt(t.barHeight);
    // Содержимое проявляется по мере раскрытия панели
    const float reveal = std::clamp((r.h - barH) / std::max(1.0f, pt(t.browseHeight) - barH), 0.0f, 1.0f) * a;
    if (reveal <= 0.002f) return;
    const float hair = std::max(1.0f, scale());
    brush_->SetColor(col(pal.quaternaryLabel, reveal));
    d2d->FillRectangle(D2D1::RectF(r.x + pt(t.browseInset), r.y + barH - hair * 0.5f, r.right() - pt(t.browseInset), r.y + barH + hair * 0.5f),
                       brush_.Get());
    d2d->PushAxisAlignedClip(D2D1::RectF(r.x, r.y + barH + hair * 0.5f, r.right(), r.bottom()), D2D1_ANTIALIAS_MODE_ALIASED);
    // Плашки-фильтры: белые поверх стекла, выбранная — цвета акцента
    Font cf = design().font(t.chipSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    for (size_t i = 0; i < chips_.size(); ++i) {
        const Chip& c = chips_[i];
        const D2D1_RECT_F cr = D2D1::RectF(r.x + c.rect.x, r.y + c.rect.y, r.x + c.rect.right(), r.y + c.rect.bottom());
        const bool on = (int)i == chip_;
        const Color fill = on ? pal.tint : Color{1, 1, 1, env_.cfg->isDark() ? t.chipAlphaDark : t.chipAlpha};
        brush_->SetColor(col(fill, reveal));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(cr, pt(t.chipRadius), pt(t.chipRadius)), brush_.Get());
        brush_->SetColor(on ? D2D1::ColorF(1, 1, 1, reveal) : col(env_.cfg->isDark() ? pal.secondaryLabel : pal.tertiaryLabel, reveal));
        design().drawTextRaw(d2d, cf, c.title, cr, brush_.Get());
    }
    // Прокручиваемая область: разделы и элементы
    const float top = browseTop(r);
    d2d->PushAxisAlignedClip(D2D1::RectF(r.x, top, r.right(), r.bottom()), D2D1_ANTIALIAS_MODE_ALIASED);
    const float dy = top - scroll_.value();
    const bool grid = gridLayout();
    // Линия между разделами сетки «Программ» — во всю ширину панели, остальные — с полями (как у Mac)
    const float lineInset = pt(grid && mode_ == Mode::Apps ? t.appSepInset : t.browseInset);
    for (const Section& s : sections_) {
        if (s.line >= 0) {
            const float y = dy + s.line;
            brush_->SetColor(col(pal.quaternaryLabel, reveal));
            d2d->FillRectangle(D2D1::RectF(r.x + lineInset, y - hair * 0.5f, r.right() - lineInset, y + hair * 0.5f), brush_.Get());
        }
        if (!s.title.empty()) {
            const float cy = dy + s.top + (grid ? pt(t.sectionHeight) * 0.5f : pt(t.listHeaderY));
            textMid(d2d, s.title, t.sectionSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, r.x + pt(t.browseInset), cy, r.w - pt(t.browseInset) * 2,
                    col(pal.label, reveal));
        }
    }
    for (size_t i = 0; i < cells_.size(); ++i) {
        const Cell& c = cells_[i];
        const float y = dy + c.rect.y;
        if (y + c.rect.h < top || y > r.bottom()) continue; // только видимые — значки грузятся только им
        drawCell(d2d, c, (int)i, r.x, dy, reveal);
    }
    if (cells_.empty()) drawMessage(d2d, r, top, reveal);
    d2d->PopAxisAlignedClip();
    d2d->PopAxisAlignedClip();
}

void Spotlight::drawCell(ID2D1DeviceContext* d2d, const Cell& c, int index, float x0, float dy, float a) {
    const auto& t = env_.cfg->theme().spotlight;
    const Palette& pal = env_.cfg->palette();
    const RectF r{x0 + c.rect.x, dy + c.rect.y, c.rect.w, c.rect.h};
    Color selColor = pal.label;
    selColor.a = t.selectionAlpha;
    const float hair = std::max(1.0f, scale());
    // Картинка в квадрате size × size по центру (cx, cy). Превью (framed) — как у Finder: скруглённые углы и мягкая тень
    // вниз, без рамки
    auto picture = [&](ID2D1Bitmap* bmp, bool framed, float cx, float cy, float size) {
        const D2D1_SIZE_F sz = bmp->GetSize();
        const float k = std::min(size / std::max(1.0f, sz.width), size / std::max(1.0f, sz.height));
        const float w = sz.width * k, h = sz.height * k;
        const D2D1_RECT_F ir = D2D1::RectF(cx - w * 0.5f, cy - h * 0.5f, cx + w * 0.5f, cy + h * 0.5f);
        if (!framed) {
            d2d->DrawBitmap(bmp, ir, a, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            return;
        }
        const float rad = std::min(pt(t.thumbRadius) * std::min(1.0f, size / pt(t.thumbSize) * 2), std::min(w, h) * 0.5f);
        for (int i = 1; i <= 3; ++i) { // тень: три слоя, шире и прозрачнее
            const float g = hair * 0.5f * (float)i;
            brush_->SetColor(D2D1::ColorF(0, 0, 0, t.thumbShadow / 3 * a));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ir.left - g, ir.top - g + hair, ir.right + g, ir.bottom + g + hair), rad + g, rad + g),
                                      brush_.Get());
        }
        ComPtr<ID2D1BitmapBrush1> bb;
        if (SUCCEEDED(d2d->CreateBitmapBrush(bmp,
                                             D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                                                          D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC),
                                             D2D1::BrushProperties(a), &bb))) {
            bb->SetTransform(D2D1::Matrix3x2F::Scale(w / sz.width, h / sz.height) * D2D1::Matrix3x2F::Translation(ir.left, ir.top));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(ir, rad, rad), bb.Get());
        } else {
            d2d->DrawBitmap(bmp, ir, a, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        }
    };
    // Имена программ Windows и файлов, содержимое буфера — как есть (не через таблицу перевода)
    const bool raw = c.item.system || mode_ == Mode::Files || mode_ == Mode::Clipboard;
    if (gridLayout()) {
        const bool files = mode_ == Mode::Files;
        const float iconY = r.y + pt(files ? t.thumbY : t.appIconY);
        const float isz = pt(files ? t.thumbSize : t.appIcon);
        const float labelY = r.y + pt(files ? t.fileLabelY : t.appLabelY);
        if (index == bsel_) {
            // Выделение — плашка вокруг значка и подписи
            const float top = iconY - isz * 0.5f - pt(6);
            const float bottom = labelY + pt(files ? t.fileLabelLine + 10 : 12);
            const float rad = pt(t.selectionRadius);
            brush_->SetColor(col(selColor, a));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + pt(4), top, r.right() - pt(4), bottom), rad, rad), brush_.Get());
        }
        bool framed = false;
        if (ID2D1Bitmap* bmp = iconFor(c.item, files ? t.thumbSize : t.appIcon, &framed)) picture(bmp, files && framed, r.cx(), iconY, isz);
        if (!files) {
            textMid(d2d, c.item.title, t.appLabelSize, DWRITE_FONT_WEIGHT_REGULAR, r.x + pt(4), labelY, r.w - pt(8), col(pal.label, a), TextAlign::Center,
                    c.item.system);
            return;
        }
        // Имя файла — до двух строк по центру, длинное — с многоточием
        const float lineH = pt(t.fileLabelLine);
        if (!label2_ || label2Size_ != pt(t.fileLabelSize)) {
            label2Size_ = pt(t.fileLabelSize);
            label2_ = makeTextFormat(env_.dev->dwrite.Get(), env_.cfg->theme().typography.textFamilies, label2Size_);
            if (label2_) {
                label2_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                label2_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
                label2_->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
                label2_->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lineH, lineH * 0.78f);
                ComPtr<IDWriteInlineObject> dots;
                env_.dev->dwrite->CreateEllipsisTrimmingSign(label2_.Get(), &dots);
                DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                label2_->SetTrimming(&trim, dots.Get());
            }
        }
        if (label2_) {
            brush_->SetColor(col(pal.label, a));
            const float w = r.w - pt(12);
            ComPtr<IDWriteTextLayout> lay;
            if (SUCCEEDED(env_.dev->dwrite->CreateTextLayout(c.item.title.c_str(), (UINT32)c.item.title.size(), label2_.Get(), w, lineH * 2, &lay)))
                d2d->DrawTextLayout(D2D1::Point2F(r.x + pt(6), labelY - lineH * 0.5f), lay.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        return;
    }
    // Строка списка
    if (index == bsel_) {
        const float rad = pt(t.selectionRadius);
        brush_->SetColor(col(selColor, a));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + pt(t.selectionInset), r.y, r.right() - pt(t.selectionInset), r.bottom()), rad, rad),
                                  brush_.Get());
    }
    const float cy = r.cy();
    const float isz = pt(t.listIcon), icx = r.x + pt(t.listIconX);
    ID2D1Bitmap* bmp = nullptr;
    bool framed = false;
    if (c.clip >= 0 && c.clip < (int)clips_.size())
        if (auto f = clipThumbs_.find(clips_[c.clip].id); f != clipThumbs_.end()) {
            bmp = f->second.Get();
            framed = true;
        }
    if (!bmp) bmp = iconFor(c.item, t.listIcon, &framed);
    if (bmp) {
        picture(bmp, framed && (mode_ == Mode::Files || mode_ == Mode::Clipboard), icx, cy, isz);
    } else if (!c.item.symbol.empty()) {
        // Нет значка Mac — символ в сером сквиркле, как в результатах поиска
        brush_->SetColor(col(pal.gray, a));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(icx - isz * 0.45f, cy - isz * 0.45f, icx + isz * 0.45f, cy + isz * 0.45f), isz * 0.22f,
                                                    isz * 0.22f),
                                  brush_.Get());
        brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
        design().drawSymbol(d2d, c.item.symbol, D2D1::Point2F(icx, cy), isz * 0.5f, brush_.Get(), DWRITE_FONT_WEIGHT_MEDIUM);
    }
    const float tx = r.x + pt(t.listTextX);
    float right = r.right() - pt(t.browseInset);
    if (mode_ == Mode::Clipboard) {
        // Кнопка «скопировать»: серый круг; только что нажатая — с галочкой
        const D2D1_POINT_2F bc = D2D1::Point2F(r.right() - pt(t.copyButtonRight), cy);
        Color fill = pal.label;
        fill.a = t.copyAlpha * (copyPressed_ == index ? 2.0f : copyHover_ == index ? 1.5f : 1.0f);
        brush_->SetColor(col(fill, a));
        d2d->FillEllipse(D2D1::Ellipse(bc, pt(t.copyButton) * 0.5f, pt(t.copyButton) * 0.5f), brush_.Get());
        brush_->SetColor(col(pal.label, a));
        design().drawSymbol(d2d, copied_ == index ? "checkmark" : "doc.on.doc.fill", bc, pt(t.copyIcon), brush_.Get(), DWRITE_FONT_WEIGHT_MEDIUM);
        right = bc.x - pt(t.copyButton) * 0.5f - pt(12);
    }
    if (mode_ == Mode::Actions) {
        // «Добавить быстрые клавиши» (или уже заданные клавиши; при наборе — поле с курсором) [≈ ms-spotlight-actions]
        const float qw = quickWidth(index), qh = pt(t.quickKeysHeight), qr = pt(t.quickKeysRadius);
        const RectF q{r.right() - pt(t.browseInset) - qw, cy - qh * 0.5f, qw, qh};
        const bool editing = index == quickEditCell_;
        Color fill = pal.label;
        fill.a = t.quickKeysAlpha * (editing ? 0.5f : quickHover_ == index ? 1.6f : 1.0f);
        brush_->SetColor(col(fill, a));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(q), qr, qr), brush_.Get());
        const Font qf = design().font(t.quickKeysSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
        auto keys = quickKeys_.find(c.item.target);
        if (editing) {
            brush_->SetColor(col(pal.tint, a));
            d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(q), qr, qr), brush_.Get(), std::max(1.0f, pt(1.5f)));
            TextEdit::Style st;
            st.text = col(pal.label, a);
            st.selection = col(pal.textSelection, a);
            st.caret = col(pal.tint, a);
            st.caretWidth = std::max(1.0f, pt(1.5f));
            st.caretTop = q.y + pt(3);
            st.caretBottom = q.bottom() - pt(3);
            st.focused = isOpen();
            st.caretOn = blink_.on();
            const Font lf = design().font(t.quickKeysSize, scale());
            quickEdit_.draw(d2d, brush_.Get(), lf, RectF{q.x + pt(t.quickKeysPadH), q.y, q.w - pt(t.quickKeysPadH) * 2, q.h}, st);
        } else if (keys != quickKeys_.end()) {
            brush_->SetColor(col(pal.label, a));
            design().drawTextRaw(d2d, qf, keys->second, toD2D(q), brush_.Get());
        } else {
            brush_->SetColor(col(pal.tertiaryLabel, a));
            design().drawText(d2d, qf, L"Добавить быстрые клавиши", toD2D(q), brush_.Get());
        }
        right = q.x - pt(12);
    }
    const float maxW = right - tx;
    if (c.item.subtitle.empty()) {
        textMid(d2d, c.item.title, t.listTitleSize, DWRITE_FONT_WEIGHT_REGULAR, tx, cy, maxW, col(pal.label, a), TextAlign::Leading, raw);
    } else {
        textMid(d2d, c.item.title, t.listTitleSize, DWRITE_FONT_WEIGHT_REGULAR, tx, cy + pt(t.listTitleY), maxW, col(pal.label, a), TextAlign::Leading, raw);
        const float sw = textMid(d2d, c.item.subtitle, t.listSubtitleSize, DWRITE_FONT_WEIGHT_REGULAR, tx, cy + pt(t.listSubtitleY), maxW,
                                 col(pal.secondaryLabel, a), TextAlign::Leading, raw);
        // У переключателя после программы — включён ли он: «Экран и яркость · Вкл.»
        if (!c.right.empty() && sw < maxW)
            textMid(d2d, L" · " + lang::tr(c.right), t.listSubtitleSize, DWRITE_FONT_WEIGHT_REGULAR, tx + sw, cy + pt(t.listSubtitleY), maxW - sw,
                    col(pal.secondaryLabel, a), TextAlign::Leading, true);
    }
}

RectF Spotlight::enableButtonRect() const {
    const auto& pn = env_.cfg->theme().panel;
    const RectF r = panelRect(1.0f);
    const float top = browseTop(r);
    Font f = design().font(pn.buttonSize, scale(), DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
    const float w = design().measure(f, L"Включить…") + pt(pn.buttonPadH) * 2, h = pt(pn.buttonHeight);
    const float y = top + (r.y + pt(env_.cfg->theme().spotlight.browseHeight) - top) * 0.4f + pt(22);
    return RectF{r.cx() - w * 0.5f, y, w, h};
}

void Spotlight::drawMessage(ID2D1DeviceContext* d2d, const RectF& r, float top, float a) {
    const Palette& pal = env_.cfg->palette();
    const auto& pn = env_.cfg->theme().panel;
    std::wstring msg;
    bool enable = false;
    switch (mode_) {
    case Mode::Apps: msg = filter_.empty() ? L"" : L"Ничего не найдено"; break;
    case Mode::Files:
        if (!filter_.empty()) msg = modeFilesDone_ ? L"Ничего не найдено" : L"";
        else if (recent_) msg = L"Нет недавних документов";
        break;
    case Mode::Actions: msg = L"Ничего не найдено"; break;
    case Mode::Clipboard:
        switch (clipStatus_) {
        case ClipboardHistory::Status::Disabled:
            // Журнал выключен — «Включить…» ведёт в Системные настройки → Spotlight → «Результаты из буфера обмена»
            msg = L"Журнал буфера обмена выключен";
            enable = true;
            break;
        case ClipboardHistory::Status::Denied: msg = L"Windows не дала прочитать журнал буфера обмена"; break;
        case ClipboardHistory::Status::Ok: msg = filter_.empty() ? L"Журнал буфера обмена пуст" : L"Ничего не найдено"; break;
        default: break;
        }
        break;
    default: break;
    }
    if (msg.empty()) return;
    const float bottom = r.y + pt(env_.cfg->theme().spotlight.browseHeight);
    const float cy = top + (bottom - top) * 0.4f;
    textMid(d2d, msg, 15, DWRITE_FONT_WEIGHT_REGULAR, r.x + pt(20), cy, r.w - pt(40), col(pal.secondaryLabel, a), TextAlign::Center);
    if (!enable) return;
    const RectF b = enableButtonRect();
    Color fill = pal.label;
    fill.a = pressEnable_ ? pn.pressAlpha : pn.buttonFillAlpha;
    brush_->SetColor(col(fill, a));
    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(b), b.h * 0.5f, b.h * 0.5f), brush_.Get());
    brush_->SetColor(col(pal.label, a));
    design().drawText(d2d, design().font(pn.buttonSize, scale(), DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center), L"Включить…", toD2D(b), brush_.Get());
}

// ───────────────────────────── мышь и клавиатура ─────────────────────────────

int Spotlight::cellAt(POINT p) const {
    const RectF r = panelRect(1.0f);
    const float top = browseTop(r);
    if ((float)p.y < top || (float)p.y >= r.bottom() || (float)p.x < r.x || (float)p.x >= r.right()) return -1;
    const float x = (float)p.x - r.x, y = (float)p.y - top + scroll_.value();
    for (size_t i = 0; i < cells_.size(); ++i)
        if (cells_[i].rect.contains(x, y)) return (int)i;
    return -1;
}

int Spotlight::chipAt(POINT p) const {
    const RectF r = panelRect(1.0f);
    for (size_t i = 0; i < chips_.size(); ++i)
        if (chips_[i].rect.contains((float)p.x - r.x, (float)p.y - r.y)) return (int)i;
    return -1;
}

bool Spotlight::onMenuButton(POINT p) const {
    if (mode_ != Mode::Apps && mode_ != Mode::Files && mode_ != Mode::Clipboard) return false;
    const auto& t = env_.cfg->theme().spotlight;
    const RectF r = panelRect(1.0f);
    const float cx = r.right() - pt(t.menuButtonRight);
    return std::abs((float)p.x - cx) <= pt(t.menuButton) * 0.5f + pt(6) && (float)p.y >= r.y && (float)p.y < r.y + pt(t.barHeight);
}

bool Spotlight::onCopyButton(POINT p, int cell) const {
    if (mode_ != Mode::Clipboard || cell < 0 || cell >= (int)cells_.size()) return false;
    const auto& t = env_.cfg->theme().spotlight;
    const RectF r = panelRect(1.0f);
    const float cx = r.right() - pt(t.copyButtonRight);
    const float cy = browseTop(r) - scroll_.value() + cells_[cell].rect.cy();
    const float dx = (float)p.x - cx, dy = (float)p.y - cy, rr = pt(t.copyButton) * 0.5f + pt(2);
    return dx * dx + dy * dy <= rr * rr;
}

bool Spotlight::onEnableButton(POINT p) const {
    return mode_ == Mode::Clipboard && clipStatus_ == ClipboardHistory::Status::Disabled && cells_.empty() &&
           enableButtonRect().contains((float)p.x, (float)p.y);
}

bool Spotlight::browseMouse(UINT msg, POINT p) {
    switch (msg) {
    case WM_MOUSELEAVE:
        if (hoverMenu_ || copyHover_ >= 0) {
            hoverMenu_ = false;
            copyHover_ = -1;
            invalidate();
        }
        return true;
    case WM_MOUSEMOVE: {
        const bool menu = onMenuButton(p);
        const int cell = cellAt(p);
        const int copy = onCopyButton(p, cell) ? cell : -1;
        const int quick = mode_ == Mode::Actions && cell >= 0 && quickRect(cell).contains((float)p.x, (float)p.y) ? cell : -1;
        bool changed = menu != hoverMenu_ || copy != copyHover_ || quick != quickHover_;
        hoverMenu_ = menu;
        copyHover_ = copy;
        quickHover_ = quick;
        if (cell >= 0 && cell != bsel_) { // выделение идёт за курсором, как в результатах поиска
            bsel_ = cell;
            changed = true;
        }
        if (changed) invalidate();
        return true;
    }
    case WM_LBUTTONDOWN: {
        // Плашка быстрых клавиш — набрать их; щелчок мимо поля — набранное сохраняется
        if (mode_ == Mode::Actions) {
            const int cell = cellAt(p);
            if (cell >= 0 && quickRect(cell).contains((float)p.x, (float)p.y)) {
                if (cell != quickEditCell_) {
                    endQuickEdit(true);
                    beginQuickEdit(cell);
                }
                return true;
            }
        }
        endQuickEdit(true);
        if (onMenuButton(p)) {
            // Меню «···» открывается на нажатии, как всплывающие меню Mac
            pressMenu_ = true;
            invalidate();
            showModeMenu();
            pressMenu_ = false;
            return true;
        }
        if (onEnableButton(p)) {
            pressEnable_ = true;
            invalidate();
            return true;
        }
        if (const int c = chipAt(p); c >= 0) {
            chip_ = chip_ == c ? -1 : c; // ещё раз по выбранной — снова все
            bsel_ = -1;
            rebuildBrowse();
            return true;
        }
        pressCell_ = cellAt(p);
        copyPressed_ = onCopyButton(p, pressCell_) ? pressCell_ : -1;
        invalidate();
        return true;
    }
    case WM_LBUTTONUP: {
        if (pressEnable_) {
            pressEnable_ = false;
            if (onEnableButton(p)) {
                // Как у Mac: «Результаты из буфера обмена» включают в Системных настройках → Spotlight
                hide(true);
                openSettingsApp(L"spotlight");
            }
            invalidate();
            return true;
        }
        const int cell = cellAt(p);
        const int pressed = pressCell_, copyPressed = copyPressed_;
        pressCell_ = copyPressed_ = -1;
        if (copyPressed >= 0) {
            // Кнопка «скопировать»: запись — в буфер, Spotlight остаётся открытым
            if (cell == copyPressed && onCopyButton(p, cell) && clipboard_ && cells_[cell].clip >= 0 && cells_[cell].clip < (int)clips_.size()) {
                clipboard_->copy(clips_[cells_[cell].clip].id);
                copied_ = cell;
            }
            invalidate();
            return true;
        }
        if (cell >= 0 && cell == pressed) openCell(cell);
        invalidate();
        return true;
    }
    case WM_MOUSEWHEEL: {
        const RectF r = panelRect(1.0f);
        const float visible = r.y + pt(env_.cfg->theme().spotlight.browseHeight) - browseTop(r);
        scroll_.setMax(contentH_ - visible);
        if (scroll_.scrollBy(wheelPixels(p.x, pt(env_.cfg->theme().scrollLine), visible * 0.9f), env_.cfg->motion().scroll)) invalidate();
        return true;
    }
    }
    return false;
}

void Spotlight::moveSelection(int dx, int dy) {
    if (cells_.empty()) return;
    const int n = (int)cells_.size();
    if (bsel_ < 0) {
        bsel_ = 0;
    } else if (dx) {
        bsel_ = std::clamp(bsel_ + dx, 0, n - 1);
    } else if (gridLayout()) {
        // Ряд выше или ниже — ближайший по горизонтали значок (ряды бывают неполными, между разделами — линии)
        const RectF c = cells_[bsel_].rect;
        int best = -1;
        float bestRow = 0, bestDx = 0;
        for (int i = 0; i < n; ++i) {
            const RectF& o = cells_[i].rect;
            if (dy > 0 ? o.y <= c.y + 1 : o.y >= c.y - 1) continue;
            const float row = std::abs(o.y - c.y), ddx = std::abs(o.cx() - c.cx());
            if (best < 0 || row < bestRow - 1 || (std::abs(row - bestRow) <= 1 && ddx < bestDx)) {
                best = i;
                bestRow = row;
                bestDx = ddx;
            }
        }
        if (best >= 0) bsel_ = best;
    } else {
        bsel_ = std::clamp(bsel_ + dy, 0, n - 1);
    }
    ensureVisible(bsel_);
    invalidate();
}

void Spotlight::ensureVisible(int index) {
    if (index < 0 || index >= (int)cells_.size()) return;
    const auto& t = env_.cfg->theme().spotlight;
    const RectF r = panelRect(1.0f);
    const float visible = r.y + pt(t.browseHeight) - browseTop(r);
    scroll_.setMax(contentH_ - visible);
    float top = cells_[index].rect.y;
    for (const Section& s : sections_)
        if (s.first == index) top = s.top; // первый в разделе — вместе с заголовком
    if (index == 0) top = 0;
    const float bottom = cells_[index].rect.bottom();
    const float pad = pt(8);
    float target = scroll_.target();
    if (top - pad < target) target = std::max(0.0f, top - pad);
    else if (bottom + pad > target + visible) target = bottom + pad - visible;
    if (target != scroll_.target()) scroll_.scrollBy(target - scroll_.target(), env_.cfg->motion().scroll);
}

void Spotlight::openCell(int index) {
    if (index < 0 || index >= (int)cells_.size()) return;
    const Cell c = cells_[index];
    hide(true);
    if (mode_ == Mode::Clipboard) {
        // Запись — снова в буфер обмена: вставить её можно сразу (Ctrl+V)
        if (clipboard_ && c.clip >= 0 && c.clip < (int)clips_.size()) clipboard_->copy(clips_[c.clip].id);
        return;
    }
    open(c.item);
}

void Spotlight::revealCell(int index) {
    if (index < 0 || index >= (int)cells_.size() || mode_ == Mode::Clipboard) return;
    const SearchItem it = cells_[index].item;
    const std::wstring& p = it.target;
    const bool onDisk = p.size() > 2 && ((p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) || (p[0] == L'\\' && p[1] == L'\\'));
    if (!onDisk) return;
    hide(true);
    if (search_) search_->noteLaunch(it);
    revealInExplorer(p);
}

void Spotlight::showModeMenu() {
    if (!onMenu) return;
    std::vector<MenuItem> items;
    if (mode_ == Mode::Apps || mode_ == Mode::Files) {
        // Вид панели — значки или список, как у Mac; выбор запоминается
        const bool list = mode_ == Mode::Apps ? appsList_ : filesList_;
        MenuItem icons;
        icons.title = L"Значки";
        icons.checked = !list;
        icons.action = [this] { setListView(false); };
        MenuItem rows;
        rows.title = L"Список";
        rows.checked = list;
        rows.action = [this] { setListView(true); };
        items.push_back(std::move(icons));
        items.push_back(std::move(rows));
    } else if (mode_ == Mode::Clipboard) {
        MenuItem settings;
        settings.title = L"Настройки буфера обмена…";
        settings.action = [this] {
            hide(true);
            openSettingsApp(L"spotlight");
        };
        items.push_back(std::move(settings));
    }
    if (items.empty()) return;
    const auto& t = env_.cfg->theme().spotlight;
    const RectF r = panelRect(1.0f);
    const RECT& cr = contentRect();
    // Под «···», левым краем — по левому краю кнопки
    const POINT anchor{cr.left + (LONG)std::lround(r.right() - pt(t.menuButtonRight) - pt(t.menuButton) * 0.5f),
                       cr.top + (LONG)std::lround(r.y + pt(t.barHeight) * 0.5f + pt(t.menuButton) * 0.5f + pt(4))};
    onMenu(std::move(items), anchor, monitor_);
}

void Spotlight::setListView(bool list) {
    if (mode_ != Mode::Apps && mode_ != Mode::Files) return;
    bool& v = mode_ == Mode::Apps ? appsList_ : filesList_;
    if (v == list) return;
    v = list;
    if (setUser) setUser(mode_ == Mode::Apps ? "theme.spotlight.appsView" : "theme.spotlight.filesView", Json(list ? "list" : "icons"));
    layoutBrowse();
    scroll_.jumpTo(0);
    if (bsel_ >= 0) ensureVisible(bsel_);
    invalidate();
}

// ───────────────────────────── быстрые клавиши ─────────────────────────────

void Spotlight::setQuickKeys(const std::vector<std::pair<std::wstring, std::wstring>>& keys) {
    quickKeys_.clear();
    for (const auto& [target, k] : keys)
        if (const std::wstring n = SearchService::normalizeQuickKeys(k); !n.empty()) quickKeys_[target] = n;
    if (search_) search_->setQuickKeys(keys);
    invalidate();
}

float Spotlight::quickWidth(int cell) const {
    const auto& t = env_.cfg->theme().spotlight;
    const Font f = design().font(t.quickKeysSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    const float pad = pt(t.quickKeysPadH) * 2;
    const float add = design().measure(f, L"Добавить быстрые клавиши") + pad;
    if (cell < 0 || cell >= (int)cells_.size() || cell == quickEditCell_) return add; // поле — шириной с «Добавить…»
    auto it = quickKeys_.find(cells_[cell].item.target);
    return it == quickKeys_.end() ? add : std::max(pt(t.quickKeysHeight), design().measureRaw(f, it->second) + pad);
}

RectF Spotlight::quickRect(int cell) const {
    if (cell < 0 || cell >= (int)cells_.size()) return {};
    const auto& t = env_.cfg->theme().spotlight;
    const RectF r = panelRect(1.0f);
    const float w = quickWidth(cell), h = pt(t.quickKeysHeight);
    const float cy = browseTop(r) - scroll_.value() + cells_[cell].rect.cy();
    return RectF{r.right() - pt(t.browseInset) - w, cy - h * 0.5f, w, h};
}

void Spotlight::beginQuickEdit(int cell) {
    if (mode_ != Mode::Actions || cell < 0 || cell >= (int)cells_.size()) return;
    quickEditCell_ = cell;
    bsel_ = cell;
    auto it = quickKeys_.find(cells_[cell].item.target);
    quickEdit_.set(it == quickKeys_.end() ? std::wstring() : it->second);
    quickEdit_.selectAll();
    blink_.restart();
    invalidate();
}

void Spotlight::endQuickEdit(bool save) {
    if (quickEditCell_ < 0) return;
    const int cell = quickEditCell_;
    quickEditCell_ = -1;
    blink_.restart();
    invalidate();
    if (!save || cell >= (int)cells_.size()) return;
    const std::wstring target = cells_[cell].item.target;
    const std::wstring keys = SearchService::normalizeQuickKeys(quickEdit_.text());
    // Одни клавиши — у одного действия: у прежнего хозяина они снимаются
    for (auto it = quickKeys_.begin(); it != quickKeys_.end();)
        it = !keys.empty() && it->second == keys && it->first != target ? quickKeys_.erase(it) : std::next(it);
    if (keys.empty()) quickKeys_.erase(target);
    else quickKeys_[target] = keys;
    std::vector<std::pair<std::wstring, std::wstring>> all(quickKeys_.begin(), quickKeys_.end());
    if (search_) search_->setQuickKeys(all);
    if (setUser) {
        Json o = Json::object();
        for (const auto& [t, k] : all) o.set(narrow(t), Json(narrow(k)));
        setUser("theme.spotlight.quickKeys", std::move(o));
    }
}

void Spotlight::testQuickKeys(int cell, const std::wstring& keys) {
    beginQuickEdit(cell);
    for (wchar_t c : keys) onKeyMsg(WM_CHAR, c);
    onKeyMsg(WM_CHAR, 13);
}

POINT Spotlight::testCellPoint(int i) const {
    if (i < 0 || i >= (int)cells_.size()) return POINT{-1, -1};
    const RectF r = panelRect(1.0f);
    const float x = r.x + cells_[i].rect.cx(), y = browseTop(r) - scroll_.value() + cells_[i].rect.cy();
    return POINT{(LONG)std::lround(x / scale()), (LONG)std::lround(y / scale())};
}

} // namespace tahoe
