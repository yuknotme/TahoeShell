// Окно Finder (finder/FinderWindow.h): боковая панель, заголовок, список со столбцами, выделение, переходы
#include "finder/FinderWindow.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "design/Design.h"
#include "platform/AppleIcons.h"
#include "platform/ShellOps.h"
#include "platform/FileTags.h"
#include "core/Paths.h"
#include "render/Draw2D.h"

#include <dbt.h>
#include <unordered_set>

namespace tahoe::finder {

namespace {

// Ярлык (.lnk): куда ведёт и папка ли это (в потоке оболочки — ярлык на сетевую папку разбирается долго)
bool resolveLink(const std::wstring& lnk, std::wstring& target) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || FAILED(link.As(&file)) ||
        FAILED(file->Load(lnk.c_str(), STGM_READ)))
        return false;
    wchar_t path[MAX_PATH * 2]{};
    if (FAILED(link->GetPath(path, (int)std::size(path), nullptr, SLGP_RAWPATH)) || !path[0]) return false;
    wchar_t expanded[MAX_PATH * 2]{};
    ExpandEnvironmentStringsW(path, expanded, (DWORD)std::size(expanded));
    target = expanded;
    return true;
}

} // namespace

FinderWindow::FinderWindow(const FinderEnv& fe, std::wstring statePath) : fe_(fe) {
    // Самопроверка и снимки — свои классы окна и AUMID: Dock и повторный запуск их не путают с Finder пользователя
    spec_.windowClass = fe.test ? L"TahoeShell.Finder.Test" : fe.windowClass ? fe.windowClass : L"TahoeShell.Finder";
    spec_.shadowClass = fe.test ? L"TahoeShell.Finder.TestShadow" : fe.shadowClass ? fe.shadowClass : L"TahoeShell.FinderShadow";
    spec_.appId = fe.test ? L"TahoeShell.Finder.Test" : fe.appId ? fe.appId : L"TahoeShell.Finder";
    spec_.title = L"Finder";
    spec_.logTag = "finder";
    spec_.resizeWidth = true;
    spec_.searchInSidebar = false;
    spec_.layeredContent = true; // список прокручивается слоем (П11)
    spec_.statePath = std::move(statePath);
    // Один переключатель для четырёх видов папки.
    ToolItem view;
    view.kind = ToolItem::Kind::Segmented;
    view.id = "view";
    view.symbols = {"square.grid.2x2", "list.bullet", "rectangle.split.3x1", "squares.below.rectangle"};
    view.selected = 1;
    view.onPress = [this](int i) { setMode(ViewStyle(i)); };
    setToolbar({ToolGroup{{view}}});
    // Пришёл значок — заново только строки с ним (не всё окно и не всё полотно слоя)
    if (fe_.thumbs) fe_.thumbs->listen(this, [this](const std::wstring& key) { iconArrived(key); });
}

FinderWindow::~FinderWindow() {
    drops_.detach();
    work_.cancel();work_.wait();
    if (fe_.thumbs) fe_.thumbs->unlisten(this);
    folderInbox_.cancel();viewInbox_.cancel();placesInbox_.cancel();linkInbox_.cancel();
    watcher_.stop();
    texts_.stop();
}

void FinderWindow::onCreated() {
    sideFocus_ = false; // клавиатура — у списка (стрелки, набор букв), выделение — цвета акцента
    if(fe_.test && !fe_.sandbox.empty()) {
        systemPlaces_=fe_.sandboxPlaces;
        placesLoaded_=true;
    } else reloadPlaces();
    readFavorites();
    refreshSidebar();
    registerDrops();
    // Раскладки строк — рабочими потоками (RowTextPool): до kTextThreadsMax (с потоком окна — на один больше), но не больше,
    // чем ядер без kTextThreadsSpare. Спят, пока кадру не понадобились новые строки
    const int cores = (int)std::thread::hardware_concurrency();
    texts_.start(env_.dev->dwrite.Get(), std::clamp(cores - kTextThreadsSpare, 1, kTextThreadsMax));
}

EnumOptions FinderWindow::enumOptions() const {
    EnumOptions o;
    o.iconPx = iconPx();
    o.hidden=hidden_;o.storage=fe_.storage;o.visited=visited_;
    o.folderColor = appleicons::folderColor(env_.cfg->theme().folderColor, env_.cfg->theme().accent);
    return o;
}

