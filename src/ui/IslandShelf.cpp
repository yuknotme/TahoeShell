// «Остров»: полка файлов (приём перетаскиванием, вынос наружу, действия), окно-полоса у края экрана, снимки экрана
#include "ui/Island.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "platform/CaptureVisibility.h"
#include "platform/ClipboardBitmap.h"
#include "platform/Launcher.h"
#include "platform/ShellOps.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>

namespace tahoe {

namespace {

constexpr wchar_t kEdgeClass[] = L"TahoeShell.IslandEdge";
constexpr UINT_PTR kEdgeReveal = 1;
constexpr UINT_PTR kEdgeSaving = 2;

std::wstring fileName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    return name.empty() ? path : name;
}

std::wstring exeOfPid(DWORD pid) {
    std::wstring name;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, buf, &n)) name = buf;
        CloseHandle(h);
    }
    return toLower(fileName(name));
}

} // namespace

// Обычные файлы — ссылками, оригиналы остаются на месте. Изображение браузера — собственной копией.
class IslandDropTarget : public IDropTarget {
public:
    explicit IslandDropTarget(Island* owner,bool pad=false) : owner_(owner),pad_(pad) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *out = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL pt, DWORD* effect) override {
        accepted_ = false;
        if (!data || owner_->suppressed_ || owner_->draggingOut_ || !owner_->env_.cfg->theme().island.shelf || !owner_->env_.cfg->theme().island.enabled) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        const auto kind=shelfimage::probe(data);
        const auto& t=owner_->env_.cfg->theme().island;
        content_=kind==shelfimage::Kind::Image || kind==shelfimage::Kind::Link || (kind==shelfimage::Kind::Text && t.shelfNotes);
        paths_.clear();
        if(kind==shelfimage::Kind::Files) paths_=shelfimage::paths(data);
        effect_=(*effect&DROPEFFECT_COPY)?DROPEFFECT_COPY:(*effect&DROPEFFECT_LINK);
        if((!content_ && paths_.empty()) || !effect_) {*effect=DROPEFFECT_NONE;return S_OK;}
        accepted_=true;
        if(pad_) {
            owner_->padOver_=true;
            owner_->shelfPad_.hover({pt.x,pt.y});
        } else {
            owner_->dropImage_=content_;
            owner_->dropPaths_=paths_;
            owner_->beginDrop();
            owner_->dropOver({pt.x,pt.y});
        }
        *effect = effect_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt, DWORD* effect) override {
        if (!accepted_) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        if(pad_) owner_->shelfPad_.hover({pt.x,pt.y});
        else owner_->dropOver(POINT{pt.x, pt.y});
        *effect = effect_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if(accepted_ && pad_) {owner_->padOver_=false;owner_->shelfPad_.resetHover();}
        else if(accepted_) owner_->endDrop(false,{});
        paths_.clear();
        accepted_ = false;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL pt, DWORD* effect) override {
        if (!accepted_) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        accepted_ = false;
        const auto& prefs=owner_->env_.cfg->theme().island;
        const auto index=pad_?owner_->shelfPad_.at({pt.x,pt.y}):owner_->currentBoard_;
        const bool valid=data && !owner_->suppressed_ && (!pad_ || (owner_->shelfPad_.isOpen() && prefs.shelfShake)) && prefs.enabled && prefs.shelf && (*effect&effect_);
        if(pad_) owner_->dismissShelfPad();
        if(!valid || owner_->board(index).size()+std::max<size_t>(paths_.size(),1)>shelf::capacity) {
            if(!pad_) owner_->endDrop(false,{});
            if(valid) owner_->showHud(Island::Hud::Info,0,false,lang::tr(L"Полка заполнена"),IslandIcon::Inbox);
            *effect=DROPEFFECT_NONE;
            return S_OK;
        }
        if(index!=owner_->currentBoard_) owner_->switchBoard(index); // active board before launch
        if(content_) {
            auto e=owner_->imageImporter_.start(owner_->edge_,owner_->shelfImages_,data,effect_,index,owner_->shelfGeneration_[index],prefs.shelfNotes);
            if(!pad_) owner_->endDrop(false,{});
            if (e != shelfimage::Error::None) {
                owner_->shelfImageMessage(e);
                *effect = DROPEFFECT_NONE;
                return S_OK;
            }
            if (owner_->imageImporter_.busy())
                SetTimer(owner_->edge_, kEdgeSaving, (UINT)std::max(1.0, owner_->env_.cfg->motion().island.revealDelay * 1000), nullptr);
        } else {
            if(!pad_) owner_->endDrop(true,paths_);
            else {owner_->shelfAdd(paths_);owner_->showShelfDrop();}
        }
        paths_.clear();
        *effect = effect_;
        return S_OK;
    }

private:
    Island* owner_;
    bool pad_=false,content_=false;
    std::vector<std::wstring> paths_;
    DWORD effect_ = DROPEFFECT_NONE;
    std::atomic<ULONG> refs_{1};
    bool accepted_ = false;
};

// ───────────────────────── окно-полоса у края ─────────────────────────

LRESULT CALLBACK Island::edgeProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
    auto self = reinterpret_cast<Island*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_MOUSEMOVE:
        // Простой «при наведении»: курсор упёрся в верх посередине — вырез выплывает
        if (self->env_.cfg->theme().island.idle == "hover" && !self->revealed_ && self->view_ == View::None)
            SetTimer(hwnd, kEdgeReveal, (UINT)std::max(1.0, self->env_.cfg->motion().island.revealDelay * 1000), nullptr);
        return 0;
    case WM_TIMER:
        if(wp==kPadClose) {
            if(!self->shelfPad_.isOpen() || GetTickCount64()-self->padOpened_>30000 ||
               (!(GetAsyncKeyState(VK_LBUTTON)&0x8000) && !self->padOver_)) self->dismissShelfPad();
            return 0;
        }
        if(wp==kShelfExpire) {self->expireShelf(shelf::now());return 0;}
        if (wp == kEdgeSaving) {
            KillTimer(hwnd, kEdgeSaving);
            if (self->imageImporter_.busy()) self->shelfImageMessage(shelfimage::Error::None);
            return 0;
        }
        if (wp == kEdgeReveal) {
            KillTimer(hwnd, kEdgeReveal);
            POINT c{};
            RECT r{};
            GetCursorPos(&c);
            GetWindowRect(hwnd, &r);
            InflateRect(&r, 0, 6);
            if (PtInRect(&r, c)) {
                self->revealed_ = true;
                self->apply();
                self->armLeave(self->env_.cfg->motion().island.leaveDelay * 4);
            }
        }
        return 0;
    case WM_CLIPBOARDUPDATE:
        self->clipboardChanged();
        return 0;
    case WM_APP_SCREENSHOT: {
        auto path=self->snipJobs_.take();
        if (path && !path->empty() && self->env_.cfg->theme().island.screenshots) self->screenshotSaved(*path);
        return 0;
    }
    case WM_APP_SHELF_EXPORT: self->shelfExportReady();return 0;
    case WM_APP_SHELF_IMAGE:
        self->shelfImageReady();
        return 0;
    default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void Island::openShelfPad(POINT p,const MonitorInfo& monitor) {
    const auto& t=env_.cfg->theme().island;
    if(!edge_ || !t.enabled || !t.shelf || !t.shelfShake || draggingOut_ || suppressed_ || capture_.on || shelfPad_.isOpen()) return;
    std::array<unsigned,shelf::boards> counts{};
    for(unsigned i=0;i<shelf::boards;++i) counts[i]=unsigned(board(i).size());
    shelfPad_.present(p,monitor,currentBoard_,counts);
    auto hit=shelfPad_.inputWindow();
    if(!hit) {shelfPad_.hide(false);return;}
    if(!padDrop_) {
        padDrop_=new IslandDropTarget(this,true);
        if(FAILED(RegisterDragDrop(hit,padDrop_))) {
            padDrop_->Release();padDrop_=nullptr;
            shelfPad_.hide(false);return;
        }
    }
    padOpened_=GetTickCount64();
    if(!testMode()) SetTimer(edge_,kPadClose,85,nullptr);
    shelfPad_.raise();
}

