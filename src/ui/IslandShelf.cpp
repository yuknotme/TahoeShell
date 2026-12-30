// «Остров»: полка файлов (приём перетаскиванием, вынос наружу, действия), окно-полоса у края экрана, снимки экрана
#include "ui/Island.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "platform/CaptureVisibility.h"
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

std::wstring tileName(const std::wstring& path, const std::wstring& imageId) {
    const auto name = fileName(path);
    if (imageId.empty() || !name.starts_with(L"Tahoe-") || name.size() < 34) return name;
    return lang::tr(L"Фото с полки") + L" " + name.substr(15, 2) + L":" + name.substr(17, 2) + L":" + name.substr(19, 2);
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
    explicit IslandDropTarget(Island* owner) : owner_(owner) {}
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
        if (owner_->draggingOut_ || !owner_->env_.cfg->theme().island.shelf || !owner_->env_.cfg->theme().island.enabled) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        const auto kind = shelfimage::probe(data);
        owner_->dropImage_ = kind == shelfimage::Kind::Image || kind == shelfimage::Kind::Link;
        owner_->dropPaths_.clear();
        if (kind == shelfimage::Kind::Files) owner_->dropPaths_ = shelfimage::paths(data);
        // В браузере перенос картинки внутри ссылки иногда предлагает только LINK.
        // Никогда не возвращаем MOVE: оригинал не должен пропасть у отправителя.
        effect_ = (*effect & DROPEFFECT_COPY) ? DROPEFFECT_COPY : (*effect & DROPEFFECT_LINK);
        if ((!owner_->dropImage_ && owner_->dropPaths_.empty()) || !effect_) {
            owner_->dropImage_ = false;
            owner_->dropPaths_.clear();
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        accepted_ = true;
        owner_->beginDrop();
        owner_->dropOver(POINT{pt.x, pt.y});
        *effect = effect_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt, DWORD* effect) override {
        if (!accepted_) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        owner_->dropOver(POINT{pt.x, pt.y});
        *effect = effect_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if (accepted_) owner_->endDrop(false, {});
        accepted_ = false;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        if (!accepted_) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        accepted_ = false;
        if (owner_->dropImage_) {
            auto e = owner_->imageImporter_.start(owner_->edge_, owner_->shelfImages_, data, effect_);
            owner_->endDrop(false, {});
            if (e != shelfimage::Error::None) {
                owner_->shelfImageMessage(e);
                *effect = DROPEFFECT_NONE;
                return S_OK;
            }
            if (owner_->imageImporter_.busy())
                SetTimer(owner_->edge_, kEdgeSaving, (UINT)std::max(1.0, owner_->env_.cfg->motion().island.revealDelay * 1000), nullptr);
        } else owner_->endDrop(true, owner_->dropPaths_);
        *effect = effect_;
        return S_OK;
    }

private:
    Island* owner_;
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
        std::unique_ptr<std::wstring> path(reinterpret_cast<std::wstring*>(lp));
        if (path) self->screenshotSaved(*path);
        return 0;
    }
    case WM_APP_SHELF_ZIP: {
        std::unique_ptr<std::wstring> zip(reinterpret_cast<std::wstring*>(lp));
        if (zip) {
            self->shelfAdd({*zip});
            revealInExplorer(*zip);
        }
        return 0;
    }
    case WM_APP_SHELF_IMAGE:
        self->shelfImageReady();
        return 0;
    default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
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
    AddClipboardFormatListener(edge_);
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
    imageImporter_.cancel();
    if (!env_.cfg->theme().island.shelfPersist)
        for (const auto& item : shelf_) forgetItem(item);
    saveShelf();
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
    stopwatchOn_ = stopwatchRunning_ = false;
    shelf_.clear();
    history_.clear();
    photoCache_.clear();
    pictureCache_.clear();
    downloads_.clear();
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
    case None: b.text = lang::tr(L"Сохраняю изображение…"); break;
    case Network: b.text = lang::tr(L"Не удалось получить фото"); break;
    case TooLarge: b.text = lang::tr(L"Слишком большое фото"); break;
    case Storage: b.text = lang::tr(L"Нет места для фото"); break;
    case Busy: b.text = lang::tr(L"Дождитесь загрузки фото"); break;
    default: b.text = lang::tr(L"Нужна картинка или её адрес"); break;
    }
    pushBanner(std::move(b));
}