std::wstring FinderWindow::keyOf(const std::wstring& name) {
    std::wstring s = name;
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

// ───────────────────────────── переходы ─────────────────────────────

void FinderWindow::navigate(const std::wstring& folder0) {
    const std::wstring folder = normalizeFolder(folder0);
    if (folder.empty()) return;
    if (!folder_.empty() && samePath(folder, folder_)) return;
    if (!folder_.empty()) back_.push_back(folder_);
    forward_.clear();
    setFolder(folder, L"");
}

void FinderWindow::showWhenReady() {
    showPending_ = true;
    SetTimer(hwnd_, kTimerShow, (UINT)std::max(1.0f, FT().keepOldMs), nullptr);
}

void FinderWindow::goBack() {
    if (back_.empty()) return;
    const std::wstring to = back_.back();
    back_.pop_back();
    forward_.push_back(folder_);
    // Назад — в папку выше: выделена та, из которой пришли (как у Finder)
    setFolder(to, samePath(parentOf(folder_), to) ? leafOf(folder_) : L"");
}

void FinderWindow::goForward() {
    if (forward_.empty()) return;
    const std::wstring to = forward_.back();
    forward_.pop_back();
    back_.push_back(folder_);
    setFolder(to, samePath(parentOf(folder_), to) ? leafOf(folder_) : L"");
}

void FinderWindow::goUp() {
    const std::wstring up = parentOf(folder_);
    if (up.empty()) return;
    back_.push_back(folder_);
    forward_.clear();
    setFolder(up, leafOf(folder_));
}

void FinderWindow::setFolder(const std::wstring& folder, std::wstring select) {
    if(!switching_) {restoring_.reset();endAddress(false);}
    inspecting_=false;spec_.layeredContent=mode_==ViewStyle::List;
    loadNeighbour(before_,{},-1);loadNeighbour(after_,{},1);loadExcerpt(nullptr);
    folder_ = normalizeFolder(folder);
    viewInbox_.cancel();linkInbox_.cancel();
    viewJobs_.cancelPending();
    if(back_.size()>100) back_.erase(back_.begin(),back_.begin()+back_.size()-100);
    if(forward_.size()>100) forward_.erase(forward_.begin(),forward_.begin()+forward_.size()-100);
    pickNames_.clear();pickFolder_.clear();
    pendingSelect_ = std::move(select);
    refreshing_ = false;
    ++generation_;
    fe_.thumbs->cancel(this, generation_); // свои значки ушедшей папки больше не нужны
    watcher_.stop();
    KillTimer(hwnd_, kTimerSettle);changesWaiting_=false;
    typeBuf_.clear();
    pressRow_ = pressHeader_ = -1;
    if (!query_.empty()) setQuery(L""); // поиск — по прежней папке; в новой его нет
    updateTitle();
    TLOG("finder: open generation %llu", (unsigned long long)generation_);
    readFolder();
    // Прежняя папка остаётся на экране, пока читается новая (обычно — миллисекунды), но не дольше keepOldMs: долгая
    // (сетевой диск) — пустой список вместо чужих строк
    SetTimer(hwnd_, kTimerKeepOld, (UINT)std::max(1.0f, FT().keepOldMs), nullptr);
    invalidate();
    if (onFolderChanged) onFolderChanged();
}

void FinderWindow::readFolder() {
    localJobs_.cancelPending();remoteJobs_.cancelPending();
    const bool remote=folder_.starts_with(L"\\\\") || !isFileSystemPath(folder_) ||
        (folder_.size()>=3 && GetDriveTypeW(folder_.substr(0,3).c_str())==DRIVE_REMOTE);
    enumerateAsync(remote?remoteJobs_:localJobs_,folderInbox_.begin(hwnd_,WM_FINDER_LISTING),generation_,folder_,enumOptions());
}

void FinderWindow::refresh() {
    if (folder_.empty()) return;
    loadNeighbour(before_,{},-1);loadNeighbour(after_,{},1);loadExcerpt(nullptr);
    refreshing_ = true;
    ++generation_;
    fe_.thumbs->cancel(this, generation_);
    readFolder();
}

void FinderWindow::startWatching() {
    if (!listing_ || !listing_->fileSystem || FAILED(listing_->error)) return;
    watcher_.start(hwnd_, folder_, ++watchToken_);
}

void FinderWindow::updateTitle() {
    // Заголовок — как подпись в боковой панели (известные папки — на языке TahoeShell), иначе — имя папки от Windows
    std::wstring t;
    for (const Place& p : places_)
        if (p.uiString && samePath(p.path, folder_)) t = lang::tr(p.title);
    if (t.empty() && listing_ && samePath(listing_->folder, folder_)) t = listing_->title;
    if (t.empty()) t = leafOf(folder_);
    if (t != title_) {
        title_ = t;
        if (hwnd_) SetWindowTextW(hwnd_, title_.c_str()); // Alt+Tab и Dock
        invalidate();
    }
}

void FinderWindow::frameScaleChanged(float old) {
    const float ratio=scale_/std::max(.1f,old);
    for(auto& t:tabs_) t.scroll*=ratio;
    if(restoring_) restoring_->scroll*=ratio;
    before_.scroll*=ratio;after_.scroll*=ratio;
    themeChanged();
    selectionChanged();
}
void FinderWindow::themeChanged() {
    ++rowsVersion_;
    rowCache_.clear();
    cacheList_ = nullptr; // и у потоков раскладок — шрифты заново (prepareRows)
    for (auto& h : header_) h.layout.Reset();
    rowShapes_.clear();
    ellipsis_.clear(); // шрифты могли пересоздаться
    dotsWidth_ = 0;
    layoutContent();
    invalidate();
}

void FinderWindow::onQueryChanged() {
    if(!address_ && !switching_) requestView();
}

void FinderWindow::requestView() {
    if (!listing_) return;
    if(listing_->generation==generation_) buildViewAsync(viewJobs_,viewInbox_.begin(hwnd_,WM_FINDER_VIEW),++viewSerial_,listing_,sortKey_,sortAsc_,query_);
}

void FinderWindow::sortBy(SortKey key) {
    if (key == sortKey_) sortAsc_ = !sortAsc_;
    else {
        sortKey_ = key;
        sortAsc_ = defaultAscending(key);
    }
    resortScroll_ = true;
    requestView();
    invalidate();
}

void FinderWindow::onListing(std::shared_ptr<Listing> list) {
    // Значки типов — всегда (их ключи уже заняты на весь процесс: без картинки они остались бы пустыми)
    fe_.thumbs->addPrepared(list->icons);
    if (list->generation != generation_) return; // папку уже сменили — ответ устарел
    KillTimer(hwnd_, kTimerKeepOld);
    ++listings_;
    const bool first = !refreshing_;
    listing_ = std::move(list);
    if(SUCCEEDED(listing_->error) && listing_->fileSystem) remember(folder_);
    TLOG("finder: %zu items in %.1f ms%s", listing_->items.size(), listing_->ms,
         FAILED(listing_->error) ? " (error)" : "");
    if (first || !watcher_.watching()) startWatching();
    updateTitle();
    requestView();
    if (first && onFolderShown) onFolderShown();
}

void FinderWindow::onView(std::shared_ptr<const View> v) {
    if (v->serial != viewSerial_ || !v->list || v->list->generation!=generation_) return;
    const bool sameFolder = view_ && view_->list && v->list && samePath(view_->list->folder, v->list->folder);
    // Та же папка (перечитана, другой порядок, поиск): прокрутка держится за верхнюю видимую строку
    std::wstring topKey;
    float topOff = 0;
    if (spec_.layeredContent && sameFolder && !view_->order.empty()) {
        const int top = std::clamp((int)std::floor((scroll_.value() + heroLine_ - rowsTop()) / rowStep()), 0, (int)view_->order.size() - 1);
        topKey = view_->keys[top];
        topOff = rowsTop() + top * rowStep() - scroll_.value();
    }
    view_ = std::move(v);
    rowCache_.clear();
    cacheList_ = nullptr;
    layoutContent();
    if (!sameFolder) {
        selected_.clear();
        ++rowsVersion_;
        anchor_.clear();
        cursor_.clear();
        scroll_.jumpTo(0);
        if (!pendingSelect_.empty()) {
            const int r = indexOf(keyOf(pendingSelect_));
            if (r >= 0) {
                selectOnly(r);
                ensureVisible(r);
            }
        }
    } else {
        // Выделение держится за имена: пропавшие (удалили, не нашлось поиском) — снимаются
        for (auto it = selected_.begin(); it != selected_.end();) it = view_->rowOfKey.count(*it) ? std::next(it) : selected_.erase(it);
        ++rowsVersion_;
        if (!view_->rowOfKey.count(anchor_)) anchor_.clear();
        if (!view_->rowOfKey.count(cursor_)) cursor_.clear();
        const int cur = indexOf(cursor_);
        if (resortScroll_ && cur >= 0) {
            ensureVisible(cur);
        } else if (const int r = indexOf(topKey); r >= 0) {
            scroll_.jumpTo(rowsTop() + r * rowStep() - topOff);
        }
    }
    restoreTabSelection();
    applyFileSelection();
    if(inspecting_ && (!view_ || view_->order.empty())) showPreview(false);
    if(mode_==ViewStyle::Gallery && selected_.empty() && testRows()) selectOnly(0);
    selectionChanged();
    pendingSelect_.clear();
    resortScroll_ = false;
    refreshing_ = false;
    invalidate();
    if (showPending_) {
        showPending_ = false;
        KillTimer(hwnd_, kTimerShow);
        showWindow();
    }
}

void FinderWindow::onPlaces(std::vector<Place> places) {
    systemPlaces_ = std::move(places);
    refreshSidebar();
}

void FinderWindow::openItem(const Item& it) {
    if(!currentFolder()) return;
    if(!it.folder) remember(it.path);
    if(!it.folder && it.ext==L".zip" && selected_.size()==1 && itemAt(currentRow()) &&
       samePath(itemAt(currentRow())->path,it.path) && it.path.size()>3 && it.path[1]==L':') {
        fileAction(FileAction::Inspect);return;
    }
    if (it.folder) {
        navigate(it.path);
        return;
    }
    if (fe_.test) {
        // Самопроверка ничего не запускает — только отмечает, что открыла бы
        lastOpened_ = it.path;
        TLOG("finder: would open a file");
        return;
    }
    if (!fe_.shell) return;
    const std::wstring path = it.path;
    if (it.link) {
        // Ярлык на папку — переход в этом окне (как псевдоним у Mac); на файл или программу — открыть его
        auto ticket=linkInbox_.begin(hwnd_,WM_FINDER_RESOLVED);
        fe_.shell->post([path, ticket] {
            if(!ticket.current()) return;
            std::wstring to;
            const DWORD a = resolveLink(path, to) ? GetFileAttributesW(to.c_str()) : INVALID_FILE_ATTRIBUTES;
            if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) {
                ticket.send(std::move(to));
                return;
            }
            if(ticket.current()) shellops::open({path});
        }, "finder open link");
        return;
    }
    fe_.shell->post([path] { shellops::open({path}); }, "finder open");
}

void FinderWindow::openSelection() {
    if (!currentFolder()) return;
    if(selected_.size()>32) {status(lang::tr(L"Выберите до 32 объектов для открытия"));return;}
    // Как ⌘↓ у Finder: выделенные — по порядку строк; первая папка — в этом окне, файлы — их программами
    std::vector<int> rows;
    for (const auto& k : selected_)
        if (int r = indexOf(k); r >= 0) rows.push_back(r);
    std::sort(rows.begin(), rows.end());
    for (int r : rows) {
        const Item* it = itemAt(r);
        if (!it) continue;
        if (it->folder) {
            openItem(*it);
            return;
        }
    }
    for (int r : rows)
        if (const Item* it = itemAt(r)) openItem(*it);
}