void Island::dismissShelfPad() {
    if(edge_) KillTimer(edge_,kPadClose);
    padOver_=false;
    if(shelfPad_.isOpen()) shelfPad_.hide(false);
}

void Island::stopShelfPad() {
    dismissShelfPad();
    if(padDrop_) {
        if(auto hit=shelfPad_.inputWindow()) RevokeDragDrop(hit);
        padDrop_->Release();padDrop_=nullptr;
    }
    if(shelfPad_.inputWindow()) shelfPad_.destroy();
}

void Island::createEdge() {
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = edgeProc;
        wc.hInstance = inst;
        wc.lpszClassName = kEdgeClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        registered = true;
    }
    if (edge_) return;
    edge_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP, kEdgeClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr,
                            nullptr, inst, this);
    if (!edge_) return;
    if(!testMode()) AddClipboardFormatListener(edge_);
    edgeDrop_ = new IslandDropTarget(this);
    if (FAILED(RegisterDragDrop(edge_, edgeDrop_))) TLOG("island: edge RegisterDragDrop failed");
}

void Island::updateEdge() {
    // Окно ввода острова принимает файлы само; полоса — пока выреза нет на экране
    if (HWND hit = inputWindow(); hit && !drop_) {
        drop_ = new IslandDropTarget(this);
        if (FAILED(RegisterDragDrop(hit, drop_))) TLOG("island: RegisterDragDrop failed");
    }
    if (!edge_) return;
    const auto& t = env_.cfg->theme().island;
    // Пока файл держат над полосой (dropping_) — она остаётся: форма острова начинается на capsuleGap ниже края, и курсор у
    // самого края после её ухода оказывался ни над чем — DragLeave → вид «ничего» → полоса снова → DragEnter → … (вырез
    // «хлопал», пока файл держат у края) [аудит 09.11]
    const bool want = t.enabled && !suppressed_ && haveMonitor_ && (view_ == View::None || dropping_) && (t.idle == "hover" || t.shelf);
    if (!want) {
        if (IsWindowVisible(edge_)) ShowWindow(edge_, SW_HIDE);
        return;
    }
    const float s = env_.cfg->scaleFor(monitor_.scale) * t.sizeScale();
    const int w = (int)std::lround((t.idleWidth + 2 * t.gapPadding) * s), h = std::max(2, (int)std::lround(2 * monitor_.scale));
    const int x = monitor_.rect.left + ((monitor_.rect.right - monitor_.rect.left) - w) / 2;
    SetWindowPos(edge_, HWND_TOPMOST, x, monitor_.rect.top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void Island::shutdown() {
    stopShelfPad();
    appNameWriter_.waitIdle(std::chrono::milliseconds(250));
    appNameWriter_.close();
    snipJobs_.close();
    exports_.wait(std::chrono::milliseconds(1500));
    exports_.close();
    imageImporter_.cancel();
    if(!env_.cfg->theme().island.shelfPersist)
        for(unsigned i=0;i<shelf::boards;++i) for(const auto& item:board(i)) forgetItem(item);
    saveShelf();
    shelfWriter_.waitIdle(std::chrono::milliseconds(1500));
    shelfWriter_.close();
    if (HWND hit = inputWindow(); hit && drop_) RevokeDragDrop(hit);
    if (drop_) drop_->Release();
    drop_ = nullptr;
    if (edge_) {
        RevokeDragDrop(edge_);
        RemoveClipboardFormatListener(edge_);
        DestroyWindow(edge_);
        edge_ = nullptr;
    }
    if (edgeDrop_) edgeDrop_->Release();
    edgeDrop_ = nullptr;
}

void Island::testReset() {
    banners_.clear();
    missed_.clear();
    unseen_ = 0;
    hud_.on = false;
    timerTotal_ = 0;
    timerPaused_ = -1;
    stopwatchOn_ = stopwatchRunning_ = timerPicker_ = false;
    stopwatchAcc_=0;
    preferredClock_=Act::Timer;
    runShown_=watchShown_={};
    shelf_.clear();
    for(auto& list:storedBoards_) list.clear();
    currentBoard_=0;shelfUndo_.clear();shelfAnchor_=-1;
    history_.clear();
    photoCache_.clear();
    pictureCache_.clear();
    downloads_.clear();finished_.clear();transferFocus_=transferIndex_=0;transferWheel_=0;transferTilesDirty_=true;
    expanded_ = dropping_ = revealed_ = false;
    testActions_.clear();
    apply();
}

void Island::armLeave(double seconds) {
    if (HWND hit = inputWindow()) SetTimer(hit, 2 /*kTimerLeave*/, (UINT)std::max(1.0, seconds * 1000), nullptr);
}

// ───────────────────────── приём файлов ─────────────────────────

void Island::beginDrop() {
    dropping_ = true;
    apply();
}

void Island::dropOver(POINT screen) {
    // Вырез тянется к курсору, «примагничивая» файл, — не дальше magnet
    const auto& t = env_.cfg->theme().island;
    const float mid = (float)(monitor_.rect.left + monitor_.rect.right) * 0.5f;
    const float pull = std::clamp(((float)screen.x - mid) * t.magnetPull, -px(t.magnet), px(t.magnet));
    magnet_.setTarget(pull, spring(env_.cfg->motion().island.magnet));
    invalidate();
}

void Island::endDrop(bool dropped, const std::vector<std::wstring>& paths) {
    dropping_ = false;
    dropImage_ = false;
    magnet_.setTarget(0, spring(env_.cfg->motion().island.magnet));
    if (dropped && !paths.empty()) {
        shelfAdd(paths);
        showShelfDrop();
    } else {
        apply();
    }
    dropPaths_.clear();
}

// ───────────────────────── полка ─────────────────────────

void Island::showShelfDrop() {
    expanded_ = true;
    page_ = Page::Shelf;
    apply();
    armLeave(env_.cfg->motion().island.leaveDelay * 5);
}

void Island::shelfImageMessage(shelfimage::Error error) {
    Banner b;
    b.kind = BannerKind::Shelf;
    using enum shelfimage::Error;
    switch (error) {
    case None: b.text = lang::tr(L"Сохраняю на полку…"); break;
    case Network: b.text = lang::tr(L"Не удалось получить фото"); break;
    case TooLarge: b.text = lang::tr(L"Слишком большой файл"); break;
    case Storage: b.text = lang::tr(L"Не удалось сохранить на полку"); break;
    case Busy: b.text = lang::tr(L"Дождитесь окончания загрузки"); break;
    default: b.text = lang::tr(L"Этот формат не поддерживается"); break;
    }
    pushBanner(std::move(b));
}

void Island::shelfImageReady() {
    auto ready = imageImporter_.take();
    if (ready.empty()) return;
    if (!imageImporter_.busy()) {
        KillTimer(edge_, kEdgeSaving);
        std::erase_if(banners_, [](const Banner& b) { return b.kind == BannerKind::Shelf && b.text == lang::tr(L"Сохраняю на полку…"); });
    }
    for (const auto& result : ready) {
        if (!env_.cfg->theme().island.shelf || !env_.cfg->theme().island.enabled || result.board>=shelf::boards || result.generation!=shelfGeneration_[result.board]) {
            shelfimage::discard(shelfImages_, result.path, result.identity);
            continue;
        }
        if (result.error != shelfimage::Error::None) {
            shelfImageMessage(result.error);
            continue;
        }
        if(!shelfAdd({result.path},result.identity,int(result.board),&result)){
            shelfimage::discard(shelfImages_,result.path,result.identity);
            continue;
        }
        if (result.board==currentBoard_ && !suppressed_ && !dropping_ && (!expanded_ || page_==Page::Shelf)) showShelfDrop();
    }
}

void Island::testShelfAdd(const std::vector<std::wstring>& paths) { shelfAdd(paths); }

void Island::testShelfClear() {
    if (isolatedShelf_) { clearShelf(); return; }
    shelf_.clear();
    shelfScroll_ = 0;
    apply();
}

IDropTarget* Island::testPadTarget() const {return testMode()?padDrop_:nullptr;}

bool Island::testShelfDrop(IDataObject* data, const std::wstring& testDir, DWORD offered) {
    if (!edgeDrop_ || !data || testDir.empty() || (!shelfRoot_.empty() && !isolatedShelf_)) return false;
    isolatedShelf_ = true;
    shelfRoot_ = testDir;
    shelfImages_ = testDir + L"\\ShelfImages";
    const POINTL pos{(monitor_.rect.left + monitor_.rect.right) / 2, monitor_.rect.top};
    DWORD effect = offered;
    edgeDrop_->DragEnter(data, MK_LBUTTON, pos, &effect);
    if (!effect) return false;
    edgeDrop_->DragOver(MK_LBUTTON, pos, &effect);
    edgeDrop_->Drop(data, 0, pos, &effect);
    return (effect == DROPEFFECT_COPY || effect == DROPEFFECT_LINK) && (effect & offered);
}

void Island::testReloadShelf() {
    if (!isolatedShelf_) return;
    for(auto& s:storedBoards_) s.clear();
    shelf_.clear();
    shelfLoaded_ = false;
    loadShelf();
    apply();
}

void Island::forgetItem(const ShelfItem& item) {
    if (lastShelfPath_ == item.path) lastShelfPath_.clear();
    const auto key = L"file:" + item.path;
    iconCache_.erase(key);
    iconUsed_.erase(key);
    iconTile_.erase(key);
    std::erase_if(iconWait_, [&](const auto& request) { return request.second == key; });
    if (!item.imageId.empty()) shelfimage::discard(shelfImages_, item.path, item.imageId);
}

void Island::clearShelf() {
    ++shelfGeneration_[currentBoard_];
    std::erase_if(shelf_,[&](const auto& item) {
        if(item.pinned) return false;
        rememberShelf(item,currentBoard_);
        forgetItem(item);
        return true;
    });
    shelfGhosts_.clear();shelfAnchor_=-1;
    shelfScroll_=0;
    pressed_=hot_={};
    saveShelf();
    apply();
}

std::vector<int> Island::shelfSelection() const {
    std::vector<int> out;
    for (size_t i = 0; i < shelf_.size(); ++i)
        if (shelf_[i].selected) out.push_back((int)i);
    return out;
}

void Island::shelfRemove(const std::vector<int>& index) {
    std::vector<int> sorted = index;
    std::sort(sorted.rbegin(), sorted.rend());
    sorted.erase(std::unique(sorted.begin(),sorted.end()),sorted.end());
    shelfAnchor_=-1;
    const bool shown = view_ == View::Expanded && page_ == Page::Shelf && !reducedMotion();
    for (int i : sorted)
        if (i >= 0 && i < (int)shelf_.size()) {
            if (shown) {
                ShelfGhost g{shelf_[i], (float)shelf_[i].slot.value()};
                g.item.hover.snap(0);
                g.item.selected = false;
                g.fade.setTarget(0, spring(env_.cfg->motion().island.tileOut));
                shelfGhosts_.push_back(std::move(g));
            }
            if(shelfGhosts_.size()>12) shelfGhosts_.erase(shelfGhosts_.begin());
            rememberShelf(shelf_[i],currentBoard_);
            forgetItem(shelf_[i]);
            shelf_.erase(shelf_.begin() + i);
        }
    // Прокрутка — не дальше нового конца ряда (а не в начало: убрали плитку в конце — соседние остаются на виду)
    const auto& t = env_.cfg->theme().island;
    const int n = shownDownloads() + (int)shelf_.size();
    const float content = n * px(t.tile) + std::max(0, n - 1) * px(t.tileGap);
    shelfScroll_ = std::clamp(shelfScroll_, 0.0f, std::max(0.0f, content - ((float)w_.target() - 2 * px(t.margin))));
    hot_ = Hit{}; // под курсором теперь соседняя плитка — её подсветит следующее движение мыши
    saveShelf();
    apply();
}

void Island::noticeLayout() {
    const auto& mo = env_.cfg->motion().island;
    const bool shown = view_ == View::Expanded && page_ == Page::Notices && moveNotices();
    for (size_t i = 0; i < history_.size(); ++i) {
        NoticeRow& row = history_[i];
        const double at = (double)i;
        if (!row.placed) {
            row.placed = true;
            row.slot.setEpsilon(0.002);
            row.appear.setEpsilon(0.002);
            // New cards enter in the space that is opening above the previous
            // first row. Hit testing reads the same physical slot as drawing.
            row.slot.snap(shown ? at-.27 : at);
            if (shown) row.slot.setTarget(at,spring(mo.tileSlide));
            row.appear.snap(shown ? 0 : 1);
            if (shown) row.appear.setTarget(1, spring(mo.tile));
        } else if (!shown) {
            row.slot.snap(at);
            row.appear.snap(1);
        } else if (row.slot.target() != at) {
            row.slot.setTarget(at, spring(mo.tileSlide));
        }
    }
}

void Island::shelfLayout(bool snap) {
    // Места плиток: загрузки — первыми, файлы — за ними; плитка съезжает к своему месту пружиной (убрали соседнюю, закончилась
    // загрузка), число плиток в ряду — тоже (ряд посередине узкой полки сдвигается плавно)
    const auto& mo = env_.cfg->motion().island;
    const int downloads = shownDownloads();
    for (size_t i = 0; i < shelf_.size(); ++i) {
        const double at = (double)(downloads + (int)i);
        if (snap) shelf_[i].slot.snap(at);
        else if (shelf_[i].slot.target() != at) shelf_[i].slot.setTarget(at, spring(mo.tileSlide));
    }
    const double n = (double)(downloads + (int)shelf_.size());
    if (snap || shelfCount_.value() < 0.5) shelfCount_.snap(n);
    else if (shelfCount_.target() != n) shelfCount_.setTarget(n, spring(mo.tileSlide));
}

std::pair<std::wstring, std::wstring> Island::twoLineName(const std::wstring& name, float width, bool raw) const {
    const auto& t = env_.cfg->theme().island;
    const float size = t.captionSize;
    const std::wstring key = name + L'\x1f' + std::to_wstring((int)width) + (raw ? L"r" : L"");
    if (auto it = nameCache_.find(key); it != nameCache_.end()) return it->second;
    if (nameCache_.size() > 400) nameCache_.clear();
    auto fits = [&](const std::wstring& str) { return textWidth(str, size, DWRITE_FONT_WEIGHT_MEDIUM, raw) <= width; };
    auto done = [&](std::wstring a, std::wstring b) { return nameCache_[key] = {std::move(a), std::move(b)}; };
    if (fits(name)) return done(name, std::wstring());
    // Вторая строка не влезает — «…» в её середине, конец имени (расширение и несколько знаков перед ним) виден
    const size_t dot = name.find_last_of(L'.');
    auto squeeze = [&](const std::wstring& rest) {
        if (fits(rest)) return rest;
        size_t keep = dot != std::wstring::npos && name.size() - dot < rest.size() ? name.size() - dot : 0;
        while (keep + 1 < rest.size() && textWidth(rest.substr(rest.size() - keep - 1), size, DWRITE_FONT_WEIGHT_MEDIUM, raw) <= width * 0.5f) ++keep;
        // Конец — не с точки и не с пробела: «экра…05.png», а не «экра….05.png»
        while (keep > 1 && (rest[rest.size() - keep] == L'.' || rest[rest.size() - keep] == L' ') && rest.size() - keep != dot - (name.size() - rest.size())) --keep;
        const std::wstring tail = rest.substr(rest.size() - keep);
        size_t head = 0;
        while (head + keep < rest.size() && fits(rest.substr(0, head + 1) + L"…" + tail)) ++head;
        return rest.substr(0, head) + L"…" + tail;
    };
    // [≈ Finder] Первая строка — самое длинное начало до переноса (после пробела, «_», «-» и перед расширением), что влезает;
    // вторая — остальное
    for (size_t i = name.size() - 1; i >= 1; --i) {
        const wchar_t prev = name[i - 1];
        if (!(prev == L' ' || prev == L'_' || prev == L'-' || (dot != std::wstring::npos && i == dot))) continue;
        std::wstring first = name.substr(0, i);
        while (!first.empty() && first.back() == L' ') first.pop_back();
        if (first.empty() || !fits(first)) continue;
        std::wstring rest = name.substr(i);
        while (!rest.empty() && rest.front() == L' ') rest.erase(rest.begin());
        return done(first, squeeze(rest));
    }
    // Переноса нет — по буквам: первая строка — сколько влезает
    size_t head = 0;
    while (head < name.size() && fits(name.substr(0, head + 1))) ++head;
    head = std::max<size_t>(head, 1);
    return done(name.substr(0, head), squeeze(name.substr(head)));
}

void Island::shelfExport(shelfops::Mode mode,const std::wstring& folder) {
    if(draggingOut_ || (testMode() && (!isolatedShelf_ || folder.empty()))) return;
    const auto index=currentBoard_;
    const auto generation=shelfGeneration_[index];
    std::vector<std::wstring> files;
    for(int i:shelfSelection()) {
        const auto& it=shelf_[i];
        if(it.missing || (!it.imageId.empty() && !shelfimage::ownsCopy(shelfImages_,it.path,it.imageId))) return;
        files.push_back(it.path);
    }
    if(files.empty()) return;
    if(!exports_.submit(edge_,WM_APP_SHELF_EXPORT,[index,generation,mode,folder,files=std::move(files)](shelfops::Exported& out) {
        out.mode=mode;out.board=index;out.generation=generation;
        shelfops::run(out,files,folder,folder.empty());
    })) showHud(Hud::Info,0,false,lang::tr(L"Полка занята"),IslandIcon::Copy);
}

void Island::shelfExportReady() {
    auto done=exports_.take();
    if(!done || done->cancelled || done->board>=shelf::boards ||
       done->generation!=shelfGeneration_[done->board] || !env_.cfg->theme().island.shelf) return;
    if(done->mode==shelfops::Mode::Zip && !done->written.empty()) shelfAdd(done->written,{},int(done->board));
    if(testMode()) {testActions_+="export"+std::to_string(done->completed)+" ";return;}
    const bool ok=done->requested && done->completed==done->requested;
    if(ok && done->written.size()==1) revealInExplorer(done->written.front());
    else showHud(Hud::Info,0,false,lang::tr(ok?L"Сохранено в папку":L"Не всё удалось сохранить"),ok?IslandIcon::Check:IslandIcon::Copy);
}

void Island::shelfAction(int which) {
    if (shelf_.empty()) return;
    std::vector<int> sel = shelfSelection();
    if (sel.empty())
        for (size_t i = 0; i < shelf_.size(); ++i) sel.push_back((int)i); // ничего не выбрано — все
    std::vector<std::wstring> paths;
    for (int i : sel)
        if (!shelf_[i].missing && (shelf_[i].imageId.empty() || which>=4 ||
            shelfimage::ownsCopy(shelfImages_,shelf_[i].path,shelf_[i].imageId))) paths.push_back(shelf_[i].path);
    static const char* names[] = {"open", "reveal", "path", "zip", "remove", "clear"};
    if (testMode()) {
        testActions_ += std::string(names[std::clamp(which, 0, 5)]) + " ";
        if (which == 4) shelfRemove(sel);
        if (which == 5) testShelfClear();
        return;
    }
    switch (which) {
    case 0:
        if (paths.size() > 10) paths.resize(10); // не открыть случайно сотню окон
        shellops::open(paths);
        break;
    case 1:
        if (!paths.empty()) revealInExplorer(paths.front());
        break;
    case 2: shellops::copyPathsAsText(paths); break;
    case 3: shelfExport(shelfops::Mode::Zip);break;
    case 4: shelfRemove(sel); break;
    case 5: clearShelf(); break;
    }
}

namespace {
MenuItem boardChoice(const wchar_t* title,const char* icon,std::function<void()> action,bool enabled=true) {
    MenuItem m;
    m.title=lang::tr(title);m.raw=true;m.icon=icon;m.action=std::move(action);m.enabled=enabled;
    return m;
}
}

void Island::shelfMore(POINT screen) {
    if (!onMenu) return;
    std::vector<MenuItem> items;
    const auto current=currentBoard_;
    items.push_back(boardChoice(L"Выбрать всё","checkmark.circle",[this,current]{
        if (current!=currentBoard_) return;
        for(auto& x:shelf_) x.selected=true;
        invalidate();
    },!shelf_.empty()));
    items.back().shortcut=L"Ctrl+A";
    items.push_back(boardChoice(L"Вернуть последний файл","arrow.uturn.backward",[this]{restoreShelf();},!shelfUndo_.empty()));
    items.back().shortcut=L"Ctrl+Z";
    items.push_back(MenuItem::sep());
    for(unsigned i=0;i<shelf::boards;++i) {
        auto it=boardChoice(shelf::title(i),"tray",[this,i]{switchBoard(i);});
        it.checked=i==current;
        it.shortcut=L"Ctrl+"+std::to_wstring(i+1);
        items.push_back(std::move(it));
    }
    onMenu(std::move(items),screen);
}

void Island::shelfMenu(int index,POINT screen) {
    if(index<0 || index>=int(shelf_.size()) || !onMenu) return;
    if(!shelf_[index].selected) selectTile(index,false,false);
    const auto sel=shelfSelection();
    std::vector<uint64_t> ids;
    for(int i:sel) ids.push_back(shelf_[i].id);
    auto safe=[this,which=currentBoard_,sel,ids=std::move(ids)](std::function<void()> fn) {
        return [this,which,sel,ids,fn=std::move(fn)] {
            if(currentBoard_!=which || draggingOut_ || shelfSelection()!=sel) return;
            for(size_t j=0;j<ids.size();++j) if(shelf_[sel[j]].id!=ids[j]) return;
            fn();
        };
    };
    const auto& x=shelf_[index];
    const bool ok=std::all_of(sel.begin(),sel.end(),[&](int i){return !shelf_[i].missing;});
    const bool pinned=std::all_of(sel.begin(),sel.end(),[&](int i){return shelf_[i].pinned;});
    std::vector<MenuItem> items;
    if(onShelfPreview) {
        items.push_back(boardChoice(L"Быстрый просмотр","eye",safe([this,index]{shelfPreview(index);}),!x.missing));
        items.back().shortcut=lang::tr(L"Пробел");
    }
    items.push_back(boardChoice(L"Открыть","arrow.up.forward.app",safe([this,index,link=sel.size()==1 && x.link]{
        if(link) shelfLaunch(index);
        else shelfAction(0);
    }),ok));
    items.push_back(boardChoice(L"Показать в Проводнике","folder",safe([this]{shelfAction(1);}),ok));
    if(x.note && sel.size()==1) items.push_back(boardChoice(x.link?L"Скопировать ссылку":L"Скопировать текст","doc.on.doc",safe([this,index]{
        const auto& item=shelf_[index];
        auto value=shelfimage::readNote(shelfImages_,item.path,item.imageId);
        if(!testMode() && !value.empty()) shellops::copyText(value,inputWindow());
    }),ok));
    items.push_back(boardChoice(L"Скопировать путь","doc.on.doc",safe([this]{shelfAction(2);}),ok));
    using Mode=shelfops::Mode;
    items.push_back(boardChoice(L"Сохранить в папку…","square.and.arrow.down",safe([this]{shelfExport(Mode::Copy);}),ok));
    if(ok && std::all_of(sel.begin(),sel.end(),[&](int i){return !shelf_[i].dir && shelfops::convertible(shelf_[i].path);})) {
        auto convert=boardChoice(L"Преобразовать фото","photo",{});
        for(auto [title,mode]:{std::pair{L"PNG",Mode::Png},std::pair{L"JPEG",Mode::Jpeg},std::pair{L"WebP",Mode::Webp}})
            convert.children.push_back(boardChoice(title,"photo",safe([this,mode]{shelfExport(mode);})));
        items.push_back(std::move(convert));
    }
    items.push_back(boardChoice(L"Сжать в ZIP…","doc.zipper",safe([this]{shelfExport(Mode::Zip);}),ok));
    items.push_back(MenuItem::sep());
    items.push_back(boardChoice(pinned?L"Открепить":L"Закрепить",pinned?"pin.slash":"pin",safe([this,pinned]{pinSelection(!pinned);})));
    auto move=boardChoice(L"Переместить на полку","tray.2",{});
    for(unsigned i=0;i<shelf::boards;++i) if(i!=currentBoard_)
        move.children.push_back(boardChoice(shelf::title(i),"tray",safe([this,i]{moveToBoard(i);})));
    items.push_back(std::move(move));
    items.push_back(MenuItem::sep());
    items.push_back(boardChoice(L"Убрать с полки","xmark",safe([this]{shelfAction(4);})));
    items.push_back(boardChoice(L"Убрать незакреплённые","trash",safe([this]{shelfAction(5);}),
                                std::any_of(shelf_.begin(),shelf_.end(),[](const auto& i){return !i.pinned;})));
    onMenu(std::move(items),screen);
}

void Island::shelfDragOut(int index) {
    if (index < 0 || index >= (int)shelf_.size()) return;
    // Тащат выбранные (если плитка среди них) или одну эту
    std::vector<int> pick;
    if (shelf_[index].selected) pick = shelfSelection();
    else pick.push_back(index);
    std::vector<std::wstring> paths;
    for (int i : pick)
        if (!shelf_[i].missing && GetFileAttributesW(shelf_[i].path.c_str()) != INVALID_FILE_ATTRIBUTES) paths.push_back(shelf_[i].path);
        else shelf_[i].missing = true; // исходник удалили, пока файл лежал на полке
    if (paths.empty()) {
        invalidate();
        return;
    }
    dragOutPaths(paths);
}

void Island::dragOutPath(const std::wstring& path) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    if (testMode()) {
        testActions_ += "dragfile ";
        return;
    }
    KillTimer(inputWindow(), 7 /*kTimerBanner*/); // баннер ждёт, пока файл несут
    dragOutPaths({path});
    dismissBanner();
}

void Island::dragOutPaths(const std::vector<std::wstring>& paths) {
    std::vector<PIDLIST_ABSOLUTE> pidls;
    for (const std::wstring& path : paths) {
        PIDLIST_ABSOLUTE p = nullptr;
        if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &p, 0, nullptr)) && p) pidls.push_back(p);
    }
    if (pidls.empty()) return;
    if (testMode()) {
        testActions_ += "drag" + std::to_string(pidls.size()) + " ";
        for (auto p : pidls) CoTaskMemFree(p);
        return;
    }
    ComPtr<IShellItemArray> items;
    ComPtr<IDataObject> data;
    HRESULT hr = SHCreateShellItemArrayFromIDLists((UINT)pidls.size(), const_cast<PCIDLIST_ABSOLUTE_ARRAY>(pidls.data()), &items);
    for (auto p : pidls) CoTaskMemFree(p);
    if (FAILED(hr) || FAILED(items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)))) return;
    // Копировать или перемещать — как выбрано на полке (Проводник берёт это из «Preferred DropEffect»)
    const bool managed=std::any_of(shelf_.begin(),shelf_.end(),[&](const ShelfItem& it){
        return !it.imageId.empty() && std::find(paths.begin(),paths.end(),it.path)!=paths.end();
    });
    const bool move=!managed && env_.cfg->theme().island.shelfMode=="move";
    if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD))) {
        void* storage=GlobalLock(g);
        if (!storage) {GlobalFree(g);return;}
        *static_cast<DWORD*>(storage)=move?DROPEFFECT_MOVE:DROPEFFECT_COPY;
        GlobalUnlock(g);
        FORMATETC fmt{(CLIPFORMAT)RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM med{TYMED_HGLOBAL};
        med.hGlobal = g;
        if (FAILED(data->SetData(&fmt, &med, TRUE))) GlobalFree(g);
    }
    if (GetCapture()) ReleaseCapture();
    draggingOut_ = true;
    DWORD effect = DROPEFFECT_NONE;
    // Пока тащат: курсор ушёл с карточки — свернуться, кадры — по таймеру (Island::onTimer, kTimerDragOut)
    SetTimer(inputWindow(), kTimerDragOut, USER_TIMER_MINIMUM, nullptr);
    // Картинку перетаскиваемого (значки файлов) рисует сама оболочка Windows
    SHDoDragDrop(inputWindow(),data.Get(),nullptr,move?DROPEFFECT_COPY|DROPEFFECT_MOVE:DROPEFFECT_COPY,&effect);
    draggingOut_ = false;
    KillTimer(inputWindow(), kTimerDragOut);
    // Перенесли — оригиналов больше нет: с полки прочь
    bool changed = false;
    for (int i = (int)shelf_.size() - 1; i >= 0; --i) {
        // Сетевые — только те, что сейчас несли (до них только что дотянулись); остальные без сети ждали бы минутами
        if (!move || !(effect&DROPEFFECT_MOVE) || std::find(paths.begin(), paths.end(), shelf_[i].path)==paths.end()) continue;
        if (GetFileAttributesW(shelf_[i].path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            forgetItem(shelf_[i]);
            shelf_.erase(shelf_.begin() + i);
            changed = true;
        }
    }
    if (changed) saveShelf();
    inside_ = false;
    armLeave(env_.cfg->motion().island.leaveDelay);
    apply();
}

void Island::requestIcon(ShelfItem& item) {
    if(!item.note) item.icon=fileIcon(item.path,!item.imageId.empty() || shelfops::convertible(item.path));
}

bool Island::remotePath(const std::wstring& path) {
    // Сетевой путь (\\server\…, \\?\UNC\…) или сетевой диск. Проверка наличия такого файла в потоке окон при пропавшей сети
    // ждёт таймаута SMB — дольше, чем терпит сторож зависаний (8 с), и оболочку перезапускало [аудит 09.11]
    std::wstring p = path;
    if (p.rfind(L"\\\\?\\", 0) == 0 && p.size() >= 6 && p[5] == L':') p = p.substr(4); // \\?\C:\… — обычный диск
    if (p.rfind(L"\\\\", 0) == 0) return true;
    if (p.size() >= 2 && p[1] == L':') {
        const wchar_t root[4] = {p[0], L':', L'\\', 0};
        return GetDriveTypeW(root) == DRIVE_REMOTE; // тип диска — из таблицы дисков процесса, без обращения к сети
    }
    return false;
}

void Island::shelfRefresh() {
    // Исходники могли удалить или переименовать, пока файлы лежали на полке: такие плитки — тусклые, с «!»
    // Сетевые — не проверяем (remotePath): остаются, какими были
    bool changed = false;
    for (ShelfItem& it : shelf_) {
        if (remotePath(it.path)) continue;
        const bool missing = GetFileAttributesW(it.path.c_str()) == INVALID_FILE_ATTRIBUTES;
        if (missing != it.missing) {
            it.missing = missing;
            it.icon.Reset();
            changed = true;
        }
    }
    if (changed) invalidate();
}

// ───────────────────────── снимки экрана ─────────────────────────

bool Island::clipboardChanged() {
    const auto& t = env_.cfg->theme().island;
    if (!t.enabled || !t.screenshots) return false;
    // Снимок положили «Ножницы» (Win+Shift+S): владелец буфера — их процесс
    const HWND owner=GetClipboardOwner();
    DWORD pid=0;
    if (!owner || !GetWindowThreadProcessId(owner,&pid)) return false;
    const auto now=GetTickCount64();
    if (now-lastShot_<1500 || snipJobs_.busy() || (!IsClipboardFormatAvailable(CF_DIB) && !IsClipboardFormatAvailable(CF_DIBV5))) return false;
    const auto seq=GetClipboardSequenceNumber();
    if (!snipJobs_.submit(edge_,WM_APP_SCREENSHOT,[owner,pid,seq](std::wstring& out) {
        const auto exe=exeOfPid(pid);
        if (exe!=L"screenclippinghost.exe" && exe!=L"snippingtool.exe") return;
        UINT w=0,h=0;
        std::vector<uint8_t> px;
        for (int attempt=0;attempt<5 && px.empty();++attempt) {
            if (seq!=GetClipboardSequenceNumber() || owner!=GetClipboardOwner()) return;
            if (!OpenClipboard(nullptr)) {Sleep(20);continue;}
            struct Close {~Close(){CloseClipboard();}} close;
            if (seq!=GetClipboardSequenceNumber() || owner!=GetClipboardOwner()) return;
            for (UINT format:{CF_DIB,CF_DIBV5}) {
                HANDLE mem=GetClipboardData(format);
                if (!mem) continue;
                const auto* data=GlobalLock(mem);
                if (!data) continue;
                struct Unlock {HANDLE mem;~Unlock(){GlobalUnlock(mem);}} unlock{mem};
                if (readClipboardBitmap(data,GlobalSize(mem),w,h,px)) break;
            }
        }
        if (!px.empty()) {
            SYSTEMTIME st;
            GetLocalTime(&st);
            wchar_t name[128];
            swprintf_s(name, lang::tr(L"Снимок экрана %04d-%02d-%02d в %02d.%02d.%02d.png").c_str(), st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                       st.wSecond);
            wchar_t temp[MAX_PATH]{};
            auto length=GetTempPathW(MAX_PATH,temp);
            if (!length || length>=MAX_PATH) return;
            const std::wstring dir = std::wstring(temp) + L"TahoeShell";
            CreateDirectoryW(dir.c_str(), nullptr);
            const auto path=dir+L"\\"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(seq)+L"-"+name;
            ComPtr<IWICImagingFactory> wic;
            ComPtr<IWICBitmap> bmp;
            ComPtr<IWICStream> stream;
            ComPtr<IWICBitmapEncoder> enc;
            ComPtr<IWICBitmapFrameEncode> frame;
            if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
                SUCCEEDED(wic->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGRA, w * 4, (UINT)px.size(), px.data(), &bmp)) &&
                SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
                SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
                SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(w, h))) {
                WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
                frame->SetPixelFormat(&fmt);
                if (SUCCEEDED(frame->WriteSource(bmp.Get(), nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit())) out = path;
            }
        }
    })) return false;
    return true;
}