void Island::shelfImageReady() {
    auto ready = imageImporter_.take();
    if (ready.empty()) return;
    if (!imageImporter_.busy()) {
        KillTimer(edge_, kEdgeSaving);
        std::erase_if(banners_, [](const Banner& b) { return b.kind == BannerKind::Shelf && b.text == lang::tr(L"Сохраняю изображение…"); });
    }
    for (const auto& result : ready) {
        if (result.error != shelfimage::Error::None) {
            shelfImageMessage(result.error);
            continue;
        }
        if (!env_.cfg->theme().island.shelf || !env_.cfg->theme().island.enabled) {
            shelfimage::discard(shelfImages_, result.path, result.identity);
            continue;
        }
        shelfAdd({result.path}, result.identity);
        if (!suppressed_ && !dropping_ && (!expanded_ || page_ == Page::Shelf)) showShelfDrop();
    }
}

void Island::shelfAdd(const std::vector<std::wstring>& paths, const std::wstring& imageId) {
    int added = 0;
    for (const std::wstring& p : paths) {
        if (p.empty()) continue;
        if (std::any_of(shelf_.begin(), shelf_.end(), [&](const ShelfItem& it) { return _wcsicmp(it.path.c_str(), p.c_str()) == 0; })) continue;
        ShelfItem it;
        it.path = p;
        it.imageId = imageId;
        it.name = tileName(p, it.imageId);
        const DWORD attr = remotePath(p) ? FILE_ATTRIBUTE_NORMAL : GetFileAttributesW(p.c_str());
        it.dir = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
        it.missing = attr == INVALID_FILE_ATTRIBUTES;
        it.appear.setEpsilon(0.002);
        it.appear.snap(0);
        it.appear.setTarget(1, spring(env_.cfg->motion().island.tile));
        // Новая плитка — сразу на своём месте (влетает масштабом), а не едет туда из начала ряда
        it.slot.setEpsilon(0.002);
        it.slot.snap((double)(shownDownloads() + (int)shelf_.size()));
        shelf_.push_back(std::move(it));
        ++added;
    }
    if (shelf_.size() > 200) {
        const auto keep = shelf_.end() - 200;
        for (auto it = shelf_.begin(); it != keep; ++it) forgetItem(*it);
        shelf_.erase(shelf_.begin(), keep);
    }
    // Новые — видны: прокрутка к концу (ширина полки — какой она будет: своя или общая для нескольких страниц)
    const auto& t = env_.cfg->theme().island;
    const int n = shownDownloads() + (int)shelf_.size();
    const float content = n * px(t.tile) + std::max(0, n - 1) * px(t.tileGap);
    shelfScroll_ = std::max(0.0f, content - (shapeFor(View::Expanded, (int)Page::Shelf).w - 2 * px(t.margin)));
    // Легло, пока смотрят другое (или остров свёрнут), — синяя точка на значке полки в переключателе
    if (added && !(view_ == View::Expanded && page_ == Page::Shelf)) unseen_ |= 1 << (int)Page::Shelf;
    if (testMode()) testActions_ += "shelf+" + std::to_string(added) + " ";
    saveShelf();
    apply();
}

void Island::testShelfAdd(const std::vector<std::wstring>& paths) { shelfAdd(paths); }

void Island::testShelfClear() {
    if (isolatedShelf_) { clearShelf(); return; }
    shelf_.clear();
    shelfScroll_ = 0;
    apply();
}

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
    shelf_.clear();
    shelfLoaded_ = false;
    loadShelf();
    apply();
}

void Island::forgetItem(const ShelfItem& item) {
    if (lastShelfPath_ == item.path) lastShelfPath_.clear();
    const auto key = L"file:" + item.path;
    iconCache_.erase(key);
    iconTile_.erase(key);
    std::erase_if(iconWait_, [&](const auto& request) { return request.second == key; });
    if (!item.imageId.empty()) shelfimage::discard(shelfImages_, item.path, item.imageId);
}