// ───────────────────────────── раскладка ─────────────────────────────

float FinderWindow::rowsTop() const { return heroLine_ + pt(FT().listFirstGap); }

void FinderWindow::layoutContent() {
    const auto& t = T();
    const auto& f = FT();
    // Шапка столбцов — неподвижная, под панелью инструментов; строки уходят под её линию (heroLine_: линию рисует каркас,
    // эффекта края под панелью инструментов нет — над шапкой строк не бывает)
    auto layout=browserLayout();
    heroLine_=layout.body.y;
    const size_t n = view_ ? view_->order.size() : 0;
    contentH_ = rowsTop() + n * rowStep() + pt(f.listBottomPad);
    if(!spec_.layeredContent) contentH_=height_+layout.limit;
    scroll_.setMax(std::max(0.0f, contentH_ - height_));
    sideContentH_ = placeY(places_.size()) + pt(f.sideBottom);
    sideScroll_.setMax(std::max(0.0f, sideContentH_ - (height_ - pt(t.sidebarInset) * 2)));
}

FinderWindow::Columns FinderWindow::columns() const {
    const auto& t = T();
    const auto& f = FT();
    Columns c;
    const float cw = width_ - pt(t.sidebarInset + t.sidebarWidth);
    c.left = pt(f.listLeft);
    c.right = cw - pt(f.listRight);
    // Полосы прокрутки «Всегда» (с мышью) — у Mac содержимое кончается перед дорожкой, а не уходит под неё
    if (!overlayScrollbars() && scroll_.max() > 0) c.right = cw - pt(t.scrollbarInset + t.scrollbarWidth);
    const float w[4] = {0, pt(f.listDateWidth), pt(f.listSizeWidth), pt(f.listKindWidth)};
    // Узкое окно: столбцы справа уходят по одному (тип, размер, дата), пока имени хватает места
    float sum = w[1] + w[2] + w[3];
    for (int drop = 3; drop >= 1 && c.right - c.left - sum < pt(f.listNameMin); --drop) {
        c.shown[drop] = false;
        sum -= w[drop];
    }
    c.x[0] = c.left;
    c.x[1] = c.right - sum;
    for (int i = 1; i < 4; ++i) c.x[i + 1] = c.x[i] + (c.shown[i] ? w[i] : 0);
    c.x[4] = c.right;
    return c;
}

const Item* FinderWindow::itemAt(int row) const {
    if (!view_ || !view_->list || row < 0 || row >= (int)view_->order.size()) return nullptr;
    return &view_->list->items[view_->order[row]];
}

int FinderWindow::indexOf(const std::wstring& key) const {
    if (!view_ || key.empty()) return -1;
    auto it = view_->rowOfKey.find(key);
    return it == view_->rowOfKey.end() ? -1 : (int)it->second;
}

int FinderWindow::rowAt(float y) const {
    if (!view_ || y < heroLine_ || y >= height_) return -1;
    const float v = y + drawScroll() - rowsTop(); // как нарисовано: щелчок — по той строке, что видна
    if (v < 0) return -1;
    const int r = (int)std::floor(v / rowStep());
    return r < (int)view_->order.size() ? r : -1;
}

int FinderWindow::headerAt(float x, float y) const {
    const auto& t = T();
    if (!spec_.layeredContent || y < listTop() || y >= heroLine_) return -1;
    const float xc = x - pt(t.sidebarInset + t.sidebarWidth);
    const Columns c = columns();
    for (int i = 0; i < 4; ++i)
        if (c.shown[i] && xc >= c.x[i] && xc < c.x[i + 1]) return i;
    return -1;
}

float FinderWindow::placeY(size_t i) const {
    const auto& f = FT();
    float y = pt(f.sideListTop);
    int section = -1;
    for (size_t k = 0; k < places_.size(); ++k) {
        if (places_[k].section != section) {
            if (section >= 0) y += pt(f.sideSectionGap);
            y += pt(f.sideHeaderHeight);
            section = places_[k].section;
        }
        if (k == i) return y;
        y += pt(f.sideRowHeight);
    }
    return y;
}

RectF FinderWindow::placeRect(size_t i) const {
    const auto& t = T();
    const auto& f = FT();
    return RectF{pt(t.sidebarInset + f.sideRowInset), pt(t.sidebarInset) + placeY(i) - sideScroll_.value(), pt(t.sidebarWidth - f.sideRowInset * 2),
                 pt(f.sideRowHeight)};
}

int FinderWindow::placeAt(float x, float y) const {
    const auto& t = T();
    // Список — только ниже светофора (там же, где его видно)
    if (y < pt(t.sidebarInset + FT().sideListTop) || y >= height_ - pt(t.sidebarInset)) return -1;
    for (size_t i = 0; i < places_.size(); ++i)
        if (placeRect(i).contains(x, y)) return (int)i;
    return -1;
}

// ───────────────────────────── выделение ─────────────────────────────

void FinderWindow::selectOnly(int row) {
    if (!view_ || row < 0 || row >= (int)view_->keys.size()) return;
    selected_ = {view_->keys[row]};
    ++rowsVersion_;
    anchor_ = cursor_ = view_->keys[row];
    selectionChanged();
    invalidate();
}

void FinderWindow::selectRange(int from, int to) {
    if (!view_ || view_->keys.empty()) return;
    if (from < 0) from = to;
    const int a = std::clamp(std::min(from, to), 0, (int)view_->keys.size() - 1), b = std::clamp(std::max(from, to), 0, (int)view_->keys.size() - 1);
    selected_.clear();
    for (int i = a; i <= b; ++i) selected_.insert(view_->keys[i]);
    ++rowsVersion_;
    invalidate();
}

void FinderWindow::moveCursor(int row, bool extend) {
    if (!view_ || view_->order.empty()) return;
    row = std::clamp(row, 0, (int)view_->order.size() - 1);
    if (extend && !anchor_.empty()) {
        selectRange(indexOf(anchor_), row);
        cursor_ = view_->keys[row];
        selectionChanged();
    } else {
        selectOnly(row);
    }
    ensureVisible(row);
    invalidate();
}

void FinderWindow::ensureVisible(int row) {
    if(!spec_.layeredContent) {scroll_.jumpTo(browserLayout().reveal(row,contentScroll()));return;}
    // Клавиатура двигает список сразу, без пружины — как Finder
    const float top = rowsTop() + row * rowStep(), bottom = top + rowStep();
    const float s = scroll_.value();
    if (top - s < heroLine_) scroll_.jumpTo(top - heroLine_ - pt(FT().listFirstGap));
    else if (bottom - s > height_) scroll_.jumpTo(bottom - height_ + pt(FT().listFirstGap));
    invalidate();
}

void FinderWindow::typeSelect(wchar_t c) {
    // Выбор набором букв [A]: буквы подряд складываются в начало имени; пауза дольше finder.typeSelectReset — заново
    const double now = GetTickCount64() / 1000.0;
    if (now - typeAt_ > FT().typeSelectReset) typeBuf_.clear();
    typeAt_ = now;
    typeBuf_ += c;
    if (!view_) return;
    const std::wstring prefix = keyOf(typeBuf_);
    for (size_t r = 0; r < view_->order.size(); ++r) {
        const std::wstring d = keyOf(view_->list->items[view_->order[r]].display);
        if (d.compare(0, prefix.size(), prefix) == 0) {
            selectOnly((int)r);
            ensureVisible((int)r);
            return;
        }
    }
}

// ───────────────────────────── рисование ─────────────────────────────

IDWriteInlineObject* FinderWindow::ellipsisFor(const Font& f) {
    // Знак «…» обрезки — один на шрифт (его создание дорогое, а нужен он каждой новой строке)
    auto& e = ellipsis_[f.format.Get()];
    if (!e && f.format) env_.dev->dwrite->CreateEllipsisTrimmingSign(f.format.Get(), &e);
    return e.Get();
}