void Island::screenshotSaved(const std::wstring& path, bool ours, const std::wstring& where) {
    // «Ножницы» сами сохраняют снимок в «Снимки экрана» — тогда на него и показываем (свой временный — запасной)
    std::wstring shown = path;
    shotWhere_ = ours ? where : std::wstring();
    // Do not redirect a banner (especially "Delete") to an unrelated PNG
    // that happened to appear in the Screenshots directory at the same time.
    if (!ours) lastShot_=GetTickCount64();
    shotPath_ = shown;
    shotBitmap_.Reset();
    std::erase_if(iconWait_,[](const auto& r) { return r.second == L"shot"; });
    if (svc_.icons) if (auto id = svc_.icons->request(L"thumb:" + path, 256)) iconWait_[id] = L"shot";
    Banner b;
    b.kind = BannerKind::Screenshot;
    b.path = shown;
    b.hold = env_.cfg->motion().island.shotHold;
    pushBanner(std::move(b));
}

void Island::captureEnd() {
    frozenTex_.Reset();
    if (!capture_.on) return;
    const bool rec = capture_.recording;
    const ULONGLONG start = capture_.recordStart;
    capture_ = {};
    capture_.recording = rec;
    capture_.recordStart = start;
    apply();
}

bool Island::shotIsVideo(const Banner& b) const {
    const wchar_t* ext = PathFindExtensionW(b.path.c_str());
    return ext && (_wcsicmp(ext, L".mp4") == 0 || _wcsicmp(ext, L".gif") == 0);
}