void Island::clearShelf() {
    imageImporter_.cancel();
    if (edge_) KillTimer(edge_, kEdgeSaving);
    for (const auto& item : shelf_) forgetItem(item);
    shelf_.clear();
    shelfGhosts_.clear();
    shelfScroll_ = 0;
    hot_ = Hit{};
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
    const bool shown = view_ == View::Expanded && page_ == Page::Notices;
    for (size_t i = 0; i < history_.size(); ++i) {
        NoticeRow& row = history_[i];
        const double at = (double)i;
        if (!row.placed) {
            row.placed = true;
            row.slot.setEpsilon(0.002);
            row.appear.setEpsilon(0.002);
            row.slot.snap(at);
            row.appear.snap(shown ? 0 : 1);
            if (shown) row.appear.setTarget(1, spring(mo.tile));
        } else if (!shown) {
            row.slot.snap(at);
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

void Island::shelfAction(int which) {
    if (shelf_.empty()) return;
    std::vector<int> sel = shelfSelection();
    if (sel.empty())
        for (size_t i = 0; i < shelf_.size(); ++i) sel.push_back((int)i); // ничего не выбрано — все
    std::vector<std::wstring> paths;
    for (int i : sel)
        if (!shelf_[i].missing) paths.push_back(shelf_[i].path);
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
    case 3: {
        // Сжатие большой папки — минуты: в своём потоке с COM (как в меню рабочего стола, DesktopMenu::runOp). В потоке
        // окон оно замораживало Dock и строку меню, и сторож зависаний перезапускал оболочку. Готовый архив — сообщением
        // окну полосы: оно живёт, пока жив остров
        const HWND notify = edge_;
        if (!notify) { // окна полосы нет (не создалось) — по-старому, на месте
            const std::wstring zip = shellops::compress(paths);
            if (!zip.empty()) {
                shelfAdd({zip});
                revealInExplorer(zip);
            }
            break;
        }
        std::thread([paths, notify] {
            const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            const std::wstring zip = shellops::compress(paths);
            if (SUCCEEDED(co)) CoUninitialize();
            if (zip.empty()) return;
            auto* out = new std::wstring(zip);
            if (!PostMessageW(notify, WM_APP_SHELF_ZIP, 0, (LPARAM)out)) delete out;
        }).detach();
        break;
    }
    case 4: shelfRemove(sel); break;
    case 5: clearShelf(); break;
    }
}

void Island::shelfMenu(int index, POINT screen) {
    if (index < 0 || index >= (int)shelf_.size() || !onMenu) return;
    if (!shelf_[index].selected) {
        for (auto& it : shelf_) it.selected = false;
        shelf_[index].selected = true;
        invalidate();
    }
    auto item = [](const wchar_t* title, const char* icon, std::function<void()> fn, bool enabled = true) {
        MenuItem m;
        m.title = lang::tr(title);
        m.raw = true;
        m.icon = icon;
        m.action = std::move(fn);
        m.enabled = enabled;
        return m;
    };
    const bool missing = shelf_[index].missing;
    std::vector<MenuItem> items{
        item(L"Открыть", "arrow.up.forward.app", [this] { shelfAction(0); }, !missing),
        item(L"Показать в Проводнике", "folder", [this] { shelfAction(1); }, !missing),
        item(L"Скопировать путь", "doc.on.doc", [this] { shelfAction(2); }, !missing),
        item(L"Сжать в ZIP", "doc.zipper", [this] { shelfAction(3); }, !missing),
    };
    if (!missing && !shelf_[index].imageId.empty() && onShelfPreview) {
        const auto path = shelf_[index].path, name = shelf_[index].name;
        items.insert(items.begin(), item(L"Быстрый просмотр", "eye", [this, path, name] {
            if (!testMode() && fileExists(path)) onShelfPreview(path, name);
        }));
    }
    MenuItem sep;
    sep.separator = true;
    items.push_back(sep);
    items.push_back(item(L"Убрать с полки", "xmark", [this] { shelfAction(4); }));
    items.push_back(item(L"Очистить полку", "trash", [this] { shelfAction(5); }));
    onMenu(std::move(items), screen);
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
    const bool move = env_.cfg->theme().island.shelfMode == "move";
    if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD))) {
        *(DWORD*)GlobalLock(g) = move ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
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
    SHDoDragDrop(inputWindow(), data.Get(), nullptr, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &effect);
    draggingOut_ = false;
    KillTimer(inputWindow(), kTimerDragOut);
    // Перенесли — оригиналов больше нет: с полки прочь
    bool changed = false;
    for (int i = (int)shelf_.size() - 1; i >= 0; --i) {
        // Сетевые — только те, что сейчас несли (до них только что дотянулись); остальные без сети ждали бы минутами
        if (remotePath(shelf_[i].path) && std::find(paths.begin(), paths.end(), shelf_[i].path) == paths.end()) continue;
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

void Island::loadShelf() {
    if (shelfLoaded_) return;
    shelfLoaded_ = true;
    if (shelfRoot_.empty() || !env_.cfg->theme().island.shelfPersist) return;
    const Json root = Json::parse(readFileUtf8(shelfRoot_ + L"\\island-shelf.json"));
    for (const Json& p : root["items"].items()) {
        if (shelf_.size() >= 200) break;
        if (!p.isString()) continue;
        ShelfItem it;
        it.path = widen(p.str());
        it.imageId = widen(root["imageCopies"][p.str()].str());
        it.name = tileName(it.path, it.imageId);
        // Сетевой — без проверки (remotePath: без сети ждали бы минутами): лежит на полке, папка или файл — не знаем
        const DWORD attr = remotePath(it.path) ? FILE_ATTRIBUTE_NORMAL : GetFileAttributesW(it.path.c_str());
        it.missing = attr == INVALID_FILE_ATTRIBUTES;
        it.dir = !it.missing && (attr & FILE_ATTRIBUTE_DIRECTORY);
        if (it.missing) continue; // удалённое за время, пока оболочка не работала, — не показываем
        it.appear.snap(1);
        it.slot.setEpsilon(0.002);
        it.slot.snap((double)shelf_.size());
        shelf_.push_back(std::move(it));
    }
}

void Island::saveShelf() {
    if (shelfRoot_.empty() || (!isolatedShelf_ && (testMode() || testMedia_))) return;
    const std::wstring path = shelfRoot_ + L"\\island-shelf.json";
    if (!env_.cfg->theme().island.shelfPersist) {
        DeleteFileW(path.c_str());
        return;
    }
    Json root = Json::object();
    Json items = Json::array();
    Json copies = Json::object();
    for (const ShelfItem& it : shelf_) {
        items.push(Json(narrow(it.path)));
        if (!it.imageId.empty()) copies.set(narrow(it.path), Json(narrow(it.imageId)));
    }
    root.setPath("items", std::move(items));
    if (copies.size()) root.set("imageCopies", std::move(copies));
    writeFileUtf8(path, root.dump());
}

void Island::requestIcon(ShelfItem& item) { item.icon = fileIcon(item.path, !item.imageId.empty()); }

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
    DWORD pid = 0;
    if (HWND owner = GetClipboardOwner()) GetWindowThreadProcessId(owner, &pid);
    const std::wstring exe = pid ? exeOfPid(pid) : std::wstring();
    if (exe != L"screenclippinghost.exe" && exe != L"snippingtool.exe") return false;
    const ULONGLONG now = GetTickCount64();
    if (now - lastShot_ < 1500) return false; // «Ножницы» кладут картинку в нескольких видах подряд
    if (!IsClipboardFormatAvailable(CF_DIB) && !IsClipboardFormatAvailable(CF_DIBV5)) return false;
    std::vector<uint8_t> dib;
    for (int attempt = 0; attempt < 5 && dib.empty(); ++attempt) {
        if (!OpenClipboard(edge_)) {
            Sleep(20);
            continue;
        }
        HANDLE h = GetClipboardData(CF_DIB);
        if (h) {
            if (const void* p = GlobalLock(h)) {
                const SIZE_T n = GlobalSize(h);
                dib.assign((const uint8_t*)p, (const uint8_t*)p + n);
                GlobalUnlock(h);
            }
        }
        CloseClipboard();
    }
    if (dib.size() < sizeof(BITMAPINFOHEADER)) return false;
    lastShot_ = now;
    HWND notify = edge_;
    // Файл снимка — в своём потоке: PNG во весь экран пишется десятки мс
    std::thread([dib = std::move(dib), notify] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const auto* bi = reinterpret_cast<const BITMAPINFOHEADER*>(dib.data());
        const int w = bi->biWidth, h = std::abs(bi->biHeight);
        const bool bottomUp = bi->biHeight > 0;
        const int bpp = bi->biBitCount;
        size_t offset = bi->biSize + (bi->biCompression == BI_BITFIELDS && bi->biSize == sizeof(BITMAPINFOHEADER) ? 12 : 0) + bi->biClrUsed * 4;
        const size_t stride = ((size_t)w * bpp + 31) / 32 * 4;
        std::wstring out;
        if (w > 0 && h > 0 && (bpp == 32 || bpp == 24) && offset + stride * h <= dib.size()) {
            std::vector<uint8_t> px((size_t)w * h * 4);
            for (int y = 0; y < h; ++y) {
                const uint8_t* src = dib.data() + offset + stride * (bottomUp ? h - 1 - y : y);
                uint8_t* dst = px.data() + (size_t)y * w * 4;
                for (int x = 0; x < w; ++x) {
                    dst[x * 4 + 0] = src[x * (bpp / 8) + 0];
                    dst[x * 4 + 1] = src[x * (bpp / 8) + 1];
                    dst[x * 4 + 2] = src[x * (bpp / 8) + 2];
                    dst[x * 4 + 3] = 255;
                }
            }
            // Имя — как у Mac: «Снимок экрана 2026-11-02 в 01.23.45»
            SYSTEMTIME st;
            GetLocalTime(&st);
            wchar_t name[128];
            swprintf_s(name, lang::tr(L"Снимок экрана %04d-%02d-%02d в %02d.%02d.%02d.png").c_str(), st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                       st.wSecond);
            wchar_t temp[MAX_PATH];
            GetTempPathW(MAX_PATH, temp);
            const std::wstring dir = std::wstring(temp) + L"TahoeShell";
            CreateDirectoryW(dir.c_str(), nullptr);
            const std::wstring path = dir + L"\\" + name;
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
        if (!out.empty()) PostMessageW(notify, WM_APP_SCREENSHOT, 0, (LPARAM) new std::wstring(out));
        CoUninitialize();
    }).detach();
    return true;
}

void Island::screenshotSaved(const std::wstring& path, bool ours, const std::wstring& where) {
    // «Ножницы» сами сохраняют снимок в «Снимки экрана» — тогда на него и показываем (свой временный — запасной)
    std::wstring shown = path;
    shotWhere_ = ours ? where : std::wstring();
    PWSTR dir = nullptr;
    if (!ours && SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Screenshots, 0, nullptr, &dir))) {
        WIN32_FIND_DATAW fd;
        const std::wstring folder = dir;
        HANDLE h = FindFirstFileW((folder + L"\\*.png").c_str(), &fd);
        FILETIME newest{};
        std::wstring best;
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (CompareFileTime(&fd.ftLastWriteTime, &newest) > 0) {
                    newest = fd.ftLastWriteTime;
                    best = folder + L"\\" + fd.cFileName;
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        FILETIME nowFt;
        GetSystemTimeAsFileTime(&nowFt);
        const ULONGLONG age = ((ULONGLONG)nowFt.dwHighDateTime << 32 | nowFt.dwLowDateTime) - ((ULONGLONG)newest.dwHighDateTime << 32 | newest.dwLowDateTime);
        if (!best.empty() && age < 10ull * 10000000ull) shown = best;
    }
    CoTaskMemFree(dir);
    shotPath_ = shown;
    shotBitmap_.Reset();
    if (svc_.icons) iconWait_[svc_.icons->request(L"thumb:" + path, 256)] = L"shot";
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
    if (w == "center") return pt_(contentW() * 0.5f, band * 0.5f);
    if (w == "bubble") return pt_(shapeRect().right() + (float)bubbleX_.value(), activeH() * 0.5f);
    // Сегмент переключателя страниц в шапке ("tab1"; "dot1" — прежнее имя, точек больше нет)
    if (w.rfind("tab", 0) == 0 || w.rfind("dot", 0) == 0) {
        // "tab@shelf" — по имени страницы (номер зависит от того, какие страницы сейчас есть)
        int i = std::atoi(w.c_str() + 3);
        if (w.rfind("tab@", 0) == 0) {
            const std::string name = w.substr(4);
            const Page want = name == "shelf" ? Page::Shelf : name == "notices" ? Page::Notices : name == "timer" ? Page::Timer : Page::Media;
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