std::wstring FinderWindow::cutMiddle(const RowText& rt, const std::wstring& text, float width, float dots) const {
    // Длинное имя Finder обрезает посередине — видно и начало, и конец с расширением: «Длинное им…ние.pdf». Ширины кластеров
    // уже есть (раскладка имени целиком): лучшее k — без новых раскладок, сколько бы раз ни менялась ширина столбца
    const size_t n = rt.clusters.size();
    std::vector<float> pre(n + 1, 0.0f);
    for (size_t i = 0; i < n; ++i) pre[i + 1] = pre[i] + rt.clusters[i].second;
    size_t best = 0;
    for (size_t k = 1; k < n; ++k) {
        const size_t head = (k + 1) / 2, tail = k / 2;
        if (pre[head] + dots + (pre[n] - pre[n - tail]) > width) break;
        best = k;
    }
    const size_t head = (best + 1) / 2, tail = best / 2;
    size_t headLen = 0, tailLen = 0;
    for (size_t i = 0; i < head; ++i) headLen += rt.clusters[i].first;
    for (size_t i = n - tail; i < n; ++i) tailLen += rt.clusters[i].first;
    return text.substr(0, headLen) + L"…" + text.substr(text.size() - tailLen);
}

void FinderWindow::textWidths(const Columns& cols, float w[4]) const {
    const auto& f = FT();
    w[0] = cols.x[1] - pt(f.listCellPad) - (cols.left + pt(f.listTextX));
    w[1] = cols.x[2] - cols.x[1] - pt(f.listCellPad) * 2;
    w[2] = cols.x[3] - cols.x[2] - pt(f.listCellPad) * 2;
    w[3] = cols.x[4] - cols.x[3] - pt(f.listCellPad) * 2;
}

void FinderWindow::prepareRows(int first, int last, const Columns& cols) {
    const auto& f = FT();
    // Другой снимок папки, язык, масштаб — раскладки заново, у потоков — шрифты этого масштаба и языка
    const uint64_t lg = lang::generation();
    if (cacheList_ != view_->list.get() || lg != cacheLang_ || cacheScale_ != scale_) {
        rowCache_.clear();
        cacheList_ = view_->list.get();
        cacheLang_ = lg;
        cacheScale_ = scale_;
        RowTextPool::Fonts fonts;
        const Font body = font(f.listTextSize);
        fonts.name = body.format;
        fonts.nameTracking = body.tracking;
        for (int c = 1; c < 4; ++c) {
            const Font cf = font(f.listTextSize, DWRITE_FONT_WEIGHT_REGULAR, c == 2 ? TextAlign::Trailing : TextAlign::Leading);
            fonts.col[c] = cf.format;
            fonts.colTracking[c] = cf.tracking;
            fonts.ellipsis[c] = ellipsisFor(cf);
        }
        fonts.rowHeight = rowStep();
        texts_.reset(fonts);
    }
    float w[4];
    textWidths(cols, w);
    const int n = (int)view_->order.size();
    std::vector<RowTextPool::Job> jobs;
    auto want = [&](int i) {
        const uint32_t idx = view_->order[i];
        auto it = rowCache_.find(idx);
        const RowText* rt = it == rowCache_.end() ? nullptr : &it->second;
        RowTextPool::Job job;
        job.item = idx;
        job.needName = !rt || !rt->full;
        bool need = job.needName;
        const Item& item = view_->list->items[idx];
        if (job.needName) job.name = item.display; // имя — как есть (без перевода, как layoutRaw)
        for (int c = 1; c < 4; ++c) {
            if (!cols.shown[c] || w[c] <= 1 || (rt && rt->cols[c] && rt->colWidth[c] == w[c])) continue;
            job.colWidth[c] = w[c];
            job.col[c] = c == 1 ? dateText(item.modified) : c == 2 ? sizeText(item) : item.kind;
            need = true;
        }
        if (need) jobs.push_back(std::move(job));
    };
    for (int i = first; i <= last; ++i) want(i);
    if (jobs.empty()) return; // видимые готовы — потоки не будим
    // Упреждение: заодно — полэкрана дальше по направлению прокрутки (потоки всё равно разбужены; при плавной прокрутке
    // следующие кадры обходятся без новых раскладок)
    const int ahead = std::max(kAheadRowsMin, (last - first + 1) / 2);
    if (scrollDir_ >= 0)
        for (int i = last + 1; i <= std::min(n - 1, last + ahead); ++i) want(i);
    else
        for (int i = first - 1; i >= std::max(0, first - ahead); --i) want(i);
    std::vector<RowTextPool::Texts> out;
    texts_.build(jobs, out);
    for (size_t k = 0; k < jobs.size(); ++k) {
        RowText& rt = rowCache_[jobs[k].item];
        if (jobs[k].needName) {
            rt.full = out[k].full;
            rt.natural = out[k].natural;
            rt.clusters = std::move(out[k].clusters);
            rt.cut.Reset();
            rt.cutText.clear();
            rt.cutWidth = -1;
        }
        for (int c = 1; c < 4; ++c)
            if (jobs[k].colWidth[c] > 1) {
                rt.cols[c] = out[k].cols[c];
                rt.colWidth[c] = out[k].colWidth[c];
                rt.colInk[c][0] = out[k].colInk[c][0];
                rt.colInk[c][1] = out[k].colInk[c][1];
            }
    }
}

FinderWindow::RowText& FinderWindow::rowText(uint32_t item, const Columns& cols) {
    const auto& f = FT();
    float w[4];
    textWidths(cols, w);
    RowText& rt = rowCache_[item]; // раскладки — уже готовы (prepareRows)
    const Item& it = view_->list->items[item];
    rt.useCut = rt.full && rt.natural > w[0];
    if (rt.useCut && rt.cutWidth != w[0]) {
        // Обрезка посередине — по ширинам кластеров, без раскладок; раскладка — только если вышел другой текст (тянут окно, а
        // число вошедших букв то же)
        const Font body = font(f.listTextSize);
        if (dotsWidth_ <= 0 || dotsScale_ != scale_) {
            dotsWidth_ = design().measureRaw(body, L"…");
            dotsScale_ = scale_;
        }
        std::wstring cut = cutMiddle(rt, it.display, std::max(0.0f, w[0]), dotsWidth_);
        if (!rt.cut || cut != rt.cutText) {
            rt.cut = design().layoutRaw(body, cut, std::max(1.0f, w[0]), rowStep());
            rt.cutText = std::move(cut);
        }
        rt.cutWidth = w[0];
    }
    return rt;
}

void FinderWindow::fillRowShape(ID2D1DeviceContext* d2d, RectF r, Color col) {
    const float radius = pt(FT().listRowRadius);
    ComPtr<ID2D1DeviceContext1> d1;
    if (radius <= 0.01f || radius >= std::min(r.w, r.h) * 0.5f - 0.01f || FAILED(d2d->QueryInterface(IID_PPV_ARGS(&d1)))) {
        fillRound(d2d, r, radius, col);
        return;
    }
    if (rowShapesScale_ != scale_ || rowShapesRadius_ != radius || rowShapes_.size() > kRowShapesMax) {
        rowShapes_.clear();
        rowShapesScale_ = scale_;
        rowShapesRadius_ = radius;
    }
    ComPtr<ID2D1GeometryRealization>& shape = rowShapes_[{r.w, r.h}];
    if (!shape) {
        auto geo = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(0, 0, r.w, r.h), radius, env_.cfg->theme().cornerExponent);
        if (!geo || FAILED(d1->CreateFilledGeometryRealization(geo.Get(), D2D1_DEFAULT_FLATTENING_TOLERANCE, &shape))) {
            shape.Reset();
            fillRound(d2d, r, radius, col);
            return;
        }
    }
    D2D1_MATRIX_3X2_F base;
    d2d->GetTransform(&base);
    d2d->SetTransform(D2D1::Matrix3x2F::Translation(r.x, r.y) * base);
    d1->DrawGeometryRealization(shape.Get(), brush(col));
    d2d->SetTransform(base);
}