void Island::shotMenu(const std::wstring& path, POINT screen) {
    // [≈ меню миниатюры снимка у Mac] разметка, текст, закрепить; Проводник, полка; удалить (в Корзину)
    auto item = [](const wchar_t* title, const char* icon, std::function<void()> fn) {
        MenuItem m;
        m.title = lang::tr(title);
        m.raw = true;
        m.icon = icon;
        m.action = std::move(fn);
        return m;
    };
    std::vector<MenuItem> items;
    items.push_back(item(L"Скопировать текст", "text.viewfinder", [this, path] { if (onShotText) onShotText(path); dismissBanner(); }));
    items.push_back(item(L"Закрепить поверх окон", "pin", [this, path] { if (onShotPin) onShotPin(path); dismissBanner(); }));
    items.push_back(MenuItem::sep());
    items.push_back(item(L"Показать в Проводнике", "folder", [this, path] {
        if (testMode()) testActions_ += "reveal ";
        else revealInExplorer(path);
        dismissBanner();
    }));
    items.push_back(item(L"Положить на полку", "tray.and.arrow.down", [this, path] {
        shelfAdd({path});
        dismissBanner();
    }));
    items.push_back(MenuItem::sep());
    items.push_back(item(L"Удалить", "trash", [this, path] {
        // В Корзину (можно вернуть), как «Удалить» у миниатюры Mac
        if (!testMode()) {
            std::wstring from = path;
            from.push_back(L'\0');
            SHFILEOPSTRUCTW op{};
            op.wFunc = FO_DELETE;
            op.pFrom = from.c_str();
            op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
            SHFileOperationW(&op);
        }
        testActions_ += "delete ";
        dismissBanner();
    }));
    if (onMenu) onMenu(std::move(items), screen);
}

