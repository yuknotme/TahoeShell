// Spotlight: панели режимов Tahoe — «Программы», «Файлы», «Действия», «Буфер обмена» (ui/Spotlight.h)
#include "ui/Spotlight.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/AppCategories.h"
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
    abortLocal();
    ++menuToken_;tagMenu_={};
    if(search_) search_->requestFiles({});
    fileGen_=0;
    endQuickEdit(true); // набранные быстрые клавиши сохраняются, как при уходе фокуса
    const auto& mo = env_.cfg->motion().spotlight;
    const Mode was = mode_;
    mode_ = m;
    resultsWait_ = false;
    hoverButton_ = pressButton_ = labelButton_ = -1;
    chip_ = bsel_ = pressCell_ = copyHover_ = copyPressed_ = category_ = -1;
    hoverMenu_ = pressMenu_ = pressEnable_ = false;
    scroll_.jumpTo(0);
    holdHover();
    modeFiles_.clear();
    modeFileGen_ = 0;
    modeFilesDone_ = false;
    blink_.restart();
    if (was == Mode::Clipboard) discardClips();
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
        updateButtons();
        return;
    }
    // В режим: набранное в строке поиска становится фильтром его панели
    filter_ = edit_.text();
    if (m == Mode::Clipboard && clipboard_) clipboard_->refresh(); // журнал Windows отдаёт программе впереди — Spotlight впереди
    if (m == Mode::Files && search_ && !filter_.empty()) modeFileGen_ = search_->requestFiles(filter_);
    if (m == Mode::Actions) actionStates_.clear(); // переключатели — какие они сейчас
    rebuildBrowse();
    height_.setTarget(browseHeightPt(), mo.browseExpand);
    width_.setTarget(panelWidthPt(), mo.browseExpand);
    // [M] Строка раскрывается в панель: уступленное кнопкам место она забирает той же пружиной, а кнопки снова сливаются
    // и уходят к её краю — панель накрывает их (tickContent)
    barShrink_.setTarget(0, mo.browseExpand);
    if (was == Mode::Search && liquid_ == Liquid::Out) retract(mo.buttonsAbsorb, Liquid::Absorb);
    else if (liquid_ != Liquid::Absorb) retract(mo.buttonsBack, Liquid::In);
    if (backTimer_ && inputWindow()) KillTimer(inputWindow(), kBackTimer);
    backTimer_ = false;
    updateHitRegion();
    invalidate();
}