void FinderWindow::drawHeader(ID2D1DeviceContext* d2d, const Columns& cols) {
    const auto& f = FT();
    const FinderColors& fc = FC();
    const PrefsColors& c = C();
    const float hy = listTop(), hh = heroLine_ - hy;
    // Шапка столбцов: подписи, разделители, стрелка порядка у столбца, по которому сортировано. Раскладки подписей — с
    // прошлого кадра, пока не сменились текст, начертание или ширина (их создание в каждом кадре стоило 0.25 мс)
    static const wchar_t* kTitles[4] = {L"Имя", L"Дата изменения", L"Размер", nullptr};
    for (int i = 0; i < 4; ++i) {
        if (!cols.shown[i]) continue;
        const bool sorted = (int)sortKey_ == i;
        const std::wstring title = i == 3 ? lang::trc(L"finder", L"Тип") : lang::tr(kTitles[i]);
        const float x0 = i == 0 ? cols.left + pt(f.listTextX) : cols.x[i] + pt(f.listHeaderTextX);
        // Справа — место под стрелку порядка (у «Размера», выровненного вправо, без стрелки — край чисел под ним)
        const float x1 = std::max(x0 + 1, cols.x[i + 1] - (sorted ? pt(f.listSortChevronRight + f.listSortChevron) : pt(f.listCellPad)));
        const DWRITE_FONT_WEIGHT weight = sorted ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_REGULAR;
        const TextAlign align = i == 2 ? TextAlign::Trailing : TextAlign::Leading;
        const Font hf = font(f.listHeaderTextSize, weight, align);
        // Как Design::drawTextAs: у выровненного не по началу ширина — с хвостовым трекингом
        const float w = (x1 - x0) + (align != TextAlign::Leading ? hf.tracking : 0.0f);
        HeaderText& h = header_[i];
        if (!h.layout || h.text != title || h.weight != (int)weight || h.align != (int)align || h.w != w || h.h != hh || h.scale != scale_) {
            h.layout = design().layoutRaw(hf, title, w, hh);
            h.text = title;
            h.weight = (int)weight;
            h.align = (int)align;
            h.w = w;
            h.h = hh;
            h.scale = scale_;
        }
        if (h.layout) d2d->DrawTextLayout(D2D1::Point2F(x0, hy), h.layout.Get(), brush(sorted ? c.label : fc.headerText), D2D1_DRAW_TEXT_OPTIONS_NONE);
        if (sorted)
            design().drawSymbol(d2d, sortAsc_ ? "chevron.up" : "chevron.down",
                                D2D1::Point2F(cols.x[i + 1] - pt(f.listSortChevronRight), hy + hh * 0.5f), pt(f.listSortChevron),
                                brush(fc.headerText), DWRITE_FONT_WEIGHT_SEMI_BOLD);
        if (i > 0) {
            const float sx = std::round(cols.x[i]);
            d2d->FillRectangle(D2D1::RectF(sx, hy + pt(f.listSeparatorInset), sx + std::max(1.0f, std::round(pt(1))), heroLine_ - pt(f.listSeparatorInset)),
                               brush(fc.columnSeparator));
        }
    }
}