void Island::setCaptureExcluded(bool on) {
    // [M] Исключение из захвата действует на кадр, составленный после вызова (снимок начинают после него)
    for (HWND h : {visualWindow(), inputWindow(), edge_})
        if (h) SetWindowDisplayAffinity(h, on || !capture::visible() ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);
}

// ───────────────────────── самопроверка ─────────────────────────

void Island::testSetArtFile(const std::wstring& path, MediaState& media) const {
    // Как в службе музыки: квадрат из середины, разобранный заранее, и его живой цвет
    IWICImagingFactory* wic = env_.dev->wic.Get();
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (!wic || FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec))) return;
    if (FAILED(dec->GetFrame(0, &frame))) return;
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (!w || !h) return;
    const UINT side = std::min(w, h), out = 224;
    const WICRect middle{(INT)((w - side) / 2), (INT)((h - side) / 2), (INT)side, (INT)side};
    ComPtr<IWICBitmapClipper> clip;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateBitmapClipper(&clip)) || FAILED(clip->Initialize(frame.Get(), &middle))) return;
    if (FAILED(wic->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(clip.Get(), out, out, WICBitmapInterpolationModeHighQualityCubic))) return;
    if (FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return;
    media.artPixels.resize((size_t)out * out * 4);
    if (SUCCEEDED(conv->CopyPixels(nullptr, out * 4, (UINT)media.artPixels.size(), media.artPixels.data()))) {
        media.artSide = out;
        mediaArtTint(media.artPixels, media.artTint);
    } else {
        media.artPixels.clear();
    }
}