void Spotlight::startRecent() {
    if (!notify_) return;
    const uint64_t gen = ++recentGen_;
    const HWND notify = notify_;
    recentAt_ = GetTickCount64();
    // Журнал запусков, ярлыки «Недавних» и программы документов — в своём потоке (оболочка отвечает не мгновенно)
    recentJobs_.discard();
    if (!recentJobs_.submit(notify,WM_APP_BROWSE,[gen](SpotlightRecent& result) {
        auto* r=&result;
        r->generation = gen;
        r->lists = readRecentItems(12, 120, 0);
        for (const RecentItem& d : r->lists.docs) {
            r->docApps.push_back(defaultAppName(d.launch));
            r->docAppIcons.push_back(defaultAppIcon(d.launch));
            r->docFolders.push_back(folderName(d.launch)); // оболочка (и сетевые папки) — не в потоке интерфейса
        }
    })) recentAt_=0;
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

void Spotlight::discardClips() {
    if (clipboard_) clipboard_->discard();
    if (mode_ == Mode::Clipboard) {
        cells_.clear();
        sections_.clear();
    }
    clips_.clear();
    clipThumbs_.clear();
    copiedId_.clear();
    pendingCopy_.clear();
    copyFailed_.clear();
    hideAfterCopy_ = false;
    clipStatus_ = ClipboardHistory::Status::Unknown;
    // В ключах разметки могут оставаться строки из истории.
    textCache_.clear();
}

void Spotlight::copyClip(int index, bool closeWhenReady) {
    if (!clipboard_ || clipTest_ || index < 0 || index >= (int)clips_.size()) return;
    pendingCopy_ = clips_[index].id;
    if (pendingCopy_.empty()) return;
    hideAfterCopy_ = closeWhenReady;
    copiedId_.clear();
    copyFailed_.clear();
    clipboard_->copy(pendingCopy_);
    invalidate();
}

void Spotlight::clipboardReady() {
    if (!clipboard_) return;
    auto answer = clipboard_->take();
    if (!answer || mode_ != Mode::Clipboard || clipTest_ || !isOpen()) return;
    if (answer->copiedId.empty()) {
        takeClips(std::move(answer->items),answer->status);
        return;
    }
    if (answer->copiedId != pendingCopy_) return;
    const bool closeWhenReady = hideAfterCopy_;
    pendingCopy_.clear();
    hideAfterCopy_ = false;
    if (answer->status == ClipboardHistory::Status::Ok) {
        copiedId_ = answer->copiedId;
        if (closeWhenReady) { hide(true); return; }
    } else if (answer->status == ClipboardHistory::Status::Denied || answer->status == ClipboardHistory::Status::Disabled) {
        discardClips();
        takeClips({},answer->status);
    } else {
        copyFailed_ = answer->copiedId;
    }
    invalidate();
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
    const float avail = pt(panelWidthPt() - 2 * t.browseInset), gap = pt(t.chipGap);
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

void Spotlight::computeCategoryChips(const std::vector<SearchItem>& apps) {
    // [M] «Приложения» Mac: над сеткой — плашки категорий («Продуктивность», «Утилиты», «Общение», «Развлечения»,
    // «Информация и чтение», «Креативность», «Другое»), только те, где есть программы; строка может выйти за поле
    // справа до края панели. У Windows категорий нет — их даёт таблица config/app-categories.json (platform/AppCategories)
    chips_.clear();
    if (mode_ != Mode::Apps || appsList_ || category_ >= 0 || !filter_.empty()) return;
    const auto& t = env_.cfg->theme().spotlight;
    const auto& names = appcategories::names();
    std::vector<int> count(names.size(), 0);
    for (const SearchItem& a : apps) ++count[std::clamp(appcategories::of(a), 0, (int)names.size() - 1)];
    Font f = design().font(t.chipSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    float x = pt(t.browseInset);
    const float right = pt(panelWidthPt() - t.chipEdge);
    for (size_t i = 0; i < names.size(); ++i) {
        if (!count[i]) continue;
        const float w = std::max(pt(t.chipMinWidth), design().measure(f, names[i]) + pt(t.chipPadH) * 2);
        if (x + w > right) break;
        Chip c{names[i], RectF{x, pt(t.barHeight + t.chipTop), w, pt(t.chipHeight)}};
        c.category = (int)i;
        chips_.push_back(std::move(c));
        x += w + pt(t.chipGap);
    }
    if (chips_.size() < 2) chips_.clear(); // одна категория — выбирать нечего
}

void Spotlight::rebuildBrowse(bool keepScroll) {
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
    // Значок программы документа на углу превью [M] (у Mac — программа, которой он откроется)
    auto badge = [&](size_t doc) {
        if (!recent_ || cells_.empty()) return;
        if (doc < recent_->docAppIcons.size()) cells_.back().badge = recent_->docAppIcons[doc];
        if (doc < recent_->docApps.size()) cells_.back().badgeName = recent_->docApps[doc];
    };
    switch (mode_) {
    case Mode::Apps: {
        std::vector<SearchItem> all = search_ ? search_->browseApps(filter_) : std::vector<SearchItem>{};
        if (category_ >= 0) {
            // Выбрана категория (плашка стала меткой в поле) [M]: только её программы, по алфавиту, без недавних
            std::erase_if(all, [this](const SearchItem& a) { return appcategories::of(a) != category_; });
            begin(L"");
            for (SearchItem& a : all) add(std::move(a));
            break;
        }
        computeCategoryChips(all);
        if (filter_.empty() && recent_) {
            // Первый ряд — недавние программы (журнал запусков Windows), как «Предложения» у Mac; только те, что есть
            // в списке программ
            std::vector<SearchItem> rec;
            for (const RecentItem& r : recent_->lists.apps) {
                if ((int)rec.size() >= gridColumnsNow()) break;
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
            const auto& docs = recent_->lists.docs;
            auto doc = [&](size_t i) {
                SearchItem it;
                it.kind = SearchItem::Kind::File;
                it.title = docs[i].name;
                it.target = docs[i].launch;
                if (i < recent_->docFolders.size()) it.subtitle = recent_->docFolders[i];
                file(std::move(it));
                badge(i);
            };
            auto shown = [&](size_t i) { return chipApp.empty() || (i < recent_->docApps.size() && recent_->docApps[i] == chipApp); };
            // [M] «Предложения» — у Mac их подбирает Siri; у нас — недавние документы, которые чаще открывали из
            // Spotlight (не больше ряда). Ниже — все недавние
            std::vector<std::pair<double, size_t>> used;
            if (search_)
                for (size_t i = 0; i < docs.size(); ++i)
                    if (const double u = shown(i) ? search_->usage(docs[i].launch) : 0; u > 0) used.push_back({u, i});
            std::stable_sort(used.begin(), used.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            if (!used.empty()) {
                begin(L"Предложения");
                for (size_t k = 0; k < used.size() && (int)k < gridColumnsNow(); ++k) doc(used[k].second);
            }
            begin(L"Недавние");
            for (size_t i = 0; i < docs.size(); ++i)
                if (shown(i)) doc(i);
        }
        break;
    }
    case Mode::Actions: {
        const std::vector<SearchItem> acts = search_ ? search_->browseActions(filter_) : std::vector<SearchItem>{};
        if(env_.cfg->theme().spotlight.commands && env_.cfg->theme().spotlightResults.actions && context) {
            auto link=[&](std::wstring title,const wchar_t* sub,std::wstring command) {
                SearchItem it;
                it.kind=SearchItem::Kind::Action;it.system=true;it.symbol="bolt.fill";
                it.title=std::move(title);it.subtitle=lang::tr(sub);it.target=L"spot:"+command;
                add(std::move(it));
            };
            if(filter_.empty()) {
                begin(L"Быстрые команды");
                link(lang::tr(L"Команды с параметрами"),L"Громкость, яркость, таймер и другие действия",lang::tr(L"команды"));
                link(lang::tr(L"Сценарии"),L"Создание и запуск быстрых команд",lang::tr(L"сценарии"));
            } else if(spot::parse(filter_).op!=spot::Op::None) {
                begin({});
                link(filter_,L"Проверить команду в Spotlight",filter_);
            }
        }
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
    // [M] Плашки-фильтры — строкой под полем, ниже линия; прокручивается то, что под ней
    return r.y + pt(t.barHeight) + (!chips_.empty() ? pt(t.chipTop + t.chipHeight + t.chipBelow) : 0.0f);
}

int Spotlight::gridColumnsNow() const {
    const auto& t = env_.cfg->theme().spotlight;
    return mode_ == Mode::Apps ? t.appsColumns : t.gridColumns;
}

void Spotlight::layoutBrowse() {
    const auto& t = env_.cfg->theme().spotlight;
    const float W = pt(panelWidthPt());
    float y = 0;
    if (gridLayout()) {
        // Сетка [M]: колонки по (ширина − 2·поле − полоса прокрутки) / колонки («Приложения» — 7, «Файлы» — 5); раздел —
        // заголовок (если есть) и ряды; между разделами — линия
        const bool files = mode_ == Mode::Files;
        const int cols = gridColumnsNow();
        const float colW = (W - 2 * pt(t.gridInset) - pt(t.scroller)) / (float)cols;
        const float rowH = pt(files ? t.fileRow : t.appRow);
        y = pt(files ? t.contentTop : t.appsContentTop);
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
    scroll_.setMax(contentH_ - (r.y + pt(browseHeightPt()) - browseTop(r)));
}

// ───────────────────────────── рисование ─────────────────────────────

void Spotlight::drawBrowse(ID2D1DeviceContext* d2d, const RectF& r, float a) {
    const auto& t = env_.cfg->theme().spotlight;
    const Palette& pal = env_.cfg->palette();
    const float barH = pt(t.barHeight);
    // Содержимое проявляется по мере раскрытия панели
    const float reveal = std::clamp((r.h - barH) / std::max(1.0f, pt(browseHeightPt()) - barH), 0.0f, 1.0f) * a;
    if (reveal <= 0.002f) return;
    const float hair = std::max(1.0f, scale());
    const Ink line = ink(pal.quaternaryLabel, reveal);
    // [M] Линии — ровно в пиксель (у Mac — один ряд сразу под строкой, без полутона)
    const float barLine = std::round(r.y + barH);
    brush_->SetColor(line.color);
    blend(d2d, line.add);
    d2d->FillRectangle(D2D1::RectF(r.x + pt(t.browseInset), barLine, r.right() - pt(t.browseInset), barLine + hair), brush_.Get());
    blend(d2d, false);
    pushClip(d2d, D2D1::RectF(r.x, barLine + hair, r.right(), r.bottom()));
    drawChips(d2d, r, reveal);
    // Прокручиваемая область: разделы и элементы
    const float top = browseTop(r);
    const float chipLine = std::round(top);
    if (!chips_.empty()) {
        brush_->SetColor(line.color);
        blend(d2d, line.add);
        d2d->FillRectangle(D2D1::RectF(r.x + pt(t.browseInset), chipLine, r.right() - pt(t.browseInset), chipLine + hair), brush_.Get());
        blend(d2d, false);
    }
    pushClip(d2d, D2D1::RectF(r.x, chips_.empty() ? top + hair * 0.5f : chipLine + hair, r.right(), r.bottom()));
    const float dy = top - scroll_.value();
    const bool grid = gridLayout();
    drawBrowseRest(d2d, r, reveal, top, dy, grid);
}

void Spotlight::drawChips(ID2D1DeviceContext* d2d, const RectF& r, float reveal) {
    const auto& t = env_.cfg->theme().spotlight;
    const Palette& pal = env_.cfg->palette();
    // Плашки-фильтры [M]: светлее стекла (в тёмном — серый прибавляется к стеклу, в светлом — белый chipAlpha), выбранная —
    // цвета акцента
    Font cf = design().font(t.chipSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    for (size_t i = 0; i < chips_.size(); ++i) {
        const Chip& c = chips_[i];
        const D2D1_RECT_F cr = D2D1::RectF(r.x + c.rect.x, r.y + c.rect.y, r.x + c.rect.right(), r.y + c.rect.bottom());
        const bool on = (int)i == chip_;
        const Ink fill = on ? Ink{col(pal.tint, reveal), false} : inkGray(t.vibrantChipFill, Color{1, 1, 1, t.chipAlpha}, reveal);
        brush_->SetColor(fill.color);
        blend(d2d, fill.add);
        d2d->FillRoundedRectangle(D2D1::RoundedRect(cr, pt(t.chipRadius), pt(t.chipRadius)), brush_.Get());
        blend(d2d, false);
        const Ink ck = on ? Ink{D2D1::ColorF(1, 1, 1, reveal), false} : inkGray(t.vibrantChip, pal.tertiaryLabel, reveal);
        brush_->SetColor(ck.color);
        blend(d2d, ck.add);
        if (c.category >= 0 || mode_ == Mode::Search) design().drawText(d2d, cf, c.title, cr, brush_.Get()); // строка интерфейса
        else design().drawTextRaw(d2d, cf, c.title, cr, brush_.Get());                                       // программа документов — как есть
        blend(d2d, false);
    }
}

void Spotlight::drawBrowseRest(ID2D1DeviceContext* d2d, const RectF& r, float reveal, float top, float dy, bool grid) {
    const auto& t = env_.cfg->theme().spotlight;
    const Palette& pal = env_.cfg->palette();
    const float hair = std::max(1.0f, scale());
    const Ink line = ink(pal.quaternaryLabel, reveal);
    // Линия между разделами сетки — по ширине сетки (до полосы прокрутки) [M], у списков — с полями
    const float lineLeft = r.x + pt(grid ? t.gridInset : t.browseInset);
    const float lineRight = r.right() - pt(grid ? t.gridInset + t.scroller : t.browseInset);
    for (const Section& s : sections_) {
        if (s.line >= 0) {
            const float y = std::round(dy + s.line);
            brush_->SetColor(line.color);
            blend(d2d, line.add);
            d2d->FillRectangle(D2D1::RectF(lineLeft, y, lineRight, y + hair), brush_.Get());
            blend(d2d, false);
        }
        if (!s.title.empty()) {
            const float cy = dy + s.top + (grid ? pt(t.sectionHeight) * 0.5f : pt(t.listHeaderY));
            textMid(d2d, s.title, t.sectionSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, r.x + pt(t.browseInset), cy, r.w - pt(t.browseInset) * 2,
                    ink(pal.label, reveal));
        }
    }
    for (size_t i = 0; i < cells_.size(); ++i) {
        const Cell& c = cells_[i];
        const float y = dy + c.rect.y;
        if (y + c.rect.h < top || y > r.bottom()) continue; // только видимые — значки грузятся только им
        drawCell(d2d, c, (int)i, r.x, dy, reveal);
    }
    if (cells_.empty()) drawMessage(d2d, r, top, reveal);
    popClip(d2d);
    // Полоса прокрутки [M]: у Mac пользователя видна всегда, пока содержимое не помещается, — серый ползунок справа
    const float visible = r.y + pt(browseHeightPt()) - top;
    if (contentH_ > visible + 1 && visible > 0) {
        const float w = pt(t.scrollerKnob), inset = pt(t.scrollerInset);
        const float trackTop = top + inset, trackBottom = r.bottom() - inset;
        const float track = std::max(1.0f, trackBottom - trackTop);
        const float knob = std::clamp(track * visible / contentH_, std::min(pt(t.scrollerMinKnob), track), track);
        const float maxScroll = std::max(1.0f, contentH_ - visible);
        const float ky = trackTop + (track - knob) * std::clamp(scroll_.value() / maxScroll, 0.0f, 1.0f);
        const float kx = r.right() - inset - w;
        Color kc = pal.label;
        kc.a = t.scrollerAlpha;
        brush_->SetColor(col(kc, reveal));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(kx, ky, kx + w, ky + knob), w * 0.5f, w * 0.5f), brush_.Get());
    }
    popClip(d2d);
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
    D2D1_RECT_F drawn{}; // где легла последняя картинка (значок программы документа — у её угла)
    auto picture = [&](ID2D1Bitmap* bmp, bool framed, float cx, float cy, float size) {
        const D2D1_SIZE_F sz = bmp->GetSize();
        const float k = std::min(size / std::max(1.0f, sz.width), size / std::max(1.0f, sz.height));
        const float w = sz.width * k, h = sz.height * k;
        const D2D1_RECT_F ir = D2D1::RectF(cx - w * 0.5f, cy - h * 0.5f, cx + w * 0.5f, cy + h * 0.5f);
        drawn = ir;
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
        float box = 1; // плитка программы больше рамки: её сквиркл — ровно appIcon
        ID2D1Bitmap* thumb = iconFor(c.item, files ? t.thumbSize : t.appIcon, &framed, &box);
        if (thumb) picture(thumb, files && framed, r.cx(), iconY, isz * box);
        if (files && thumb && !c.badge.empty()) {
            // [M] Значок программы документа — у нижнего правого угла картинки (у Mac — 16 pt, его угол на углу картинки)
            SearchItem app;
            app.kind = SearchItem::Kind::App;
            app.title = c.badgeName;
            app.icon = c.badge;
            app.system = true;
            float bbox = 1;
            if (ID2D1Bitmap* b = iconFor(app, t.badgeSize, nullptr, &bbox)) {
                const float bs = pt(t.badgeSize) * bbox;
                const float bx = drawn.right - pt(t.badgeInset), by = drawn.bottom - pt(t.badgeInset);
                d2d->DrawBitmap(b, D2D1::RectF(bx - bs * 0.5f, by - bs * 0.5f, bx + bs * 0.5f, by + bs * 0.5f), a, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            }
        }
        if (!files) {
            textMid(d2d, c.item.title, t.appLabelSize, (DWRITE_FONT_WEIGHT)t.appLabelWeight, r.x + pt(4), labelY, r.w - pt(8), ink(pal.label, a), TextAlign::Center,
                    c.item.system);
            return;
        }
        // Имя файла — до двух строк по центру, длинное — с многоточием
        const float lineH = pt(t.fileLabelLine);
        if (!label2_ || label2Size_ != pt(t.fileLabelSize)) {
            label2Size_ = pt(t.fileLabelSize);
            // [M] подписи файлов, как подписи программ, — Medium
            label2_ = makeTextFormat(env_.dev->dwrite.Get(), env_.cfg->theme().typography.textFamilies, label2Size_,
                                     (DWRITE_FONT_WEIGHT)t.appLabelWeight);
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
            const Ink lk = ink(pal.label, a);
            brush_->SetColor(lk.color);
            blend(d2d, lk.add);
            const float w = r.w - pt(12);
            ComPtr<IDWriteTextLayout> lay;
            if (SUCCEEDED(env_.dev->dwrite->CreateTextLayout(c.item.title.c_str(), (UINT32)c.item.title.size(), label2_.Get(), w, lineH * 2, &lay)))
                d2d->DrawTextLayout(D2D1::Point2F(r.x + pt(6), labelY - lineH * 0.5f), lay.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            blend(d2d, false);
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
    float box = 1;
    if (!bmp) bmp = iconFor(c.item, t.listIcon, &framed, &box);
    if (bmp) {
        picture(bmp, framed && (mode_ == Mode::Files || mode_ == Mode::Clipboard), icx, cy, isz * box);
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
        const auto& id = c.clip >= 0 && c.clip < (int)clips_.size() ? clips_[c.clip].id : std::wstring();
        const char* symbol = !id.empty() && id == copiedId_ ? "checkmark" : !id.empty() && id == pendingCopy_ ? "ellipsis" :
                             !id.empty() && id == copyFailed_ ? "xmark" : "doc.on.doc.fill";
        design().drawSymbol(d2d, symbol, bc, pt(t.copyIcon), brush_.Get(), DWRITE_FONT_WEIGHT_MEDIUM);
        right = bc.x - pt(t.copyButton) * 0.5f - pt(12);
    }
    if (mode_ == Mode::Actions && !c.item.target.starts_with(L"spot:")) {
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
        textMid(d2d, c.item.title, t.listTitleSize, DWRITE_FONT_WEIGHT_REGULAR, tx, cy, maxW, ink(pal.label, a), TextAlign::Leading, raw);
    } else {
        textMid(d2d, c.item.title, t.listTitleSize, DWRITE_FONT_WEIGHT_REGULAR, tx, cy + pt(t.listTitleY), maxW, ink(pal.label, a), TextAlign::Leading, raw);
        const float sw = textMid(d2d, c.item.subtitle, t.listSubtitleSize, DWRITE_FONT_WEIGHT_REGULAR, tx, cy + pt(t.listSubtitleY), maxW,
                                 ink(pal.secondaryLabel, a), TextAlign::Leading, raw);
        // У переключателя после программы — включён ли он: «Экран и яркость · Вкл.»
        if (!c.right.empty() && sw < maxW)
            textMid(d2d, L" · " + lang::tr(c.right), t.listSubtitleSize, DWRITE_FONT_WEIGHT_REGULAR, tx + sw, cy + pt(t.listSubtitleY), maxW - sw,
                    ink(pal.secondaryLabel, a), TextAlign::Leading, true);
    }
}

RectF Spotlight::enableButtonRect() const {
    const auto& pn = env_.cfg->theme().panel;
    const RectF r = panelRect(1.0f);
    const float top = browseTop(r);
    Font f = design().font(pn.buttonSize, scale(), DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
    const float w = design().measure(f, L"Включить…") + pt(pn.buttonPadH) * 2, h = pt(pn.buttonHeight);
    const float y = top + (r.y + pt(browseHeightPt()) - top) * 0.4f + pt(22);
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
        case ClipboardHistory::Status::Unavailable: msg = L"Журнал временно недоступен. Откройте его ещё раз"; break;
        case ClipboardHistory::Status::Denied: msg = L"Windows не дала прочитать журнал буфера обмена"; break;
        case ClipboardHistory::Status::Ok: msg = filter_.empty() ? L"Журнал буфера обмена пуст" : L"Ничего не найдено"; break;
        default: break;
        }
        break;
    default: break;
    }
    if (msg.empty()) return;
    const float bottom = r.y + pt(browseHeightPt());
    const float cy = top + (bottom - top) * 0.4f;
    textMid(d2d, msg, 15, DWRITE_FONT_WEIGHT_REGULAR, r.x + pt(20), cy, r.w - pt(40), ink(pal.secondaryLabel, a), TextAlign::Center);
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
        const int quick = mode_ == Mode::Actions && cell >= 0 && !cells_[cell].item.target.starts_with(L"spot:") && quickRect(cell).contains((float)p.x, (float)p.y) ? cell : -1;
        bool changed = menu != hoverMenu_ || copy != copyHover_ || quick != quickHover_;
        hoverMenu_ = menu;
        copyHover_ = copy;
        quickHover_ = quick;
        // В списках выделение идёт за курсором, как в результатах поиска; в сетке — нет [M] (у Mac курсор над значком
        // его не подсвечивает, выделяют стрелки)
        if (cell >= 0 && cell != bsel_ && !gridLayout()) {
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
            if (cell >= 0 && !cells_[cell].item.target.starts_with(L"spot:") && quickRect(cell).contains((float)p.x, (float)p.y)) {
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
            if (chips_[c].category >= 0) {
                // Категория «Приложений» — метка в поле, плашки уходят [M]; Backspace возвращает их
                category_ = chips_[c].category;
                chip_ = -1;
                blink_.restart();
            } else {
                chip_ = chip_ == c ? -1 : c; // ещё раз по выбранной — снова все
            }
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
                copyClip(cells_[cell].clip,false);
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
        const float visible = r.y + pt(browseHeightPt()) - browseTop(r);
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
    const RectF r = panelRect(1.0f);
    const float visible = r.y + pt(browseHeightPt()) - browseTop(r);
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
    if (mode_ == Mode::Clipboard) {
        // Windows проверяет передний план. Не прячем окно до ответа.
        copyClip(c.clip,true);
        return;
    }
    if(mode_==Mode::Actions && c.item.target.starts_with(L"spot:")) {
        setMode(Mode::Search);
        typed();setQuery(c.item.target.substr(5));return;
    }
    hide(true);
    open(c.item);
}

void Spotlight::revealCell(int index) { reveal(index); }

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
    if(cells_[cell].item.target.starts_with(L"spot:")) return;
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

POINT Spotlight::testChipPoint(int i) const {
    if (i < 0 || i >= (int)chips_.size()) return POINT{-1, -1};
    const RectF r = panelRect(1.0f);
    return POINT{(LONG)std::lround((r.x + chips_[i].rect.cx()) / scale()), (LONG)std::lround((r.y + chips_[i].rect.cy()) / scale())};
}

POINT Spotlight::testCellPoint(int i) const {
    if (i < 0 || i >= (int)cells_.size()) return POINT{-1, -1};
    const RectF r = panelRect(1.0f);
    const float x = r.x + cells_[i].rect.cx(), y = browseTop(r) - scroll_.value() + cells_[i].rect.cy();
    return POINT{(LONG)std::lround(x / scale()), (LONG)std::lround(y / scale())};
}

} // namespace tahoe