void FinderWindow::drawRows(ID2D1DeviceContext* d2d, const Columns& cols, const RectF& doc, float dy) {
    if (!view_ || doc.w <= 0 || doc.h <= 0) return;
    const auto& f = FT();
    const FinderColors& fc = FC();
    const PrefsColors& c = C();
    const int n = (int)view_->order.size();
    const float step = rowStep(), top = rowsTop();
    const int first = std::max(0, (int)std::floor((doc.y - top) / step));
    const int last = std::min(n - 1, (int)std::floor((doc.bottom() - top) / step));
    if (last < first) return;
    // Куда едет список — для упреждения раскладок (prepareRows)
    const float S = drawScroll();
    if (S != lastDrawScroll_) {
        scrollDir_ = S > lastDrawScroll_ ? 1 : -1;
        lastDrawScroll_ = S;
    }
    // Запас 2 px: сглаживание букв и углов выходит за свой прямоугольник
    auto inX = [&](float x0, float x1) { return x1 + 2 > doc.x && x0 - 2 < doc.right(); };
    {
        ProfScope prof(this, kProfRowLayouts);
        prepareRows(first, last, cols);
    }
    // Положение строки на цели — y документа плюс dy (одно и то же выражение у полной перерисовки и у слоя строк: пиксели
    // совпадают, docs/architecture.md → «Каркас окна-приложения» → «Слои»)
    auto rowY = [&](int i) { return (top + (float)i * step) + dy; };
    const bool focused = contentFocused() || !dropHint_.empty();
    const Color selFill = focused ? fc.selection : fc.selectionInactive;
    if (inX(cols.left, cols.right)) {
        ProfScope prof(this, kProfRowShapes);
        // Полосы через строку [A]
        for (int i = first; i <= last; ++i)
            if (i % 2 == 1) fillRowShape(d2d, RectF{cols.left, rowY(i), cols.right - cols.left, step}, fc.stripe);
        // Выделение — подряд идущие строки одной плашкой (как у Finder). Плашка — от настоящего начала ряда до настоящего
        // конца, а не от края doc: полосы полотна слоя узкие (несколько px), и ряд, разрезанный швом полосы, получал там
        // скруглённые углы — светлые зазубрины по краю синей плашки после прокрутки «всё выделено» (проверка ревью
        // 03.12.2026: до 237 из 255). Дальше reach строк за край doc не искать: угол плашки (не больше её радиуса) там
        // заведомо вне doc, его обрезает цель — плашка в doc та же, что и у полной перерисовки
        const int reach = std::max(1, (int)std::ceil((pt(f.listRowRadius) + 2) / step));
        auto isSel = [&](int i) { return dropHint_.empty()?selected_.count(view_->keys[i])!=0:samePath(view_->list->items[view_->order[i]].path,dropHint_); };
        for (int i = first; i <= last; ++i) {
            if (!isSel(i)) continue;
            int a = i, j = i;
            if (i == first)
                while (a > 0 && a > first - reach && isSel(a - 1)) --a;
            while (j + 1 < n && j + 1 <= last + reach && isSel(j + 1)) ++j;
            fillRowShape(d2d, RectF{cols.left, rowY(a), cols.right - cols.left, (j - a + 1) * step}, selFill);
            i = j;
        }
    }
    const int px = iconPx();
    const float iconSize = pt(f.listIcon);
    float w[4];
    textWidths(cols, w);
    const float nameX = cols.left + pt(f.listTextX);
    const float ix = std::round(cols.left + pt(f.listIconX));
    const bool iconIn = inX(ix, ix + iconSize), nameIn = inX(nameX, nameX + w[0]);
    bool colIn[4]{};
    for (int k = 1; k < 4; ++k) colIn[k] = cols.shown[k] && w[k] > 1 && inX(cols.x[k] + pt(f.listCellPad), cols.x[k] + pt(f.listCellPad) + w[k]);
    if (!iconIn && !nameIn && !colIn[1] && !colIn[2] && !colIn[3]) return;
    for (int i = first; i <= last; ++i) {
        const uint32_t idx = view_->order[i];
        const Item& it = view_->list->items[idx];
        const float y = rowY(i);
        const bool sel = dropHint_.empty()?selected_.count(view_->keys[i])!=0:samePath(view_->list->items[view_->order[i]].path,dropHint_);
        const bool white = sel && focused;
        // Значок: свой, если готов, иначе значок типа (готов вместе со списком) — пустой плитки не бывает. Целые пиксели —
        // половина вверх (floor + 0.5, а не round: тот же пиксель при любом целом сдвиге, и у отрицательных y)
        const float iy = std::floor(y + (step - iconSize) * 0.5f + 0.5f);
        if (iconIn) {
            ProfScope prof(this, kProfRowIcons);
            if (ID2D1Bitmap* bmp = fe_.thumbs->iconFor(it, px, this, generation_)) {
                const D2D1_SIZE_U bs = bmp->GetPixelSize();
                const bool exact = (int)bs.width == (int)std::lround(iconSize) && (int)bs.height == (int)std::lround(iconSize);
                d2d->DrawBitmap(bmp, D2D1::RectF(ix, iy, ix + iconSize, iy + iconSize), 1.0f,
                                exact ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
            } else {
                design().drawSymbol(d2d, it.folder ? "folder.fill" : "doc", D2D1::Point2F(ix + iconSize * 0.5f, iy + iconSize * 0.5f), iconSize * 0.8f,
                                    brush(it.folder ? c.sidebarSelection : fc.secondaryText));
            }
        }
        if(it.tags && iconIn) badges(d2d,it.tags,ix+iconSize-pt(2),iy+iconSize-pt(2),pt(3));
        std::optional<ProfScope> lay(std::in_place, this, kProfRowLayouts);
        RowText& rt = rowText(idx, cols);
        lay.reset();
        ProfScope prof(this, kProfRowText);
        // Текст — только если он сам (а не его столбец) задевает doc: в правой полосе слоёв концы строк — без текста
        if (IDWriteTextLayout* name = !nameIn || !inX(nameX, nameX + (rt.useCut ? w[0] : rt.natural)) ? nullptr
                                      : rt.useCut && rt.cut                                       ? rt.cut.Get()
                                                                                                  : rt.full.Get())
            d2d->DrawTextLayout(D2D1::Point2F(nameX, y), name, brush(white ? fc.selectionText : c.label));
        for (int k = 1; k < 4; ++k)
            if (colIn[k] && rt.cols[k] && inX(cols.x[k] + pt(f.listCellPad) + rt.colInk[k][0], cols.x[k] + pt(f.listCellPad) + rt.colInk[k][1]))
                d2d->DrawTextLayout(D2D1::Point2F(cols.x[k] + pt(f.listCellPad), y), rt.cols[k].Get(), brush(white ? fc.selectionText : fc.secondaryText));
    }
    // Раскладки ушедших из виду строк не копятся (их вшестеро больше видимых — остаются видимые и упреждение). Видимые — по
    // окну, а не по этой полосе: полосы слоёв рисуют по нескольку строк
    const RectF area = rowsClip();
    const int vFirst = std::clamp((int)std::floor((area.y + S - top) / step), 0, std::max(0, n - 1));
    const int vLast = std::clamp((int)std::floor((area.bottom() + S - top) / step), 0, std::max(0, n - 1));
    const int ahead = std::max(kAheadRowsMin, (vLast - vFirst + 1) / 2);
    if (rowCache_.size() > (size_t)(vLast - vFirst + 1) * kRowCacheScreens) {
        std::map<uint32_t, RowText> keep;
        for (int i = std::max(0, vFirst - ahead); i <= std::min(n - 1, vLast + ahead); ++i)
            if (auto it = rowCache_.find(view_->order[i]); it != rowCache_.end()) keep.emplace(it->first, std::move(it->second));
        rowCache_.swap(keep);
    }
    // Подписи столбцов (общие у строк с одинаковым текстом и шириной) — только те, что держат оставшиеся строки: даты почти
    // у всех файлов разные, а смена ширины окна даёт каждой строке новые — без этого при прокрутке большой папки и
    // перетаскивании края их копились бы десятки тысяч (проверка ревью 03.12.2026)
    if (texts_.columns() > rowCache_.size() * kColumnsPerRow + kColumnsSlack) trimColumnLayouts();
}

std::unordered_set<IDWriteTextLayout*> FinderWindow::usedColumnLayouts() const {
    std::unordered_set<IDWriteTextLayout*> used;
    for (const auto& [idx, rt] : rowCache_)
        for (int k = 1; k < 4; ++k)
            if (rt.cols[k]) used.insert(rt.cols[k].Get());
    return used;
}

void FinderWindow::trimColumnLayouts() { texts_.trimColumns(usedColumnLayouts()); }

size_t FinderWindow::testUsedColumnLayouts() const { return usedColumnLayouts().size(); }

uint64_t FinderWindow::scrolledVersion() const {
    // Что меняет вид строк: снимок папки (вид, порядок, поиск), выделение, язык (даты), тема; колонки — от ширины окна
    // (полотно при ней и так новое). Пришедшие значки — не здесь: заново только строки с ними (iconArrived). [M] Прежде —
    // общий счётчик пришедших значков: каждый значок перерисовывал всё окно и всё полотно каждого окна Finder (ревью
    // 03.12.2026)
    uint64_t h = 1469598103934665603ull;
    auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    mix((uint64_t)(uintptr_t)view_.get());
    mix(view_ ? view_->serial : 0);
    mix(rowsVersion_);
    mix(lang::generation());
    mix((uint64_t)sortKey_ * 2 + (sortAsc_ ? 1 : 0));
    return h ? h : 1;
}

void FinderWindow::iconArrived(const std::wstring& key) {
    if(!spec_.layeredContent) {invalidate();return;}
    // Нарисованные строки — видимые и те, что на полотне слоя (до высоты видимого выше и ниже): только у них картинка
    // устарела; остальные нарисуются уже с новой, когда до них дойдут
    if (!view_ || !hwnd_) return;
    const int n = (int)view_->order.size();
    if (!n) return;
    const int px = iconPx();
    const float step = rowStep(), top = rowsTop(), S = drawScroll();
    const RectF area = rowsClip();
    const int first = std::clamp((int)std::floor((area.y + S - area.h - top) / step), 0, n - 1);
    const int last = std::clamp((int)std::floor((area.bottom() + S + area.h - top) / step), 0, n - 1);
    const bool own = key.rfind(L"file:", 0) == 0; // свой значок файла (ThumbService: ownIconKey), иначе — значок типа
    int a = -1, b = -1;
    for (int i = first; i <= last; ++i) {
        const Item& it = view_->list->items[view_->order[i]];
        if (own ? it.ownIcon && ownIconKey(it, px) == key : typeIconKey(it, px) == key) {
            if (a < 0) a = i;
            b = i;
        }
    }
    if (a >= 0) invalidateScrolled(top + (float)a * step, top + (float)(b + 1) * step);
}

void FinderWindow::testIconArrived(size_t row) {
    if (!view_ || row >= view_->order.size()) return;
    iconArrived(typeIconKey(view_->list->items[view_->order[row]], iconPx()));
}

RectF FinderWindow::rowsClip() const {
    const auto& t = T();
    // Строки — под линией шапки (не под ней: линия полупрозрачная, строка под ней красила бы её) и выше кромки окна внизу
    // (кромку рисует каркас поверх всего) — так и у слоя строк ничего, кроме строк, в этой области нет
    const float top = heroLine_ + std::max(1.0f, std::round(pt(1)));
    const float bottom = std::floor(height_ - pt(0.5f) - std::max(1.0f, pt(t.windowRim)) * 0.5f);
    const float x0 = pt(t.sidebarInset + t.sidebarWidth);
    return RectF{x0, top, width_ - x0, std::max(0.0f, bottom - top)};
}

void FinderWindow::drawContent(ID2D1DeviceContext* d2d) {
    drawBrowser(d2d);
    if(!spec_.layeredContent) return;
    const Columns cols = columns();
    {
        ProfScope prof(this, kProfSub);
        drawHeader(d2d, cols);
    }
    // Строки — только видимые, в своей области (rowsClip; x — от края колонки, как слой содержимого). У окна со слоями
    // основа их не рисует — они в полотне и полосах (AppWindowLayers.cpp)
    if (!layerBase()) {
        const float S = drawScroll();
        const RectF area = rowsClip();
        d2d->PushAxisAlignedClip(D2D1::RectF(0, area.y, area.w, area.bottom()), D2D1_ANTIALIAS_MODE_ALIASED);
        drawRows(d2d, cols, RectF{0, area.y + S, area.w, area.h}, -S);
        d2d->PopAxisAlignedClip();
    }

    // Папка не открылась (нет доступа, нет такого пути) — подпись посередине, как у Finder

}

void FinderWindow::drawSidebarList(ID2D1DeviceContext* d2d) {
    const auto& t = T();
    const auto& f = FT();
    const FinderColors& fc = FC();
    const PrefsColors& c = C();
    const float scroll = sideScroll_.value();
    const bool active = isActive();
    int section = -1;
    for (size_t i = 0; i < places_.size(); ++i) {
        const Place& p = places_[i];
        const float y = placeY(i) - scroll;
        if (p.section != section) {
            // Заголовок раздела [A] 11 Bold, 50 %
            section = p.section;
            const float hy = y - pt(f.sideHeaderHeight);
            design().drawText(d2d, font(f.sideHeaderSize, DWRITE_FONT_WEIGHT_BOLD), section==0?L"Избранное":section==1?L"Места":L"Теги",
                              D2D1::RectF(pt(f.sideHeaderX), hy, pt(t.sidebarWidth), y), brush(active ? fc.sideHeader : c.sidebarTextInactive));
        }
        const RectF row{pt(f.sideRowInset), y, pt(t.sidebarWidth - f.sideRowInset * 2), pt(f.sideRowHeight)};
        if (row.bottom() < 0 || row.y > height_) continue;
        const bool sel = samePath(p.path,dropHint_.empty()?folder_:dropHint_);
        if (sel) fillRound(d2d, row, pt(f.sideRowRadius), fc.sideSelection);
        // Значок — символ SF цвета акцента [A] (у окна не в фокусе — серый); нет шрифта символов — значок из выгрузки Mac
        const Color iconColor = active ? c.sidebarSelection : c.sidebarTextInactive;
        const D2D1_POINT_2F ic = D2D1::Point2F(pt(f.sideIconX), row.cy());
        bool drawn = false;
        if(p.section==2 && !p.path.empty() && p.path.back()>=L'0' && p.path.back()<=L'8') {
            badges(d2d,1u<<(p.path.back()-L'0'),ic.x,ic.y,pt(5));drawn=true;
        }
        if (!design().hasSymbols() && !p.macIcon.empty()) {
            const std::wstring png = appleicons::asset(L"CoreTypes-icns", p.macIcon + L"@32.png");
            if (ID2D1Bitmap* b = png.empty() ? nullptr : pngBitmap(png)) {
                const float s = pt(f.sideIconSize + 4);
                d2d->DrawBitmap(b, D2D1::RectF(ic.x - s / 2, ic.y - s / 2, ic.x + s / 2, ic.y + s / 2), active ? 1.0f : 0.5f,
                                D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
                drawn = true;
            }
        }
        if (!drawn) design().drawSymbol(d2d, p.symbol, ic, pt(f.sideIconSize), brush(iconColor), DWRITE_FONT_WEIGHT_MEDIUM);
        // Подпись [A] 13 Medium; выбранная — цветом акцента
        const Color textColor = !active ? c.sidebarTextInactive : sel ? c.sidebarSelection : c.label;
        const Font tf = font(f.sideTextSize, DWRITE_FONT_WEIGHT_MEDIUM);
        const D2D1_RECT_F tr = D2D1::RectF(pt(f.sideTextX), row.y, row.right() - pt(4), row.bottom());
        if (p.uiString) design().drawText(d2d, tf, p.title, tr, brush(textColor));
        else design().drawTextRaw(d2d, tf, p.title, tr, brush(textColor)); // имя диска, пользователя — как есть
    }
}

void FinderWindow::drawToolbarContent(ID2D1DeviceContext* d2d, RectF nav) {
    const auto& t = T();
    // Заголовок — имя папки [A] 15 Bold через 14 после «‹ ›»; до групп справа
    const float x0 = nav.right() + pt(t.titleX);
    float x1 = width_ - pt(60);
    for (const LaidTool& g : layoutTools()) x1 = std::min(x1, g.group.x - pt(toolbarTheme().toolGroupGap));
    if (x1 <= x0 + pt(10) || title_.empty()) return;
    design().drawTextRaw(d2d, font(t.titleSize, DWRITE_FONT_WEIGHT_BOLD), title_, D2D1::RectF(x0, nav.y, x1, nav.bottom()),
                         brush(isActive() ? C().toolbarTitle : C().toolbarTitleInactive));
}

// ───────────────────────────── ввод ─────────────────────────────

bool FinderWindow::pressContent(UINT msg, float x, float y) {
    const auto& t = T();
    const float sideRight = pt(t.sidebarInset + t.sidebarWidth);
    if (x < sideRight) {
        // Боковая панель: переход — на нажатии (как у Mac)
        const int p = placeAt(x, y);
        if (p < 0) return false;
        if(ctrlDown()) newTab(places_[p].path);else navigate(places_[p].path);
        return true;
    }
    if (y < pt(t.toolbarHeight)) return false; // панель инструментов — тянет окно
    if(browserPress(msg,x,y)) return true;
    if (y < heroLine_) {
        pressHeader_ = headerAt(x, y);
        return true;
    }
    const bool ctrl = ctrlDown(), shift = shiftDown();
    const int r = browserRow(x,y);
    if (msg == WM_LBUTTONDBLCLK) {
        if (const Item* it = itemAt(r)) {
            selectOnly(r);
            openItem(*it);
        }
        return true;
    }
    if (r < 0) {
        // Пустое место — снять выделение
        if (!ctrl && !shift && !selected_.empty()) {
            selected_.clear();anchor_.clear();cursor_.clear();selectionChanged();
            ++rowsVersion_;
            invalidate();
        }
        return true;
    }
    const std::wstring& key = view_->keys[r];
    if (shift && !anchor_.empty()) {
        selectRange(indexOf(anchor_), r);
        cursor_ = key;
    } else if (ctrl) {
        if (!selected_.erase(key)) selected_.insert(key);
        ++rowsVersion_;
        anchor_ = cursor_ = key;
    } else if (selected_.count(key) && selected_.size() > 1) {
        // Нажали на одну из выделенных: остальные снимутся при отпускании (а не сразу — их можно будет тащить)
        pressRow_ = r;
        anchor_ = cursor_ = key;
    } else {
        selectOnly(r);
    }
    selectionChanged();
    if(!ctrl && !shift && selected_.count(key) && selected_.size()<=files::maxSelection) beginPull(-1,x,y);
    invalidate();
    return true;
}

void FinderWindow::releaseContent(float x, float y) {
    if (pressHeader_ >= 0) {
        pull_={};
        const int col = pressHeader_;
        pressHeader_ = -1;
        if (headerAt(x, y) == col) sortBy((SortKey)col);
    }
    if (pressRow_ >= 0) {
        const int r = pressRow_;
        pressRow_ = -1;
        if (browserRow(x,y) == r) selectOnly(r);
    }
}

void FinderWindow::cancelContentPress() {pull_={};pressRow_ = pressHeader_ = -1;}

bool FinderWindow::keyFirst(UINT msg, WPARAM wp) {
    if(filePanelKey(msg,wp)) return true;
    return runKey(msg,wp);
}

bool FinderWindow::keyContent(UINT msg, WPARAM wp) {
    const bool ctrl = ctrlDown(), shift = shiftDown();
    if (msg == WM_CHAR) {
        const wchar_t ch = (wchar_t)wp;
        if (ctrl || ch < 0x20 || ch == 0x7F) return false;
        // Пробел — Quick Look (потом); посреди набора — часть имени
        if (ch == L' ' && typeBuf_.empty()) return true;
        typeSelect(ch);
        return true;
    }
    if (msg != WM_KEYDOWN) return false;
    const int n = view_ ? (int)view_->order.size() : 0;
    const int cur = indexOf(cursor_);
    const int page = std::max(1, (int)((height_ - heroLine_) / rowStep()) - 1);
    switch (wp) {
    case VK_UP:
        if (ctrl) goUp();
        else if (n) moveCursor(cur < 0 ? n - 1 : cur - 1, shift);
        return true;
    case VK_DOWN:
        if (ctrl) openSelection();
        else if (n) moveCursor(cur < 0 ? 0 : cur + 1, shift);
        return true;
    case VK_HOME:
        if (n) moveCursor(0, shift);
        return true;
    case VK_END:
        if (n) moveCursor(n - 1, shift);
        return true;
    case VK_PRIOR:
        if (n) moveCursor(cur < 0 ? 0 : cur - page, shift);
        return true;
    case VK_NEXT:
        if (n) moveCursor(cur < 0 ? 0 : cur + page, shift);
        return true;
    case VK_F5:
        refresh();
        return true;
    case 'A':
        if (!ctrl || !view_) return false;
        selected_.clear();
        for (const auto& k : view_->keys) selected_.insert(k);
        ++rowsVersion_;
        invalidate();
        return true;
    }
    return false;
}

bool FinderWindow::contentMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result) {
    result = 0;
    if(fileMessage(msg,wp,lp,result) || browserMessage(msg,wp,lp,result)) return true;
    switch (msg) {
    case WM_FINDER_LISTING:
        if(auto p=folderInbox_.take();p && *p) onListing(std::move(*p));
        return true;
    case WM_FINDER_VIEW:
        if(auto p=viewInbox_.take();p && *p) onView(std::move(*p));
        return true;
    case WM_FINDER_PLACES:
        if(auto p=placesInbox_.take()) {placesLoaded_=p->ready;onPlaces(std::move(p->items));}
        return true;
    case WM_FINDER_RESOLVED:
        if(auto p=linkInbox_.take()) navigate(*p);
        return true;
    case WM_FINDER_CHANGED:
        // В папке что-то изменилось: перечитать, когда затихнет (копирование пишет файл много раз)
        if(watcher_.acknowledge(wp) && !changesWaiting_) {
            // Never postpone the first notification indefinitely during a copy.
            changesWaiting_=SetTimer(hwnd_,kTimerSettle,UINT(std::max(32.f,FT().watchSettleMs)),nullptr)!=0;
        }
        return true;
    case WM_TIMER:
        if (wp == kTimerSettle) {
            if(refreshing_) return true;
            KillTimer(hwnd_, kTimerSettle);
            if(changesWaiting_) {changesWaiting_=false;refresh();}
            return true;
        }
        if (wp == kTimerShow) {
            KillTimer(hwnd_, kTimerShow);
            if (showPending_) {
                showPending_ = false; // папка читается долго (сетевой диск) — окно показывается и без неё
                showWindow();
            }
            return true;
        }
        if (wp == kTimerKeepOld) {
            KillTimer(hwnd_, kTimerKeepOld);
            if (!listing_ || listing_->generation != generation_) {
                // Новая папка читается долго — прежние строки убрать, чтобы не путать
                view_.reset();
                selected_.clear();
                ++rowsVersion_;
                anchor_.clear();
                cursor_.clear();
                scroll_.jumpTo(0);
                layoutContent();
                invalidate();
            }
            return true;
        }
        return false;
    case WM_XBUTTONDOWN:
        result = TRUE;
        return true;
    case WM_XBUTTONUP:
        // Боковые кнопки мыши — назад и вперёд (привычка Windows)
        if (GET_XBUTTON_WPARAM(wp) == XBUTTON1) goBack();
        else if (GET_XBUTTON_WPARAM(wp) == XBUTTON2) goForward();
        result = TRUE;
        return true;
    case WM_DEVICECHANGE: {
        // Флешку извлекают: отпустить папку на ней, иначе Windows скажет «устройство используется»
        const auto* hdr = reinterpret_cast<const DEV_BROADCAST_HDR*>(lp);
        if (!hdr || hdr->dbch_devicetype != DBT_DEVTYP_HANDLE) return false;
        const auto* h = reinterpret_cast<const DEV_BROADCAST_HANDLE*>(lp);
        if (!watcher_.owns(h->dbch_handle)) return false;
        if (wp == DBT_DEVICEQUERYREMOVE || wp == DBT_DEVICEREMOVEPENDING || wp == DBT_DEVICEREMOVECOMPLETE) {
            TLOG("finder: volume being removed - stop watching");
            watcher_.stop(1000);
        }
        if (wp == DBT_DEVICEREMOVECOMPLETE) {
            // Тома нет — в домашнюю папку
            PWSTR home = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &home))) navigate(home);
            CoTaskMemFree(home);
        }
        result = TRUE;
        return true;
    }
    }
    return false;
}