float Island::shelfMaxScroll() const {
    const auto& t = env_.cfg->theme().island;
    const int n = shownDownloads() + (int)shelf_.size();
    const float content = n * px(t.tile) + std::max(0, n - 1) * px(t.tileGap);
    return std::max(0.0f, content - ((float)w_.target() - 2 * px(t.margin)));
}

POINT Island::testPoint(const char* what) const {
    const auto& t = env_.cfg->theme().island;
    const float k = 1.0f / scale();
    // Точка окна (как у настоящей мыши): раскладка + зазор «Острова 2.0» (onMouse вычитает его обратно)
    auto pt_ = [&](float x, float y) { return POINT{(LONG)std::lround(x * k), (LONG)std::lround((y + topGap()) * k)}; };
    const RectF r = layers_.empty() ? shapeRect() : designRect(layers_.back());
    const std::string w = what;
    const float band = std::round(px(t.compactHeight));
    if (w == "center") return pt_(centerX(), band * 0.5f);
    if (w=="other") return pt_(satellite(true).cx(),satellite(true).cy());
    if (w=="bubble") return pt_(satellite(0).cx(),satellite(0).cy());
    if (w=="outer") return pt_(satellite(2).cx(),satellite(2).cy());
    // Сегмент переключателя страниц в шапке ("tab1"; "dot1" — прежнее имя, точек больше нет)
    if (w.rfind("tab", 0) == 0 || w.rfind("dot", 0) == 0) {
        // "tab@shelf" — по имени страницы (номер зависит от того, какие страницы сейчас есть)
        int i = std::atoi(w.c_str() + 3);
        if (w.rfind("tab@", 0) == 0) {
            const std::string name = w.substr(4);
            const Page want = name == "shelf" ? Page::Shelf : name == "downloads"?Page::Downloads : name == "notices" ? Page::Notices : name == "timer" ? Page::Timer : name=="stopwatch"?Page::Stopwatch:Page::Media;
            const auto ps = pages();
            i = (int)(std::find(ps.begin(), ps.end(), want) - ps.begin());
        }
        const RectF tr = tabRect(shapeRect(), i);
        return pt_(tr.cx(), tr.cy());
    }
    if (w == "clear") {
        const RectF c = clearRect(r, layers_.empty() ? page_ : (Page)layers_.back().sub);
        return pt_(c.cx(), c.cy());
    }
    if (w == "arrow0" || w == "arrow1") { // «‹ ›» у краёв полки (видны, когда ряд длиннее и курсор над полкой)
        const RectF c = shelfArrowRect(r, w.back() - '0');
        return pt_(c.cx(), c.cy());
    }
    if (w.rfind("untile", 0) == 0) { // «×» плитки (видна у плитки под курсором)
        const auto tiles = tileRects(r);
        const int i = std::atoi(w.c_str() + 6);
        if (i >= 0 && i < (int)tiles.size()) {
            const RectF c = tileCloseRect(tiles[i]);
            return pt_(c.cx(), c.cy());
        }
    }
    const MediaGeom mg = mediaGeom(r);
    if (w == "prev" || w == "play" || w == "next") {
        const int i = w == "prev" ? 0 : w == "play" ? 1 : 2;
        return pt_(r.cx() + (i - 1) * px(t.controlSkipDX), mg.controlsY);
    }
    if (w == "seek") return pt_(r.cx(), mg.progressY);
    if (w == "art") return pt_(mg.art.cx(), mg.art.cy());
    if (w == "start") {
        const RectF b = presetRects(r)[0];
        return pt_(b.cx(), b.cy());
    }
    if (w == "ruler") { // середина линейки (указатель), "ruler+N" — на N делений правее
        const RectF rr = rulerRect(r);
        const float dx = w.size() > 5 ? (float)std::atof(w.c_str() + 5) * px(t.rulerPitch) : 0.0f;
        return pt_(r.cx() + dx, rr.y + rr.h * 0.6f);
    }
    if (w.rfind("ruler", 0) == 0) {
        const RectF rr = rulerRect(r);
        return pt_(r.cx() + (float)std::atof(w.c_str() + 5) * px(t.rulerPitch), rr.y + rr.h * 0.6f);
    }
    if (w.rfind("tile", 0) == 0) {
        const auto tiles = tileRects(r);
        const int i = std::atoi(w.c_str() + 4);
        if (i >= 0 && i < (int)tiles.size()) return pt_(tiles[i].cx(), tiles[i].cy());
    }
    if (w.rfind("bannerButton", 0) == 0 && !banners_.empty()) {
        const auto buttons = bannerButtons(r, banners_.front());
        const int i = std::atoi(w.c_str() + 12);
        if (i >= 0 && i < (int)buttons.size()) return pt_(buttons[i].cx(), buttons[i].cy());
    }
    if (w.rfind("button", 0) == 0) {
        const auto buttons = buttonRects(r, page_);
        const int i = std::atoi(w.c_str() + 6);
        if (i >= 0 && i < (int)buttons.size()) return pt_(buttons[i].cx(), buttons[i].cy());
    }
    if (w == "recordStop") { // идёт запись: «стоп»
        const RectF b = recordStopButton(r);
        return pt_(b.cx(), b.cy());
    }
    if (w.rfind("preset", 0) == 0) {
        const auto presets = presetRects(r);
        const int i = std::atoi(w.c_str() + 6);
        if (i >= 0 && i < (int)presets.size()) return pt_(presets[i].cx(), presets[i].cy());
    }
    if (w.rfind("row", 0) == 0) {
        const RectF rr = rowRect(r, std::atoi(w.c_str() + 3));
        return pt_(rr.cx(), rr.cy());
    }
    return pt_(r.cx(), r.h * 0.5f);
}

} // namespace tahoe