// ───────────────────────────── самопроверка ─────────────────────────────

bool FinderWindow::settled() const {
    return listing_ && listing_->generation == generation_ && view_ && view_->serial == viewSerial_ && placesLoaded_ && fe_.thumbs->pending() == 0;
}

bool FinderWindow::folderShown() const {
    return listing_ && listing_->generation == generation_;
}

std::wstring FinderWindow::testRowName(size_t i) const {
    const Item* it = itemAt((int)i);
    return it ? it->name : L"";
}

std::wstring FinderWindow::testRowDisplay(size_t i) const {
    const Item* it = itemAt((int)i);
    return it ? it->display : L"";
}

std::wstring FinderWindow::testRowColumn(size_t i, int column) const {
    const Item* it = itemAt((int)i);
    if (!it) return L"";
    return column == 1 ? dateText(it->modified) : column == 2 ? sizeText(*it) : column == 3 ? it->kind : it->display;
}

std::vector<std::wstring> FinderWindow::testSelected() const {
    std::vector<std::wstring> out;
    if (!view_) return out;
    for (size_t r = 0; r < view_->keys.size(); ++r)
        if (selected_.count(view_->keys[r])) out.push_back(testRowName(r));
    return out;
}

RectF FinderWindow::testRowRect(size_t i) const {
    const auto& t = T();
    const Columns cols = columns();
    const float x0 = pt(t.sidebarInset + t.sidebarWidth);
    const RectF r{x0 + cols.left, (rowsTop() + (float)i * rowStep()) - drawScroll(), cols.right - cols.left, rowStep()};
    return RectF{r.x / scale_, r.y / scale_, r.w / scale_, r.h / scale_};
}

RectF FinderWindow::testHeaderRect(int column) const {
    const auto& t = T();
    const Columns cols = columns();
    const float x0 = pt(t.sidebarInset + t.sidebarWidth);
    const RectF r{x0 + cols.x[column], listTop(), cols.x[column + 1] - cols.x[column], heroLine_ - listTop()};
    return RectF{r.x / scale_, r.y / scale_, r.w / scale_, r.h / scale_};
}

RectF FinderWindow::testPlaceRect(size_t i) const {
    const RectF r = placeRect(i);
    return RectF{r.x / scale_, r.y / scale_, r.w / scale_, r.h / scale_};
}

void FinderWindow::testXButton(bool forward) {
    LRESULT r = 0;
    contentMessage(WM_XBUTTONUP, MAKEWPARAM(0, forward ? XBUTTON2 : XBUTTON1), 0, r);
}

void FinderWindow::testClickRow(size_t row, bool ctrl, bool shift, bool dbl) {
    testMods_ = (ctrl ? 1 : 0) | (shift ? 2 : 0);
    const RectF r = testRowRect(row);
    if (dbl) testDoubleClick(r.x + 60, r.cy());
    else testClick(r.x + 60, r.cy());
    testMods_ = -1;
}

void FinderWindow::testKeyMods(UINT msg, WPARAM wp, bool ctrl, bool shift) {
    testMods_ = (ctrl ? 1 : 0) | (shift ? 2 : 0);
    testKey(msg, wp);
    testMods_ = -1;
}

std::string FinderWindow::testDescribe() const {
    char b[256];
    snprintf(b, sizeof(b), "folder %s, %zu rows, %zu selected, listing %.1f ms", narrow(folder_).c_str(), testRows(), selected_.size(),
             listing_ ? listing_->ms : -1.0);
    return b;
}

} // namespace tahoe::finder
