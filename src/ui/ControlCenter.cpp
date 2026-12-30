#include "ui/ControlCenter.h"
#include "platform/SystemStats.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "design/Design.h"
#include "platform/AppleIcons.h"
#include "platform/Launcher.h"
#include "platform/SystemControls.h"
#include "platform/UiSounds.h"
#include "render/Draw2D.h"
#include "ui/MenuActions.h"

namespace tahoe {

namespace {

D2D1_COLOR_F withAlpha(Color c, float a) { return D2D1::ColorF(c.r, c.g, c.b, c.a * a); }
float lerpf(float a, float b, float t) { return a + (b - a) * t; }
RectF lerpRect(const RectF& a, const RectF& b, float t) {
    return RectF{lerpf(a.x, b.x, t), lerpf(a.y, b.y, t), lerpf(a.w, b.w, t), lerpf(a.h, b.h, t)};
}

const char* planSymbol(const std::wstring& name) {
    std::wstring n = toLower(name);
    if (n.find(L"производ") != std::wstring::npos || n.find(L"perform") != std::wstring::npos) return "hare.fill";
    if (n.find(L"эконом") != std::wstring::npos || n.find(L"saver") != std::wstring::npos) return "leaf.fill";
    return "bolt.fill";
}

} // namespace

// ───────────────────────────── раскладка ─────────────────────────────

ControlCenter::Kind ControlCenter::kindFor(Id id, ControlSize size) {
    const ControlInfo* c = controlInfo(id);
    if (!c) return Kind::Circle;
    if (c->style == ControlStyle::Slider) return Kind::Slider;
    if (c->style == ControlStyle::NowPlaying) return Kind::Square;
    switch (size) {
    case ControlSize::Small: return Kind::Circle;
    case ControlSize::Large: return Kind::Square;
    default: return Kind::Tile;
    }
}

std::vector<ModuleSlot> ControlCenter::currentSlots() const {
    if (previewSlots_) return *previewSlots_;
    if (editSlots_) return *editSlots_;
    if (testModules_) return *testModules_;
    return env_.cfg->theme().controlCenter.modules;
}

std::vector<ControlCenter::Placement> ControlCenter::placeModules(int* rowsOut) const { return placeSlots(currentSlots(), rowsOut); }

std::vector<ModuleSlot> ControlCenter::explicitSlots() const {
    if (editSlots_) return *editSlots_;
    std::vector<ModuleSlot> out;
    for (const Placement& p : placeModules(nullptr))
        if (const ControlInfo* info = controlInfo(p.id)) out.push_back(ModuleSlot{info->key, sizeKey(p.size), p.col, p.row});
    return out;
}

std::vector<ModuleSlot> ControlCenter::layoutWith(const std::vector<Placement>& base, Id id, ControlSize size, int col, int row) const {
    const int cols = std::max(4, env_.cfg->theme().controlCenter.columns);
    std::vector<std::vector<bool>> used;
    auto fits = [&](int c, int r, int w, int h) {
        if (c < 0 || r < 0 || c + w > cols) return false;
        for (int y = r; y < r + h; ++y)
            for (int x = c; x < c + w; ++x)
                if (y < (int)used.size() && used[y][x]) return false;
        return true;
    };
    auto take = [&](int c, int r, int w, int h) {
        while ((int)used.size() < r + h) used.push_back(std::vector<bool>(cols, false));
        for (int y = r; y < r + h; ++y)
            for (int x = c; x < c + w; ++x) used[y][x] = true;
    };
    const int w = std::min(sizeCols(size), cols), h = sizeRows(size);
    col = std::clamp(col, 0, cols - w);
    row = std::max(0, row);
    take(col, row, w, h);
    // Остальные — сверху вниз: кого не накрыли, стоит; накрытый съезжает вниз в своих колонках до первого места,
    // где помещается (и сам может столкнуть тех, кто ниже)
    std::vector<const Placement*> order;
    for (const Placement& p : base)
        if (p.id != id) order.push_back(&p);
    std::stable_sort(order.begin(), order.end(),
                     [](const Placement* a, const Placement* b) { return a->row != b->row ? a->row < b->row : a->col < b->col; });
    std::map<Id, std::pair<int, int>> pos;
    for (const Placement* p : order) {
        int r = p->row;
        while (!fits(p->col, r, p->w, p->h)) ++r;
        take(p->col, r, p->w, p->h);
        pos[p->id] = {p->col, r};
    }
    auto slotOf = [](Id i, ControlSize s, int c, int r) {
        const ControlInfo* info = controlInfo(i);
        return ModuleSlot{info ? info->key : "", sizeKey(s), c, r};
    };
    std::vector<ModuleSlot> out;
    bool added = false;
    for (const Placement& p : base) {
        if (p.id == id) {
            out.push_back(slotOf(id, size, col, row));
            added = true;
        } else {
            out.push_back(slotOf(p.id, p.size, pos[p.id].first, pos[p.id].second));
        }
    }
    if (!added) out.push_back(slotOf(id, size, col, row));
    return out;
}

// Модули с местом в сетке — туда, остальные — по порядку в первое свободное место слева направо, сверху вниз.
// Порядок по умолчанию даёт раскладку Tahoe: Wi-Fi | Now Playing 2×2 / Bluetooth / Тема, 2 круглые / 2 круглые,
// Фокус / Дисплей / Звук. Выключенный модуль просто не занимает места — остальные сдвигаются без дыр
std::vector<ControlCenter::Placement> ControlCenter::placeSlots(const std::vector<ModuleSlot>& slots, int* rowsOut) const {
    const auto& c = env_.cfg->theme().controlCenter;
    const int cols = std::max(4, c.columns);
    std::vector<std::vector<bool>> used;
    auto fits = [&](int col, int row, int w, int h) {
        if (col < 0 || row < 0 || col + w > cols) return false;
        for (int y = row; y < row + h; ++y)
            for (int x = col; x < col + w; ++x)
                if (y < (int)used.size() && used[y][x]) return false;
        return true;
    };
    auto take = [&](int col, int row, int w, int h) {
        while ((int)used.size() < row + h) used.push_back(std::vector<bool>(cols, false));
        for (int y = row; y < row + h; ++y)
            for (int x = col; x < col + w; ++x) used[y][x] = true;
    };
    struct Item {
        const ControlInfo* info;
        ControlSize size;
        int col, row;
    };
    std::vector<Item> items;
    for (const ModuleSlot& s : slots) {
        const ControlInfo* info = controlInfo(s.id);
        if (!info) continue;
        if (std::any_of(items.begin(), items.end(), [&](const Item& it) { return it.info == info; })) continue;
        ControlSize size = info->size;
        if (auto k = sizeFromKey(s.size); k && sizeAllowed(*info, *k)) size = *k;
        items.push_back({info, size, s.col, s.row});
    }
    std::vector<Placement> out;
    // Сначала — модули со своим местом (если оно свободно), потом остальные по порядку
    std::vector<bool> placed(items.size(), false);
    for (size_t i = 0; i < items.size(); ++i) {
        const Item& it = items[i];
        const int w = std::min(sizeCols(it.size), cols), h = sizeRows(it.size);
        if (it.col < 0 || it.row < 0 || !fits(it.col, it.row, w, h)) continue;
        take(it.col, it.row, w, h);
        out.push_back({it.info->id, kindFor(it.info->id, it.size), it.size, it.col, it.row, w, h});
        placed[i] = true;
    }
    for (size_t i = 0; i < items.size(); ++i) {
        if (placed[i]) continue;
        const Item& it = items[i];
        const int w = std::min(sizeCols(it.size), cols), h = sizeRows(it.size);
        for (int row = 0;; ++row) {
            int col = 0;
            for (; col + w <= cols; ++col)
                if (fits(col, row, w, h)) break;
            if (col + w > cols) continue;
            take(col, row, w, h);
            out.push_back({it.info->id, kindFor(it.info->id, it.size), it.size, col, row, w, h});
            break;
        }
    }
    int rows = 0;
    for (const Placement& p : out) rows = std::max(rows, p.row + p.h);
    if (rowsOut) *rowsOut = rows;
    return out;
}

int ControlCenter::gridRows() const {
    int rows = 0;
    placeModules(&rows);
    if (editRowsShown_ > 0) return std::max({rows + 1, env_.cfg->theme().controlCenter.editRows, editRowsShown_});
    return rows;
}

SIZE ControlCenter::sizePt() const {
    const auto& c = env_.cfg->theme().controlCenter;
    const int rows = gridRows();
    const float w = c.columns * c.cell + (c.columns - 1) * c.gap;
    const float grid = rows > 0 ? rows * (c.cell + c.gap) - c.gap : 0;
    // В режиме правки кнопки «Изменить настройки» нет — сетка до самого низа
    const float h = editRowsShown_ > 0 ? grid : grid + (rows > 0 ? c.editGap : 0) + c.editHeight;
    return SIZE{(LONG)std::ceil(w), (LONG)std::ceil(h)};
}

RectF ControlCenter::cellRect(int col, int row, int w, int h) const {
    const auto& c = env_.cfg->theme().controlCenter;
    const float C = pt(c.cell), G = pt(c.gap);
    return RectF{col * (C + G), row * (C + G), w * C + (w - 1) * G, h * C + (h - 1) * G};
}

void ControlCenter::buildLayout() {
    const auto& c = env_.cfg->theme().controlCenter;
    hover_ = -1; // модули строятся заново — свечение начинается с нуля
    const float C = pt(c.cell), G = pt(c.gap);
    // Пружины модулей, что остались, переходят на новое место: перестановка в режиме правки едет, а не прыгает,
    // смена размера перетекает (и вне режима правки — после меню «Размер» или «Удалить»)
    const auto& mo = env_.cfg->motion().controlCenter;
    const bool animate = editing_ || animateLayout_;
    animateLayout_ = false;
    std::vector<Module> old = std::move(modules_);
    modules_.clear();
    auto add = [&](Id id, Kind k, ControlSize size, int col, int row, int w, int h, RectF r) {
        Module m{id, k, size, col, row, w, h, r};
        m.prevSize = size;
        m.prevKind = k;
        for (Module& o : old)
            if (o.id == id) {
                m.press = o.press;
                m.on = o.on;
                m.hover = o.hover;
                m.hoverGoal = o.hoverGoal;
                m.knobGlass = o.knobGlass;
                m.endScale = o.endScale;
                m.endPhase = o.endPhase;
                m.endSide = o.endSide;
                m.lastV = o.lastV;
                m.dx = o.dx;
                m.dy = o.dy;
                m.dw = o.dw;
                m.dh = o.dh;
                m.morph = o.morph;
                m.prevSize = o.prevSize;
                m.prevKind = o.prevKind;
                if (!animate || id == Id::Edit) continue;
                const bool resized = o.size != size;
                if (resized || std::abs(o.rect.x - r.x) > 0.5f || std::abs(o.rect.y - r.y) > 0.5f) {
                    const SpringParams& sp = resized ? mo.resize : mo.move;
                    m.dx.snap(o.rect.x + o.dx.value() - r.x);
                    m.dy.snap(o.rect.y + o.dy.value() - r.y);
                    m.dx.setTarget(0, sp);
                    m.dy.setTarget(0, sp);
                }
                if (resized) {
                    // Форма перетекает из прежнего размера (с того, что видно сейчас), содержимое сменяется
                    m.dw.snap(o.rect.w + o.dw.value() - r.w);
                    m.dh.snap(o.rect.h + o.dh.value() - r.h);
                    m.dw.setTarget(0, mo.resize);
                    m.dh.setTarget(0, mo.resize);
                    m.prevSize = o.size;
                    m.prevKind = o.kind;
                    m.morph.snap(0);
                    m.morph.setTarget(1, mo.resize);
                }
            }
        for (Spring* s : {&m.press, &m.on, &m.knobGlass, &m.endScale, &m.dx, &m.dy, &m.gone, &m.dw, &m.dh, &m.morph}) s->setEpsilon(0.002);
        modules_.push_back(m);
    };
    int rows = 0;
    for (const Placement& p : placeModules(&rows)) add(p.id, p.kind, p.size, p.col, p.row, p.w, p.h, cellRect(p.col, p.row, p.w, p.h));
    // «Изменить настройки» — капсула по центру под сеткой, шириной по тексту [M]
    Font f = design().font(c.editTextSize, scale(), DWRITE_FONT_WEIGHT_MEDIUM);
    const float bw = design().measure(f, L"Изменить настройки") + pt(c.editPadH) * 2, bh = pt(c.editHeight);
    const float total = c.columns * C + (c.columns - 1) * G;
    const float gridBottom = rows > 0 ? rows * (C + G) - G + pt(c.editGap) : 0;
    add(Id::Edit, Kind::Button, ControlSize::Medium, 0, rows, 0, 0, RectF{(total - bw) / 2, gridBottom, bw, bh});
    width_ = total;
    // В режиме правки кнопки нет: сетка вместе с пустыми рядами — до самого низа
    const int gr = gridRows();
    restHeight_ = gridBottom + bh;
    height_ = editRowsShown_ > 0 ? gr * (C + G) - G : restHeight_;
    syncOn(true);
}

void ControlCenter::resize() {
    if (!isOpen()) return;
    SIZE s = sizePt();
    // Подробная панель выше сетки (Wi-Fi со списком сетей при коротком Пункте управления) — окно растёт под неё
    if (detailShown_ != Id::None) s.cy = std::max<LONG>(s.cy, (LONG)std::ceil(std::min(detailHeightPt(), detailMaxPt())));
    if (menu_) s.cy = (LONG)std::ceil(std::min(detailHeightPt(), detailMaxPt())); // меню — по самой панели
    const RECT cur = contentRect();
    const RECT next{cur.left, cur.top, cur.left + (LONG)std::ceil(s.cx * scale()), cur.top + (LONG)std::ceil(s.cy * scale())};
    if (!EqualRect(&next, &cur)) reshow(next);
    buildLayout();
    updateHitRegion();
    invalidate();
}

void ControlCenter::open(POINT anchorCenterTop, const MonitorInfo& monitor, Backdrop* backdrop) { openAt(anchorCenterTop, monitor, backdrop, Id::None); }

void ControlCenter::openMenu(Id id, POINT anchorCenterTop, const MonitorInfo& monitor, Backdrop* backdrop) {
    if (editing_) return;
    if (svc_.devices) {
        if (id == Id::WiFi) svc_.devices->request(DeviceLists::WiFi);
        if (id == Id::Bluetooth) svc_.devices->request(DeviceLists::Bluetooth);
        if (id == Id::Sound) svc_.devices->request(DeviceLists::Audio);
    }
    openAt(anchorCenterTop, monitor, backdrop, id);
}

void ControlCenter::openAt(POINT anchorCenterTop, const MonitorInfo& monitor, Backdrop* backdrop, Id menu) {
    // Масштаб нужен до раскладки — show() ставит его, поэтому считаем размер в pt
    anchor_ = anchorCenterTop;
    const bool reopen = !isOpen();
    if (!editing_ && editRowsShown_ > 0) { // закрыли, пока пустые ячейки таяли
        editRowsShown_ = 0;
        slotsT_.snap(0);
        editT_.snap(0);
    }
    menu_ = menu != Id::None;
    detail_ = detailShown_ = menu;
    detailT_.snap(menu_ ? 1.0 : 0.0); // меню — сразу готовая панель: перехода из плитки нет
    detailT_.setEpsilon(0.002);
    SIZE s = sizePt();
    const float scale = env_.cfg->scaleFor(monitor.scale);
    const auto& c = env_.cfg->theme().controlCenter;
    if (menu_) {
        // Окно меню — сразу по высоте панели (а не по сетке с последующим сжатием — это был рывок на первом кадре):
        // строки раскладываются в pt этого монитора ещё до show
        prepareFor(monitor);
        buildLayout();
        buildRows();
        const float screen = (float)(monitor.work.bottom - anchorCenterTop.y) / scale - c.screenMargin;
        s.cy = (LONG)std::ceil(std::min(detailHeightPt(), screen));
    }
    int w = (int)std::ceil(s.cx * scale), h = (int)std::ceil(s.cy * scale);
    const int margin = (int)std::round(c.screenMargin * scale);
    int left = std::clamp<int>(anchorCenterTop.x - w / 2, monitor.rect.left + margin, monitor.rect.right - margin - w);
    RECT content{left, anchorCenterTop.y, left + w, anchorCenterTop.y + h};
    show(content, monitor, backdrop);
    buildLayout();
    if (menu_) detailFrom_ = detailRect();
    updateHitRegion();
    if (svc_.net) svc_.net->refresh();
    if (controls_) controls_->refresh();
    pressed_ = -1;
    dragging_ = false;
    for (Module& m : modules_) m.drag.release();
    detailDrag_.release();
    // Текст белый над тёмным фоном и чёрный над светлым — по средней яркости под панелью
    float lum = backdropLuminance();
    lightText_ = lum < 0 || lum < 0.62f;
    invalidate();
    // Окно только что показано — первый кадр (почти прозрачный, начало появления) сразу, а не к следующему кадру: иначе
    // композитор успевает показать прежнее содержимое поверхности (Пункт управления на месте меню и наоборот)
    if (reopen) render();
}

void ControlCenter::mediaChanged() {
    decodeArtwork();
    invalidate();
}

void ControlCenter::devicesChanged() {
    if (detail_ != Id::None) {
        buildRows();
        resize(); // список сетей пришёл — панель (и окно под неё) может стать выше
    }
    syncOn(false);
    invalidate();
}

void ControlCenter::layoutChanged() {
    if (!isOpen() || editing_) return;
    resize();
}

void ControlCenter::testSetModules(std::optional<std::vector<ModuleSlot>> modules) {
    testModules_ = std::move(modules);
    if (isOpen()) resize();
}

void ControlCenter::testSetModules(const std::vector<std::string>& ids) {
    std::vector<ModuleSlot> slots;
    for (const std::string& id : ids) slots.push_back(ModuleSlot{id});
    testSetModules(std::optional<std::vector<ModuleSlot>>(std::move(slots)));
}

void ControlCenter::decodeArtwork() {
    if (!svc_.media) return;
    MediaState m = svc_.media->stateWithArt(artworkSerial_);
    if (m.artworkSerial == artworkSerial_) return;
    artwork_.Reset();
    artworkSerial_ = m.artworkSerial;
    if (m.artSide && m.artPixels.size() == size_t(m.artSide)*m.artSide*4)
        env_.dev->d2d->CreateBitmap(D2D1::SizeU(m.artSide,m.artSide),m.artPixels.data(),m.artSide*4,
            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED)), &artwork_);
}

RectF ControlCenter::animated(const RectF& r, float a) const {
    // Появление — лёгкое «вырастание» от точки под значком (середина верхнего края)
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    float s = k + (1.0f - k) * a;
    float ax = width_ * 0.5f, ay = 0;
    return RectF{ax + (r.x - ax) * s, ay + (r.y - ay) * s, r.w * s, r.h * s};
}

RectF ControlCenter::moduleRect(const Module& m, float a, bool lifted) const {
    const auto& mo = env_.cfg->motion().controlCenter;
    RectF base = m.rect;
    base.x += (float)m.dx.value();
    base.y += (float)m.dy.value();
    base.w = std::max(1.0f, base.w + (float)m.dw.value());
    base.h = std::max(1.0f, base.h + (float)m.dh.value());
    // Модуль «в руке» — под курсором и чуть крупнее; отпущенный — уменьшается обратно, пока летит на место
    if (lifted) {
        base.x = (float)(moveCur_.x - grab_.x);
        base.y = (float)(moveCur_.y - grab_.y);
    }
    if (lifted || (m.id == landing_ && landing_ != Id::None)) {
        const float ls = 1.0f + (env_.cfg->theme().controlCenter.liftScale - 1.0f) * (float)std::clamp(lift_.value(), 0.0, 1.0);
        base = RectF{base.cx() - base.w * ls * 0.5f, base.cy() - base.h * ls * 0.5f, base.w * ls, base.h * ls};
    }
    RectF r = animated(base, a);
    // Нажатие: Liquid Glass чуть «вдавливается» к центру модуля; удаление — схлопывается
    float ps = 1.0f - (1.0f - (float)mo.pressScale) * (float)m.press.value();
    ps *= 1.0f - 0.6f * (float)std::clamp(m.gone.value(), 0.0, 1.0);
    return RectF{r.cx() - r.w * ps * 0.5f, r.cy() - r.h * ps * 0.5f, r.w * ps, r.h * ps};
}

float ControlCenter::radiusFor(Kind kind, ControlSize size, const RectF& r) const {
    const auto& c = env_.cfg->theme().controlCenter;
    switch (kind) {
    case Kind::Circle: return r.w * 0.5f;
    case Kind::Tile:
    case Kind::Button: return r.h * 0.5f; // капсула
    case Kind::Slider: return size == ControlSize::Wide ? pt(c.cell * c.sliderRadius) * (r.h / std::max(1.0f, pt(c.cell))) : r.h * 0.5f;
    default: return pt(c.cell * c.moduleRadius) * (r.h / std::max(1.0f, pt(c.cell * 2 + c.gap)));
    }
}

float ControlCenter::radiusOf(const Module& m) const { return radiusFor(m.kind, m.size, m.rect); }

void ControlCenter::syncOn(bool snap) {
    const auto& toggle = env_.cfg->motion().controlCenter.toggle;
    for (auto& m : modules_) {
        double target = controls_ && controls_->isOn(m.id) ? 1.0 : 0.0;
        if (snap) m.on.snap(target);
        else if (m.on.target() != target) m.on.setTarget(target, toggle);
    }
}

void ControlCenter::flushAppVolume() {
    if (pendingAppV_ < 0) return;
    if (svc_.audio && !testMode()) svc_.audio->setAppVolume(pendingAppKey_, pendingAppV_);
    pendingAppV_ = -1;
}

bool ControlCenter::tickContent(double dt) {
    flushAppVolume();
    const auto& mo = env_.cfg->motion().controlCenter;
    bool anim = detailT_.step(dt);
    anim |= detailKnobGlass_.step(dt);
    anim |= endBounceTick(detailEndScale_, detailEndPhase_, dt);
    anim |= editT_.step(dt);
    anim |= slotsT_.step(dt);
    anim |= lift_.step(dt);
    anim |= dropT_.step(dt);
    if (editing_ && slotsWait_ > 0) {
        // [M] пустые ячейки и затемнение — с задержкой после открытия галереи; окно растёт вместе с ними
        slotsWait_ -= dt;
        if (slotsWait_ <= 0) {
            int rows = 0;
            placeModules(&rows);
            editRowsShown_ = std::max(rows + 1, env_.cfg->theme().controlCenter.editRows);
            slotsT_.setTarget(1.0, mo.editSlots);
            resize();
        }
        anim = true;
    }
    // «Готово»: окно сжимается, только когда пустые ячейки растаяли, — иначе край окна обрезал бы их на ходу
    if (!editing_ && editRowsShown_ > 0 && slotsT_.resting() && slotsT_.value() < 0.01) {
        editRowsShown_ = 0;
        resize();
        anim = true;
    }
    if (landing_ != Id::None && lift_.resting() && lift_.value() < 0.01) landing_ = Id::None;
    // [M] rec16: ячейки удалённого модуля стоят пустыми, потом в них проявляются круги
    for (SlotCell& sc : slotCells_) {
        if (sc.hold > 0) {
            sc.hold -= dt;
            if (sc.hold <= 0) sc.a.setTarget(1.0, mo.editSlots);
            anim = true;
        }
        anim |= sc.a.step(dt);
    }
    for (auto& m : modules_) {
        anim |= m.press.step(dt);
        anim |= m.on.step(dt);
        anim |= m.knobGlass.step(dt);
        anim |= m.dx.step(dt);
        anim |= m.dy.step(dt);
        anim |= m.dw.step(dt);
        anim |= m.dh.step(dt);
        anim |= m.morph.step(dt);
        anim |= endBounceTick(m.endScale, m.endPhase, dt);
        if (m.hoverWait > 0) {
            m.hoverWait -= dt;
            if (m.hoverWait <= 0) m.hover.setTarget(m.hoverGoal ? 1.0 : 0.0, m.hoverGoal ? mo.hoverIn : mo.hoverOut);
            anim = true;
        }
        anim |= m.hover.step(dt);
    }
    for (auto& m : dying_) anim |= m.gone.step(dt);
    dying_.erase(std::remove_if(dying_.begin(), dying_.end(), [](const Module& m) { return m.gone.resting() && m.gone.value() > 0.98; }),
                 dying_.end());
    // Панель закрылась до конца — больше её не рисуем
    if (detail_ == Id::None && detailShown_ != Id::None && detailT_.value() < 0.002 && detailT_.resting()) {
        detailShown_ = Id::None;
        resize(); // окно, выросшее под панель, — снова по сетке
        updateHitRegion();
        anim = true;
    }
    return anim;
}

// ───────────────────────────── стекло ─────────────────────────────

void ControlCenter::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    if (modules_.empty()) buildLayout();
    const GlassStyle& gs = env_.cfg->controlGlass();
    const auto& mo = env_.cfg->motion().controlCenter;
    const auto& c = env_.cfg->theme().controlCenter;
    const float k = (float)mo.appearScale;
    const float s = k + (1.0f - k) * a;
    const float t = detailShown_ != Id::None ? (float)std::clamp(detailT_.value(), 0.0, 1.2) : 0.0f;
    const float gridA = std::clamp(1.0f - t * 1.6f, 0.0f, 1.0f);
    cornerExponent_ = c.cornerExponent;
    const float slotsA = (float)std::clamp(slotsT_.value(), 0.0, 1.0);
    // [M] Tahoe размывает фон за всем Пунктом управления — и между модулями (тестовые обои: σ ≈ 2.7 px в зазорах,
    // слабее в 12 px за модулями, на нет к ~40 px); у открытой подробной панели — только вокруг неё. Модули берут
    // фон сами (своё размытие), слой виден лишь между ними и вокруг
    if (c.backdropBlur > 0) {
        RectF area{0, 0, width_, lerpf(restHeight_, height_, slotsA)}; // край размытия едет вместе с пустыми ячейками
        if (detailShown_ != Id::None) area = lerpRect(area, detailShape(std::min(t, 1.0f)), std::clamp(t, 0.0f, 1.0f));
        area = animated(area, a);
        const float m = std::max(0.0f, std::min(pt(c.backdropMargin), margin() - 1.0f));
        const float top = std::min(m, pt(c.offsetY)); // выше — строка меню, её не трогаем
        blurLayer(rtv, w, h, bg, RectF{area.x - m, area.y - top, area.w + 2 * m, area.h + m + top}, m + pt(16), c.backdropBlur,
                  pt(c.backdropFeather), a);
    }
    // [M] Режим правки: пустые ячейки — круги из своего стекла (лавандовые над синими обоями)
    auto inHand = [&](const Module& m) { return m.id != Id::None && ((m.id == moveId_ && moveLifted_) || m.id == previewHidden_); };
    if (slotsA > 0.002f && editRowsShown_ > 0) {
        const GlassStyle& ws = env_.cfg->editSlotGlass();
        const int rows = gridRows();
        // Занятые ячейки — и место, куда ляжет модуль «в руке» (там «лунка», а не круги)
        std::vector<std::vector<bool>> used(rows, std::vector<bool>(c.columns, false));
        for (const Module& m : modules_) {
            if (m.id == Id::Edit) continue;
            for (int y = m.row; y < std::min(rows, m.row + m.h); ++y)
                for (int x = m.col; x < std::min(c.columns, m.col + m.w); ++x) used[y][x] = true;
        }
        for (int y = 0; y < rows; ++y)
            for (int x = 0; x < c.columns; ++x) {
                if (used[y][x]) continue;
                const SlotCell* sc = slotCell(x, y);
                const float cellA = sc ? (sc->hold > 0 ? 0.0f : (float)std::clamp(sc->a.value(), 0.0, 1.0)) : 1.0f;
                if (cellA <= 0.002f) continue;
                RectF r = animated(cellRect(x, y, 1, 1), a);
                glassShape(rtv, w, h, bg, ws, r, r.w * 0.5f, a * slotsA * c.slotOpacity * cellA, a);
            }
    }
    // [M] rec16: место, куда ляжет модуль «в руке» или элемент из галереи, — «лунка» формой модуля (стекло пустой
    // ячейки вполовину); едет за местом вместе с соседями
    const float dropA = a * (float)std::clamp(dropT_.value(), 0.0, 1.0);
    if (dropA > 0.002f && editing_)
        for (const Module& m : modules_)
            if (inHand(m)) {
                const RectF r = moduleRect(m, a, false);
                glassShape(rtv, w, h, bg, env_.cfg->editSlotGlass(), r, radiusFor(m.kind, m.size, r), dropA * c.dropOpacity, a);
            }
    const Module* lifted = nullptr;
    auto drawOne = [&](const Module& m, float alpha, bool hand) {
        const RectF r = moduleRect(m, a, hand);
        const GlassGlow glow = glowFor(m);
        float rad = radiusFor(m.kind, m.size, r);
        // Смена размера: скругление перетекает от прежней формы (круг → капсула → квадрат)
        const float mt = (float)std::clamp(m.morph.value(), 0.0, 1.0);
        if (mt < 0.999f) rad = lerpf(radiusFor(m.prevKind, m.prevSize, r), rad, mt);
        glassShape(rtv, w, h, bg, gs, r, rad, alpha, a, &glow);
    };
    for (size_t i = 0; i < modules_.size(); ++i) {
        const Module& m = modules_[i];
        // Модуль, из которого растёт подробная панель, рисуется самой панелью
        if (detailShown_ != Id::None && m.id == detailShown_) continue;
        if (gridA <= 0.002f) continue;
        if (m.id == Id::Edit && editButtonHidden() >= 0.999f) continue;
        if (m.id == previewHidden_) continue; // элемент из галереи — его рисует «призрак»
        if (m.id == moveId_ && moveLifted_) {
            lifted = &m;
            continue;
        }
        float alpha = a * gridA;
        if (m.id == Id::Edit) alpha *= 1.0f - editButtonHidden();
        drawOne(m, alpha, false);
    }
    for (const Module& m : dying_) drawOne(m, a * (1.0f - (float)std::clamp(m.gone.value(), 0.0, 1.0)), false);
    // [M] Кружки «−» — тоже стекло (светлая лаванда над синими обоями); черта — в drawEditChrome
    const float editA = a * (float)std::clamp(editT_.value(), 0.0, 1.0);
    if (editA > 0.002f)
        for (const Module& m : modules_) {
            if (m.id == Id::Edit || inHand(m)) continue;
            const RectF b = badgeRect(m);
            glassShape(rtv, w, h, bg, env_.cfg->editBadgeGlass(), b, b.w * 0.5f, editA, a);
        }
    if (lifted) drawOne(*lifted, a, true); // «в руке» — поверх остальных
    if (detailShown_ != Id::None) {
        RectF r = animated(detailShape(std::min(t, 1.0f)), a);
        const float rad = pt(c.cell * c.detailRadius) * s;
        float from = 0;
        for (auto& m : modules_)
            if (m.id == detailShown_) from = radiusOf(m) * s;
        glassShape(rtv, w, h, bg, gs, r, lerpf(from, rad, std::clamp(t, 0.0f, 1.0f)), a, a);
    }
}

// Свечение изнутри [A] WWDC25 «Meet Liquid Glass», [M] Mac пользователя: под курсором модуль ровно светлеет
// по всей площади (пятна у курсора нет), при нажатии — сильнее
GlassGlow ControlCenter::glowFor(const Module& m) const {
    const auto& c = env_.cfg->theme().controlCenter;
    const float hv = (float)std::clamp(m.hover.value(), 0.0, 1.0), pr = (float)std::clamp(m.press.value(), 0.0, 1.0);
    GlassGlow g;
    g.amount = c.hoverGlow * hv + (c.pressGlow - c.hoverGlow * hv) * pr;
    return g;
}

void ControlCenter::setHover(int idx, POINT) {
    // Ручка ползунка — сразу (hover_), свечение и «›» — через hoverDelay (как в Tahoe)
    if (idx == hover_) return;
    hover_ = idx;
    const double delay = env_.cfg->motion().controlCenter.hoverDelay;
    for (size_t i = 0; i < modules_.size(); ++i) {
        Module& m = modules_[i];
        const bool goal = (int)i == idx;
        if (goal == m.hoverGoal) continue;
        m.hoverGoal = goal;
        m.hoverWait = delay;
    }
    invalidate();
}

// ───────────────────────────── отрисовка ─────────────────────────────

void ControlCenter::drawContent(ID2D1DeviceContext* d2d, float a) {
    if (modules_.empty()) buildLayout();
    if (artworkSerial_ == 0 && svc_.media) decodeArtwork();
    if (!controls_) return;
    ControlPainter P(d2d, brush_.Get(), ControlPainter::Env{env_.dev, env_.cfg, controls_, artwork_.Get()}, scale(), lightText_);
    const float t = detailShown_ != Id::None ? (float)std::clamp(detailT_.value(), 0.0, 1.0) : 0.0f;
    const float gridA = std::clamp(1.0f - t * 1.6f, 0.0f, 1.0f);
    if (gridA > 0.002f) drawModules(P, a, gridA);
    if (detailShown_ != Id::None) drawDetail(P, a, t);
    if (editing_ || editT_.value() > 0.002) drawEditChrome(d2d, a);
}

void ControlCenter::drawModules(ControlPainter& P, float a0, float gridA) {
    const auto& c = env_.cfg->theme().controlCenter;
    // [M] Содержимое плитки-источника включается лишь на последней десятой пути, когда панель уже встала на её место:
    // до этого роль содержимого играет содержимое самой панели, которое едет вместе с формой (у ползунков это те же
    // заголовок и полоса). Плитка далеко внизу («Дисплей», «Звук») иначе показывала свой текст, пока панель ещё ехала
    const float tDetail = detailShown_ != Id::None ? (float)std::clamp(detailT_.value(), 0.0, 1.0) : 0.0f;
    const float srcA = std::clamp(1.0f - tDetail / 0.1f, 0.0f, 1.0f);
    // idx — номер в modules_ (−1 у исчезающих модулей)
    auto drawOne = [&](const Module& m, float a, int idx) {
        const bool inHand = idx >= 0 && m.id == moveId_ && moveLifted_;
        const RectF r = moduleRect(m, a0, inHand);
        const float s = r.w / std::max(1.0f, m.rect.w + (float)m.dw.value()); // общий масштаб анимаций
        const float mt = (float)std::clamp(m.morph.value(), 0.0, 1.0);
        if (mt < 0.999f && m.kind != Kind::Button) {
            // Смена размера: форма растёт или сжимается от левого верхнего угла, содержимое прежнего размера
            // растворяется, нового — проявляется в своей раскладке, обрезанное по нынешней форме [M] rec16
            auto* d2d = env_.dev->d2d.Get();
            const int cols = std::max(4, c.columns);
            const RectF prev = cellRect(0, 0, std::min(sizeCols(m.prevSize), cols), sizeRows(m.prevSize));
            ControlPainter::View v;
            v.id = m.id;
            v.on = (float)std::clamp(m.on.value(), 0.0, 1.0);
            d2d->PushAxisAlignedClip(toD2D(r), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            v.size = m.prevSize;
            P.module(v, RectF{r.x, r.y, prev.w * s, prev.h * s}, a * (1.0f - mt), s);
            v.size = m.size;
            P.module(v, RectF{r.x, r.y, m.rect.w * s, m.rect.h * s}, a * mt, s);
            d2d->PopAxisAlignedClip();
            return;
        }
        if (m.kind == Kind::Button) {
            // [A] русская macOS: «Изменить настройки» («Edit Controls»); текст «светится» поверх стекла
            Font f = design().font(c.editTextSize, scale() * s, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
            brush_->SetColor(withAlpha(P.colors().tileSubtitle, a));
            if (P.colors().plusLighter) env_.dev->d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
            design().drawText(env_.dev->d2d.Get(), f, L"Изменить настройки", toD2D(r), brush_.Get());
            env_.dev->d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
            return;
        }
        const bool inList = idx >= 0;
        ControlPainter::View v;
        v.id = m.id;
        v.size = m.size;
        v.on = (float)std::clamp(m.on.value(), 0.0, 1.0);
        v.hover = editing_ ? 0.0f : (float)std::clamp(m.hover.value(), 0.0, 1.0);
        // Ручка — сразу, пока курсор над модулем или тянут ползунок; зажатая — стекло (общий ползунок ui/Slider.h);
        // пока держат — там, куда тянут, а не по значению, которое вернула система
        v.knob = !editing_ && inList && (idx == hover_ || m.drag.held());
        v.knobGlass = (float)std::clamp(m.knobGlass.value(), 0.0, 1.0);
        if (m.drag.held()) v.value = m.drag.shown(0);
        v.endK = (float)m.endScale.value();
        v.endSide = m.endSide;
        P.module(v, r, a, s);
    };
    int lifted = -1;
    for (size_t i = 0; i < modules_.size(); ++i) {
        const Module& m = modules_[i];
        const bool source = detailShown_ != Id::None && m.id == detailShown_;
        if (source && srcA <= 0.002f) continue;
        if (m.id == Id::Edit && editButtonHidden() >= 0.999f) continue;
        if (m.id == previewHidden_) continue;
        if (m.id == moveId_ && moveLifted_) {
            lifted = (int)i;
            continue;
        }
        float a = a0 * (source ? srcA : gridA);
        if (m.id == Id::Edit) a *= 1.0f - editButtonHidden();
        drawOne(m, a, (int)i);
    }
    for (const Module& m : dying_) drawOne(m, a0 * (1.0f - (float)std::clamp(m.gone.value(), 0.0, 1.0)), -1);
    if (lifted >= 0) drawOne(modules_[lifted], a0, lifted); // «в руке» — поверх остальных
}

RectF ControlCenter::badgeRect(const Module& m) const {
    const auto& c = env_.cfg->theme().controlCenter;
    const RectF r = moduleRect(m, 1.0f);
    const float d = pt(c.badgeSize);
    return RectF{r.x + pt(c.badgeOffset) - d / 2, r.y + pt(c.badgeOffset) - d / 2, d, d};
}

void ControlCenter::drawEditChrome(ID2D1DeviceContext* d2d, float a) {
    const auto& c = env_.cfg->theme().controlCenter;
    const float editA = a * (float)std::clamp(editT_.value(), 0.0, 1.0);
    if (editA <= 0.002f) return;
    // [M] Кружки «−» у левого верхнего угла каждого модуля; у модуля «в руке» его нет
    for (const Module& m : modules_) {
        if (m.id == Id::Edit || (m.id == moveId_ && moveLifted_) || m.id == previewHidden_) continue;
        const RectF b = badgeRect(m);
        if (c.badgeFill.a > 0.001f) {
            brush_->SetColor(withAlpha(c.badgeFill, editA));
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(b.cx(), b.cy()), b.w / 2, b.h / 2), brush_.Get());
        }
        const float mw = pt(c.badgeMinusWidth), mh = std::max(1.0f, pt(c.badgeMinusHeight));
        brush_->SetColor(withAlpha(c.badgeGlyph, editA));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b.cx() - mw / 2, b.cy() - mh / 2, b.cx() + mw / 2, b.cy() + mh / 2), mh / 2, mh / 2),
                                  brush_.Get());
    }
}

// ───────────────────────────── подробные панели ─────────────────────────────

void ControlCenter::openDetail(Id id) {
    for (auto& m : modules_)
        if (m.id == id) detailFrom_ = m.rect;
    detail_ = detailShown_ = id;
    if (svc_.devices) {
        if (id == Id::WiFi) svc_.devices->request(DeviceLists::WiFi);
        if (id == Id::Bluetooth) svc_.devices->request(DeviceLists::Bluetooth);
        if (id == Id::Sound) svc_.devices->request(DeviceLists::Audio);
    }
    buildRows();
    detailT_.setTarget(1.0, env_.cfg->motion().controlCenter.detailOpen);
    resize();
}

void ControlCenter::closeDetail() {
    if (menu_) { // у меню сетки нет — закрыть его целиком
        if (isOpen()) hide();
        return;
    }
    if (detail_ == Id::None) return;
    detail_ = Id::None;
    detailT_.setTarget(0.0, env_.cfg->motion().controlCenter.detailClose);
    rowPressed_ = -1;
    rowHover_ = -1;
    detailSliderHover_ = -1;
    detailDrag_.release();
    detailDragRow_ = -1;
    detailKnobGlass_.snap(0);
    invalidate();
}

void ControlCenter::statsChanged() {
    if (!isOpen()) return;
    if (detail_ == Id::SystemStats) {
        const float before = detailHeightPt();
        buildRows();
        if (std::abs(detailHeightPt() - before) > 0.5f) resize();
    }
    invalidate();
}

void ControlCenter::audioSessionsChanged() {
    // Пока ползунок программы держат — список не трогаем (строки сместились бы под рукой); событие от своего же
    // ползунка сюда не приходит (AudioService помечает свои изменения)
    if (detail_ != Id::Sound || detailDrag_.held()) return;
    appRows();
}

void ControlCenter::appRows() {
    // Список программ сменился: панель — заново (высота могла измениться), наведение — с нуля
    const float before = detailHeightPt();
    buildRows();
    rowHover_ = detailSliderHover_ = -1;
    if (std::abs(detailHeightPt() - before) > 0.5f) resize();
    invalidate();
}

float ControlCenter::appTrackStartPt() const {
    const auto& d = env_.cfg->theme().controlCenter.detail;
    return d.appNameX + (appNameCol_ > 0 ? appNameCol_ : d.appNameMin) + d.appNameGap;
}

ID2D1Bitmap* ControlCenter::appIcon(const Row& r) {
    if (r.appKey.empty()) return nullptr;
    if (auto it = appIconBitmaps_.find(r.appKey); it != appIconBitmaps_.end()) return it->second.Get();
    if (!isOpen() || !svc_.icons || appIconBitmaps_.size()>=maxAppIcons) return nullptr;
    const auto style=appleicons::styleFrom(env_.cfg->theme().iconAppearance,env_.cfg->isDark());
    auto source=appleicons::forWindowsApp(r.title,r.appExe,L"",style,64);
    if (source.empty()) source=r.appExe;
    if (auto id=svc_.icons->request(source,64)) {
        pendingIcons_.emplace(id,r.appKey);
        appIconBitmaps_.try_emplace(r.appKey); // placeholder prevents duplicate work on every frame
    }
    return nullptr;
}

bool ControlCenter::onIconReady(uint64_t id,const IconImage& image) {
    auto request=pendingIcons_.extract(id);
    if (request.empty()) return false;
    if (!isOpen() || !image.valid() || image.width>256 || image.height>256) return true;
    auto it=appIconBitmaps_.find(request.mapped());
    if (it==appIconBitmaps_.end()) return true;
    env_.dev->d2d->CreateBitmap(D2D1::SizeU(image.width,image.height),image.pixels.data(),image.width*4,
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED)), &it->second);
    invalidate();
    return true;
}

bool ControlCenter::navigateBack() {
    if (detail_ == Id::None || menu_) return false;
    closeDetail();
    return true;
}

// Подскок значка на конце ползунка [M]: срабатывает, когда ручку дотянули до края (значение пришло к 0 или 1
// не с края). Фаза 1 — рост к amplitude, фаза 2 — возврат к 0 с просадкой; одиночный, пока ручку не увели и не вернули
void ControlCenter::endBounceOnValue(Spring& scale, int& phase, int& side, float& lastV, float v, bool dragging) {
    const auto& mo = env_.cfg->motion().controlCenter;
    const bool atEnd = v >= 0.999f || v <= 0.001f;
    const bool wasAtEnd = lastV >= 0.999f || lastV <= 0.001f;
    if (dragging && atEnd && !wasAtEnd && lastV >= 0.0f && mo.endBounceAmplitude > 0.0) {
        side = v >= 0.5f ? 1 : -1;
        scale.snap(0.0);
        scale.setTarget(mo.endBounceAmplitude, mo.endBounceUp);
        phase = 1;
        invalidate();
    }
    lastV = v;
}

bool ControlCenter::endBounceTick(Spring& scale, int& phase, double dt) {
    if (phase == 0) return false;
    const auto& mo = env_.cfg->motion().controlCenter;
    bool anim = scale.step(dt);
    if (phase == 1 && scale.value() >= mo.endBounceAmplitude * 0.9) {
        scale.setTarget(0.0, mo.endBounceDown);
        phase = 2;
        anim = true;
    }
    if (phase == 2 && scale.resting()) phase = 0;
    return anim;
}

void ControlCenter::testOpenDetail(Id id) {
    if (id == Id::None) closeDetail();
    else openDetail(id);
}

void ControlCenter::testDetailSlider(UINT msg, float t) {
    const auto& d = env_.cfg->theme().controlCenter.detail;
    const RectF r = detailRect();
    for (auto& row : rows_) {
        if (row.type != Row::Type::Slider) continue;
        const float x0 = r.x + pt(d.padX) + pt(d.sliderTrackStart), x1 = r.right() - pt(d.padX) - pt(d.sliderTrackEndInset);
        POINT p{(LONG)std::round(x0 + (x1 - x0) * t), (LONG)std::round(r.y + pt(row.y + row.h * 0.5f))};
        testMode_ = true;
        onMouse(msg, p);
        return;
    }
}

bool ControlCenter::testAppSlider(UINT msg, float t) {
    const auto& d = env_.cfg->theme().controlCenter.detail;
    const RectF r = detailRect();
    for (auto& row : rows_) {
        if (row.type != Row::Type::AppSlider) continue;
        const float x0 = r.x + pt(d.padX) + pt(appTrackStartPt()), x1 = r.right() - pt(d.padX) - pt(d.appTrackEndInset);
        POINT p{(LONG)std::round(x0 + (x1 - x0) * t), (LONG)std::round(r.y + pt(row.y + row.h * 0.5f))};
        testMode_ = true; // громкость программы в проверке не меняется
        onMouse(msg, p);
        return true;
    }
    return false;
}

float ControlCenter::testAppSliderShown() const {
    for (size_t i = 0; i < rows_.size(); ++i)
        if (rows_[i].type == Row::Type::AppSlider)
            return detailDrag_.held() && detailDragRow_ == (int)i ? detailDrag_.shown(0) : rows_[i].level;
    return -1;
}

int ControlCenter::testAppCount() const {
    return (int)std::count_if(rows_.begin(), rows_.end(), [](const Row& r) { return r.type == Row::Type::AppSlider; });
}

void ControlCenter::buildRows() {
    const auto& d = env_.cfg->theme().controlCenter.detail;
    rows_.clear();
    auto add = [&](Row r) {
        switch (r.type) {
        case Row::Type::Header: r.h = d.headerHeight; break;
        case Row::Type::Section: r.h = d.sectionHeight; break;
        case Row::Type::Item: r.h = d.itemHeight; break;
        case Row::Type::Separator: r.h = d.separatorHeight; break;
        case Row::Type::Footer: r.h = d.footerHeight; break;
        case Row::Type::Slider: r.h = d.sliderHeight; break;
        case Row::Type::AppSlider: r.h = d.appHeight; break;
        case Row::Type::Meter: r.h = d.meterHeight; break;
        }
        rows_.push_back(std::move(r));
    };
    auto item = [&](std::wstring title, std::string sym, bool on, std::function<void()> act, bool lock = false, bool raw = false) {
        Row r{Row::Type::Item, std::move(title), std::move(sym), on};
        r.action = std::move(act);
        r.accessoryLock = lock;
        r.raw = raw;
        add(std::move(r));
    };
    auto footer = [&](std::wstring title, std::function<void()> act) {
        Row r{Row::Type::Footer, std::move(title)};
        r.action = std::move(act);
        add(std::move(r));
    };
    auto header = [&](std::wstring title, bool toggle, bool on, std::function<void()> act, std::wstring value = {}) {
        Row r{Row::Type::Header, std::move(title), "", on, toggle};
        r.action = std::move(act);
        r.value = std::move(value);
        add(std::move(r));
    };
    auto section = [&](std::wstring title) { add(Row{Row::Type::Section, std::move(title)}); };
    auto sep = [&] { add(Row{Row::Type::Separator}); };
    auto openSettings = [this](const wchar_t* uri) {
        return [this, u = std::wstring(uri)] {
            hide();
            openShellPath(u);
        };
    };
    auto refreshRows = [this] {
        buildRows();
        syncOn(false);
        invalidate();
    };
    ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};
    switch (detail_ == Id::None ? detailShown_ : detail_) {
    case Id::WiFi: {
        header(L"Wi-Fi", net.hasWifi, net.wifiOn, [this, net] {
            if (svc_.net) svc_.net->setWifi(!net.wifiOn);
        });
        if (net.hasWifi && net.wifiOn && svc_.devices) {
            auto list = svc_.devices->wifi();
            bool known = false, other = false;
            int n = 0;
            for (auto& w : list) {
                if (n >= d.maxItems) break;
                const bool isKnown = w.connected || !w.profile.empty();
                if (isKnown && !known) {
                    section(L"Известные сети");
                    known = true;
                }
                if (!isKnown && !other) {
                    section(L"Другие сети");
                    other = true;
                }
                item(w.ssid, "wifi", w.connected,
                     [this, w] {
                         if (w.connected) return;
                         if (!w.profile.empty() && svc_.devices) svc_.devices->connectWifi(w);
                         else {
                             // Новая сеть — пароль вводят в системном окне выбора сетей Windows
                             hide();
                             openShellPath(L"ms-availablenetworks:");
                         }
                     },
                     w.secured, true);
                ++n;
            }
            if (list.empty()) section(L"Поиск сетей…");
        }
        sep();
        footer(L"Другие сети…", openSettings(L"ms-availablenetworks:"));
        footer(L"Настройки Wi-Fi…", openSettings(L"ms-settings:network-wifi"));
        break;
    }
    case Id::Bluetooth: {
        header(L"Bluetooth", net.hasBluetooth, net.bluetoothOn, [this, net] {
            if (svc_.net) svc_.net->setBluetooth(!net.bluetoothOn);
        });
        if (net.bluetoothOn && svc_.devices) {
            auto list = svc_.devices->bluetooth();
            if (!list.empty()) section(L"Устройства");
            int n = 0;
            for (auto& b : list) {
                if (n++ >= d.maxItems) break;
                item(b.name, b.symbol, b.connected, openSettings(L"ms-settings:bluetooth"), false, true);
            }
        }
        sep();
        footer(L"Настройки Bluetooth…", openSettings(L"ms-settings:bluetooth"));
        break;
    }
    case Id::Ethernet: {
        // Не из macOS: проводные адаптеры — состояние, скорость, адрес; переключатель — вкл./выкл. (права администратора)
        const bool anyOn = std::any_of(net.ethernet.begin(), net.ethernet.end(), [](const EthernetAdapter& a) { return a.enabled; });
        header(L"Ethernet", !net.ethernet.empty(), anyOn, [this, net, anyOn] {
            if (!svc_.net || testMode()) return;
            for (const EthernetAdapter& a : net.ethernet)
                if (a.enabled == anyOn) svc_.net->setEthernet(a.alias, !anyOn);
        });
        if (!net.ethernet.empty()) section(net.ethernet.size() > 1 ? L"Адаптеры" : L"Адаптер");
        int n = 0;
        for (const EthernetAdapter& a : net.ethernet) {
            if (n++ >= d.maxItems) break;
            const std::wstring state = !a.enabled ? lang::tr(L"Выкл.") : !a.up ? lang::tr(L"Кабель не подключён") : ethernetSpeed(a.speed);
            item(a.alias + L" — " + state, "cable.connector.horizontal", a.up, openSettings(L"ms-settings:network-ethernet"), false, true);
        }
        for (const EthernetAdapter& a : net.ethernet)
            if (a.up && !a.ipv4.empty()) {
                section(L"IP-адрес");
                item(a.ipv4, "network", false, nullptr, false, true);
                break;
            }
        if (net.ethernet.empty()) item(L"Проводных адаптеров нет", "cable.connector.horizontal", false, nullptr);
        sep();
        item(L"Сетевые подключения…", "point.3.connected.trianglepath.dotted", false, [this] {
            hide();
            launchApp(L"ncpa.cpl");
        });
        footer(L"Настройки сети…", openSettings(L"ms-settings:network-ethernet"));
        break;
    }
    case Id::Sound: {
        header(L"Звук", false, false, nullptr);
        add(Row{Row::Type::Slider});
        if (svc_.devices) {
            auto list = svc_.devices->outputs();
            if (!list.empty()) section(L"Выход");
            int n = 0;
            for (auto& o : list) {
                if (n++ >= d.maxItems) break;
                item(
                    o.name, "speaker.wave.2.fill", o.isDefault,
                    [this, o] {
                        if (svc_.devices) svc_.devices->setDefaultOutput(o.id);
                        buildRows();
                        invalidate();
                    },
                    false, true);
            }
        }
        // Громкость программ (микшер Windows): каждая программа со звуком — свой ползунок
        if (svc_.audio) {
            auto apps = svc_.audio->apps();
            if (!apps.empty()) section(L"Громкость программ");
            int n = 0;
            // Колонка имён — по самому длинному из показанных (ползунки всех программ — ровно друг под другом)
            const Font nameFont = design().font(d.appTitleSize, 1.0f);
            float widest = 0;
            for (size_t k = 0; k < apps.size() && (int)k < d.maxApps; ++k) widest = std::max(widest, design().measureRaw(nameFont, apps[k].name));
            appNameCol_ = std::clamp(std::ceil(widest), d.appNameMin, d.appNameMax);
            for (auto& a : apps) {
                if (n++ >= d.maxApps) break;
                Row r{Row::Type::AppSlider, a.name};
                r.raw = true; // имя программы
                r.appKey = a.key;
                r.appExe = a.exePath;
                r.level = a.volume;
                r.muted = a.muted;
                add(std::move(r));
            }
        }
        sep();
        footer(L"Настройки звука…", openSettings(L"ms-settings:sound"));
        break;
    }
    case Id::Display: {
        header(L"Дисплей", false, false, nullptr);
        if (svc_.brightness && svc_.brightness->supported()) add(Row{Row::Type::Slider});
        item(L"Тёмный режим", "circle.lefthalf.filled", controls_ && controls_->isOn(Id::Appearance), [this, refreshRows] {
            if (controls_ && !testMode()) controls_->perform(Id::Appearance);
            refreshRows();
        });
        item(L"Ночной свет", "moon.fill", false, openSettings(L"ms-settings:nightlight"));
        sep();
        footer(L"Настройки дисплея…", openSettings(L"ms-settings:display"));
        break;
    }
    case Id::Focus: {
        header(L"Фокусирование", false, false, nullptr);
        const bool quiet = controls_ && controls_->doNotDisturbOn();
        item(L"Не беспокоить в острове", "moon.fill", quiet, [this, refreshRows, quiet] {
            if (controls_ && !testMode()) controls_->setFocusMinutes(quiet ? 0 : -1);
            refreshRows();
        });
        auto duration = [&](const wchar_t* name, int minutes) {
            item(name, "clock", false, [this, minutes, refreshRows] {
                if (controls_ && !testMode()) controls_->setFocusMinutes(minutes);
                refreshRows();
            });
        };
        duration(L"На 30 минут", 30);
        duration(L"На 1 час", 60);
        sep();
        footer(L"Фокусирование Windows…", openSettings(L"ms-settings:quiethours"));
        break;
    }
    case Id::SystemStats: {
        // [≈] «Система» (не из macOS): по разделу на процессор, видеокарту и память — загрузка и температура строками
        // «название — значение» с полосой под ними (как полосы ползунков), внизу — Диспетчер задач
        const SystemStatsSample s = controls_ && controls_->services().stats ? controls_->services().stats->sample() : SystemStatsSample{};
        const auto& st = env_.cfg->theme().controlCenter.stats;
        auto meter = [&](std::wstring title, std::wstring value, float level, bool hot = false) {
            Row r{Row::Type::Meter, std::move(title)};
            r.value = std::move(value);
            r.level = level;
            r.hot = hot;
            add(std::move(r));
        };
        auto temp = [&](float t) { return t < 0 ? -1.0f : std::clamp(t / std::max(1.0f, st.tempMax), 0.0f, 1.0f); };
        header(L"Система", false, false, nullptr);
        section(s.cpuName.empty() ? L"Процессор" : s.cpuName);
        rows_.back().raw = !s.cpuName.empty();
        meter(L"Загрузка", statsLoad(s.cpuLoad), s.cpuLoad);
        const auto temperature = [&]() -> std::wstring {
            if (s.cpuTemp >= 0) return statsTemp(s.cpuTemp);
            if (s.argus == ArgusState::Missing) return lang::tr(L"Нужен Argus 0.10.1+");
            if (s.argus == ArgusState::Unavailable) return lang::tr(L"Argus недоступен");
            if (s.argus == ArgusState::Stale) return lang::tr(L"Нет свежих данных");
            if (s.argus == ArgusState::NoSensor || s.cpuTempMissing) return lang::tr(L"Нет данных ЦП");
            return lang::tr(L"нужна программа-датчик");
        };
        meter(s.argus == ArgusState::Ok ? L"Температура · Argus" : L"Температура", temperature(), temp(s.cpuTemp), s.cpuTemp >= st.hotTemp);
        if (!s.gpuName.empty()) {
            section(s.gpuName);
            rows_.back().raw = true;
            meter(L"Загрузка", statsLoad(s.gpuLoad), s.gpuLoad);
            meter(L"Температура", statsTemp(s.gpuTemp), temp(s.gpuTemp), s.gpuTemp >= st.hotTemp);
        }
        if (s.memTotal > 0) {
            section(L"Память");
            meter(L"Используется",
                  lang::trf(L"{0} из {1} ГБ", {lang::number(s.memUsed / 1073741824.0, 1), lang::number(s.memTotal / 1073741824.0, 0)}),
                  (float)(s.memUsed / s.memTotal));
        }
        sep();
        footer(L"Диспетчер задач…", [this] {
            hide();
            if (!testMode()) launchApp(L"taskmgr.exe");
        });
        break;
    }
    case Id::Battery: {
        // Как меню аккумулятора macOS: заряд справа в заголовке, ниже — режимы питания. У Windows это схемы
        // электропитания («Сбалансированная», «Высокая производительность»…), у ПК без батареи — то же без заряда
        const sys::PowerState ps = sys::powerState();
        std::wstring value = ps.hasBattery ? lang::percent(ps.percent) : lang::tr(L"От сети");
        if (ps.hasBattery && ps.charging) value = lang::trf(L"Заряжается, {0}", {value});
        header(ps.hasBattery ? L"Аккумулятор" : L"Электропитание", false, false, nullptr, value);
        const auto plans = sys::powerPlans();
        if (!plans.empty()) section(L"Схема электропитания");
        for (const sys::PowerPlan& p : plans)
            item(p.name, planSymbol(p.name), p.active, [this, g = p.guid] {
                if (!testMode()) sys::setPowerPlan(g);
                buildRows();
                invalidate();
            });
        if (ps.hasBattery) item(L"Экономия заряда", "leaf.fill", ps.saver, openSettings(L"ms-settings:batterysaver"));
        sep();
        footer(L"Настройки электропитания…", openSettings(L"ms-settings:powersleep"));
        break;
    }
    case Id::UserSwitch: {
        // Быстрое переключение пользователей: экран входа (программы продолжают работать), блокировка, учётные записи
        header(sys::userDisplayName(), false, false, nullptr);
        item(L"Окно входа…", "person.2.fill", false, [this] {
            hide();
            if (!testMode()) sys::switchUser();
        });
        item(L"Заблокировать экран", "lock.fill", false, [this] {
            hide();
            if (!testMode()) sys::lockScreen();
        });
        sep();
        footer(L"Настройки учётных записей…", openSettings(L"ms-settings:otherusers"));
        break;
    }
    default: break;
    }
    // Панель не ниже края экрана: лишние строки списка убираем с конца (весь список — «Другие сети…» и «Настройки…»),
    // раздел без строк — тоже. Выше сетки — можно: Пункт управления на это время вырастает под панель
    if (height_ > 0) {
        const float maxPt = detailMaxPt();
        auto total = [&] {
            float h = d.padTop + d.padBottom;
            for (auto& r : rows_) h += r.h;
            return h;
        };
        while (total() > maxPt) {
            auto last = std::find_if(rows_.rbegin(), rows_.rend(),
                                     [](const Row& r) { return r.type == Row::Type::Item || r.type == Row::Type::AppSlider; });
            if (last == rows_.rend()) break;
            rows_.erase(std::next(last).base());
            for (size_t i = 0; i < rows_.size(); ++i) {
                const bool empty = rows_[i].type == Row::Type::Section && rows_[i].title.find(L'…') == std::wstring::npos &&
                                   (i + 1 >= rows_.size() || (rows_[i + 1].type != Row::Type::Item && rows_[i + 1].type != Row::Type::AppSlider));
                if (empty) {
                    rows_.erase(rows_.begin() + i);
                    break;
                }
            }
        }
    }
    float y = d.padTop;
    for (auto& r : rows_) {
        r.y = y;
        y += r.h;
    }
}

float ControlCenter::detailHeightPt() const {
    const auto& d = env_.cfg->theme().controlCenter.detail;
    float h = d.padTop + d.padBottom;
    for (auto& r : rows_) h += r.h;
    return h;
}

float ControlCenter::detailMaxPt() const {
    const auto& c = env_.cfg->theme().controlCenter;
    const float grid = height_ / scale() - c.editGap - c.editHeight;
    const float screen = (float)(monitor_.work.bottom - contentRect().top) / scale() - c.screenMargin;
    if (menu_) return screen;
    return std::max(grid, screen);
}

RectF ControlCenter::detailRect() const {
    // Подробная панель — во всю ширину Пункта управления, сверху; выше сетки — Пункт управления растёт под неё
    return RectF{0, 0, width_, std::min(pt(detailHeightPt()), pt(detailMaxPt()))};
}

RectF ControlCenter::detailShape(float t) const { return lerpRect(detailFrom_, detailRect(), t); }

void ControlCenter::drawDetail(ControlPainter& P, float a0, float t) {
    const auto& c = env_.cfg->theme().controlCenter;
    const auto& d = c.detail;
    const Palette& light = env_.cfg->theme().light;
    auto* d2d = env_.dev->d2d.Get();
    RectF shape = animated(detailShape(t), a0);
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    const float s = k + (1.0f - k) * a0; // масштаб появления — как у формы
    // [M] Содержимое панели видно почти весь переход (обрезается по форме): появляется, едва форма тронулась,
    // и при возврате держится до самого конца, гаснув лишь на последней десятой пути
    const float ca = a0 * std::clamp((t - 0.03f) / 0.3f, 0.0f, 1.0f); // видно почти до самого конца, едет с формой
    if (ca <= 0.002f) return;
    const VibrantColors& V = P.colors();
    D2D1_COLOR_F text = withAlpha(V.label, ca), sub = withAlpha(V.secondary, ca), faint = withAlpha(V.fill, ca);
    const D2D1_COLOR_F glyph = withAlpha(V.glyph, ca);
    const bool add = V.plusLighter;
    auto Pt = [&](float v) { return pt(v) * s; };
    d2d->PushAxisAlignedClip(toD2D(shape), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const float x0 = shape.x + Pt(d.padX), x1 = shape.right() - Pt(d.padX);
    // [M] Общий принцип перехода: пока форма едет между плиткой и панелью, содержимое, у которого есть двойник
    // в плитке (заголовок, полоса ползунка и её значки), едет с панельных отступов на отступы плитки, и при t = 0
    // совпадает с содержимым плитки пиксель в пиксель — ничего не «отделяется» в конце. k = t: тот же ход, что у формы
    const float kMorph = std::clamp(t, 0.0f, 1.0f);
    const Id src = detailShown_;
    ControlSize srcSize = ControlSize::Wide;
    for (const Module& m : modules_)
        if (m.id == src) srcSize = m.size;
    const bool srcSlider = (src == Id::Display || src == Id::Sound) && srcSize == ControlSize::Wide, srcSound = src == Id::Sound;
    auto mix = [&](float tileV, float panelV) { return tileV + (panelV - tileV) * kMorph; };
    bool sliderDone = false;
    for (size_t i = 0; i < rows_.size(); ++i) {
        const Row& r = rows_[i];
        const float y = shape.y + Pt(r.y), h = Pt(r.h);
        // Как в меню: строка подсвечивается уже при наведении, при нажатии — сильнее
        const bool pressedRow = (int)i == rowPressed_ && r.action, hoverRow = (int)i == rowHover_ && r.action && rowPressed_ < 0;
        if ((pressedRow || hoverRow) && r.type != Row::Type::Header) {
            brush_->SetColor(withAlpha(pressedRow ? V.press : V.hover, ca));
            const float rad = Pt(d.highlightRadius);
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(shape.x + Pt(d.highlightInset), y, shape.right() - Pt(d.highlightInset), y + h),
                                                        rad, rad),
                                      brush_.Get());
        }
        switch (r.type) {
        case Row::Type::Header: {
            float hx = x0, hy = y + Pt(d.headerBaseline);
            if (i == 0 && srcSlider) { // заголовок панели ↔ заголовок плитки-ползунка
                hx = mix(shape.x + Pt(c.sliderTitleX), x0);
                hy = mix(shape.y + Pt(c.sliderTitleBaseline), y + Pt(d.headerBaseline));
            }
            P.textAt(r.title, d.headerTitleSize, DWRITE_FONT_WEIGHT_BOLD, hx, hy, x1 - x0 - Pt(60), text, s, add);
            if (!r.value.empty()) {
                // Значение справа («75 %», «От сети») — тусклее заголовка
                Font f = design().font(d.itemTextSize, scale() * s, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing);
                brush_->SetColor(sub);
                if (add) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
                design().drawText(d2d, f, r.value, D2D1::RectF(x0 + (x1 - x0) * 0.4f, y, x1, y + h), brush_.Get());
                d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
            }
            if (r.toggle) {
                // Переключатель как в macOS: синяя капсула и белый «кружок»
                const float sw = Pt(d.switchWidth), sh = Pt(d.switchHeight);
                const float sx = x1 - sw, sy = y + (h - sh) * 0.5f;
                brush_->SetColor(r.on ? withAlpha(light.tint, ca) : faint);
                d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sx, sy, sx + sw, sy + sh), sh / 2, sh / 2), brush_.Get());
                const float kk = sh - Pt(3);
                const float kx = r.on ? sx + sw - Pt(1.5f) - kk : sx + Pt(1.5f);
                brush_->SetColor(D2D1::ColorF(1, 1, 1, ca));
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx + kk / 2, sy + sh / 2), kk / 2, kk / 2), brush_.Get());
            }
            break;
        }
        case Row::Type::Section:
            P.textAt(r.title, d.sectionTitleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, x0, y + Pt(d.sectionBaseline), x1 - x0, sub, s, add, r.raw);
            break;
        case Row::Type::Separator:
            brush_->SetColor(withAlpha(V.separator, ca));
            d2d->FillRectangle(D2D1::RectF(x0, y + h * 0.5f - std::max(0.5f, scale() * 0.5f), x1, y + h * 0.5f + std::max(0.5f, scale() * 0.5f)),
                               brush_.Get());
            break;
        case Row::Type::Item: {
            const float cd = Pt(d.itemCircle);
            const float cx = x0 + cd * 0.5f, cy = y + h * 0.5f;
            brush_->SetColor(r.on ? withAlpha(light.tint, ca) : faint);
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), cd / 2, cd / 2), brush_.Get());
            P.symbol(r.symbol.c_str(), cx, cy, Pt(d.itemSymbol), r.on ? D2D1::ColorF(1, 1, 1, ca) : glyph, DWRITE_FONT_WEIGHT_MEDIUM);
            const float tx = x0 + Pt(d.itemTextX - d.padX);
            P.textAt(r.title, d.itemTextSize, DWRITE_FONT_WEIGHT_REGULAR, tx, y + Pt(d.itemBaseline), x1 - tx - Pt(18), text, s, add, r.raw);
            if (r.accessoryLock) P.symbol("lock.fill", x1 - Pt(5), cy, Pt(d.itemSymbol * 0.85f), sub, DWRITE_FONT_WEIGHT_MEDIUM, add);
            break;
        }
        case Row::Type::Footer:
            P.textAt(r.title, d.itemTextSize, DWRITE_FONT_WEIGHT_REGULAR, x0, y + Pt(d.footerBaseline), x1 - x0, text, s, add);
            break;
        case Row::Type::Slider: {
            const bool sound = detailShown_ == Id::Sound;
            // Пока держат — ручка там, куда тянут (общий ползунок ui/Slider.h), а не по значению системы
            const bool held = detailDrag_.held() && detailDragRow_ == (int)i;
            const float v = held ? detailDrag_.shown(0) : P.sliderValue(sound ? Id::Sound : Id::Display);
            float ty = y + h * 0.5f, sx0 = x0 + Pt(d.sliderTrackStart), sx1 = x1 - Pt(d.sliderTrackEndInset);
            float ixL = x0 + Pt(d.sliderIconX), ixR = x1 - Pt(d.sliderIconRightX);
            if (!sliderDone && srcSlider) { // полоса панели ↔ полоса плитки (у «Звука» справа ещё кнопка выхода)
                sliderDone = true;
                ty = mix(shape.y + Pt(c.trackY), ty);
                sx0 = mix(shape.x + Pt(srcSound ? c.soundTrackStart : c.trackStart), sx0);
                sx1 = mix(shape.right() - Pt(srcSound ? c.soundTrackEndInset : c.trackEndInset), sx1);
                ixL = mix(shape.x + Pt(srcSound ? c.speakerIconX : c.sliderIconX), ixL);
                ixR = mix(shape.right() - Pt(srcSound ? c.soundIconRightX : c.sliderIconRightX), ixR);
            }
            const float endK = (float)std::clamp(detailEndScale_.value(), -0.5, 1.0);
            const float endL = 1.0f + (detailEndSide_ < 0 ? endK : 0.0f), endR = 1.0f + (detailEndSide_ > 0 ? endK : 0.0f);
            P.symbol(sound ? "speaker.fill" : "sun.min.fill", ixL, ty, Pt(sound ? c.speakerSmall : c.sliderIconSmall) * endL, glyph);
            P.symbol(sound ? "speaker.wave.3.fill" : "sun.max.fill", ixR, ty, Pt(sound ? c.speakerBig : c.sliderIconBig) * endR, glyph);
            // [M] как у ползунков сетки: таблетка под курсором, стеклянный прямоугольник пока зажат
            const bool knob = (detailSliderHover_ == (int)i && !detailDrag_.held()) || held;
            P.sliderTrack(sx0, sx1, ty, Pt(c.trackHeight), v, true, ca, knob ? 1.0f : 0.0f, Pt(c.knobWidth), Pt(c.knobHeight),
                          held ? (float)std::clamp(detailKnobGlass_.value(), 0.0, 1.0) : 0.0f);
            break;
        }
        case Row::Type::Meter: {
            // Показание «Системы»: название слева, значение справа (тусклее; горячая температура — оранжевым), полоса под ними
            P.textAt(r.title, d.itemTextSize, DWRITE_FONT_WEIGHT_REGULAR, x0, y + Pt(d.meterBaseline), (x1 - x0) * 0.5f, text, s, add);
            {
                Font f = design().font(d.itemTextSize, scale() * s, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing);
                brush_->SetColor(r.hot ? withAlpha(light.orange, ca) : sub);
                if (add) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
                const float top = y + Pt(d.meterBaseline) - f.lineHeight;
                design().drawTextRaw(d2d, f, r.value, D2D1::RectF(x0 + (x1 - x0) * 0.3f, top, x1, top + f.lineHeight * 1.5f), brush_.Get());
                d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
            }
            if (r.level >= 0) {
                const float bh = Pt(d.meterBar), by = y + Pt(d.meterBarY);
                brush_->SetColor(faint);
                d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, by, x1, by + bh), bh / 2, bh / 2), brush_.Get());
                const float w = std::max(bh, (x1 - x0) * std::clamp(r.level, 0.0f, 1.0f));
                brush_->SetColor(r.hot ? withAlpha(light.orange, ca) : withAlpha(V.glyph, ca));
                d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, by, x0 + w, by + bh), bh / 2, bh / 2), brush_.Get());
            }
            break;
        }
        case Row::Type::AppSlider: {
            // Одна линия: значок программы, имя на его уровне, ползунок справа (тот же, что у общей громкости). Без звука —
            // значок и имя бледнее, полоса пустая
            const float ia = r.muted ? 0.4f : 1.0f;
            const float icx = x0 + Pt(d.appIconX), icy = y + h * 0.5f, is = Pt(d.appIcon);
            if (ID2D1Bitmap* bmp = appIcon(r))
                d2d->DrawBitmap(bmp, D2D1::RectF(icx - is / 2, icy - is / 2, icx + is / 2, icy + is / 2), ca * ia,
                                D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            else
                P.symbol("app.fill", icx, icy, is * 0.8f, withAlpha(V.glyph, ca * ia));
            const float nx = x0 + Pt(d.appNameX), sx0 = x0 + Pt(appTrackStartPt()), sx1 = x1 - Pt(d.appTrackEndInset);
            P.textAt(r.title, d.appTitleSize, DWRITE_FONT_WEIGHT_REGULAR, nx, y + Pt(d.appTitleBaseline), Pt(appNameCol_),
                     r.muted ? withAlpha(V.label, ca * 0.45f) : text, s, add, true);
            const bool held = detailDrag_.held() && detailDragRow_ == (int)i;
            const float v = held ? detailDrag_.shown(0) : (r.muted ? 0.0f : r.level);
            const bool knob = (detailSliderHover_ == (int)i && !detailDrag_.held()) || held;
            P.sliderTrack(sx0, sx1, y + h * 0.5f, Pt(c.trackHeight), v, true, ca, knob ? 1.0f : 0.0f, Pt(c.knobWidth),
                          Pt(c.knobHeight), held ? (float)std::clamp(detailKnobGlass_.value(), 0.0, 1.0) : 0.0f);
            break;
        }
        }
    }
    d2d->PopAxisAlignedClip();
}

// ───────────────────────────── ввод ─────────────────────────────

std::vector<RECT> ControlCenter::hitRects() {
    if (modules_.empty()) buildLayout();
    std::vector<RECT> out;
    if (detailShown_ != Id::None || editing_) {
        // С подробной панелью и в режиме правки ловим всю область Пункта управления: клик мимо панели — назад к сетке,
        // в режиме правки пустые ячейки — места, куда кладут модули
        const RECT& cr = contentRect();
        out.push_back(RECT{0, 0, (LONG)std::ceil(width_), menu_ ? cr.bottom - cr.top : std::max((LONG)std::ceil(height_), cr.bottom - cr.top)});
        return out;
    }
    for (auto& m : modules_)
        out.push_back(RECT{(LONG)m.rect.x, (LONG)m.rect.y, (LONG)std::ceil(m.rect.right()), (LONG)std::ceil(m.rect.bottom())});
    return out;
}

int ControlCenter::moduleAt(POINT p) const {
    for (size_t i = 0; i < modules_.size(); ++i)
        if (modules_[i].rect.contains((float)p.x, (float)p.y)) return (int)i;
    return -1;
}

void ControlCenter::sliderSpan(const Module& m, float& x0, float& x1) const {
    const auto& c = env_.cfg->theme().controlCenter;
    if (m.size != ControlSize::Wide) {
        x0 = m.rect.x + pt(c.compactTrackStart);
        x1 = m.rect.right() - pt(c.compactTrackEndInset);
        return;
    }
    x0 = m.rect.x + pt(m.id == Id::Display ? c.trackStart : c.soundTrackStart);
    x1 = m.rect.right() - pt(m.id == Id::Display ? c.trackEndInset : c.soundTrackEndInset);
}

// Ползунок плитки — общая логика ui/Slider.h: значение — по центру ручки (таблетка стоит с отступом в полширины от
// концов полосы), за ручку — без прыжка, по полосе — ручка встаёт под курсор; пока держат, ручка рисуется там, куда
// тянут, а система получает значение следом
void ControlCenter::setSlider(Module& m, POINT p, bool press) {
    const auto& c = env_.cfg->theme().controlCenter;
    float tx0 = 0, tx1 = 0;
    sliderSpan(m, tx0, tx1);
    const SliderTrack track{tx0, tx1, pt(c.knobWidth)};
    const float v = press ? m.drag.press(track, (float)p.x, systemValue(m.id), pt(env_.cfg->theme().slider.grabSlop))
                          : m.drag.drag(track, (float)p.x);
    endBounceOnValue(m.endScale, m.endPhase, m.endSide, m.lastV, v, dragging_);
    invalidate();
    applySlider(m.id, v);
}

float ControlCenter::systemValue(Id id) const {
    if (id == Id::Display) return svc_.brightness ? svc_.brightness->brightness() : 0.5f;
    return svc_.audio ? (svc_.audio->muted() ? 0.0f : svc_.audio->volume()) : 0.5f;
}

void ControlCenter::applySlider(Id id, float v) {
    if (testMode()) return; // самопроверка: яркость и громкость системы не трогаем
    if (id == Id::Display && svc_.brightness && svc_.brightness->supported()) svc_.brightness->setBrightness(v);
    if (id == Id::Sound && svc_.audio) svc_.audio->setVolume(v);
}

bool ControlCenter::testSliderTrack(Id id, float& x0, float& x1, float& y) const {
    for (const Module& m : modules_)
        if (m.id == id && m.kind == Kind::Slider) {
            const auto& c = env_.cfg->theme().controlCenter;
            sliderSpan(m, x0, x1);
            const SliderTrack tr{x0, x1, pt(c.knobWidth)};
            x0 = tr.knobX(0) / scale(), x1 = tr.knobX(1) / scale();
            y = (m.rect.y + pt(c.trackY)) / scale();
            return true;
        }
    return false;
}

float ControlCenter::testSliderShown(Id id) const {
    for (const Module& m : modules_)
        if (m.id == id) return m.drag.shown(systemValue(id));
    return -1;
}

float ControlCenter::testSliderGlass(Id id) const {
    for (const Module& m : modules_)
        if (m.id == id) return (float)m.knobGlass.value();
    return -1;
}

float ControlCenter::testDetailSliderShown() const { return detailDrag_.shown(systemValue(detail_ == Id::Display ? Id::Display : Id::Sound)); }

void ControlCenter::detailMouse(UINT msg, POINT p) {
    const auto& d = env_.cfg->theme().controlCenter.detail;
    RectF r = detailRect();
    auto rowAt = [&]() -> int {
        if (!r.contains((float)p.x, (float)p.y)) return -1;
        for (size_t i = 0; i < rows_.size(); ++i)
            if (p.y >= r.y + pt(rows_[i].y) && p.y < r.y + pt(rows_[i].y + rows_[i].h)) return (int)i;
        return -2; // внутри панели, но не на строке
    };
    // Общий ползунок ui/Slider.h: за ручку — без прыжка, по полосе — ручка под курсор, пока держат — там, куда тянут.
    // Ползунков в панели несколько (общая громкость и «Громкость программ») — держат тот, что в строке detailDragRow_
    auto sliderValue = [&](float x, bool press) {
        if (detailDragRow_ < 0 || detailDragRow_ >= (int)rows_.size()) return;
        Row& row = rows_[detailDragRow_];
        const float knobW = pt(env_.cfg->theme().controlCenter.knobWidth), slop = pt(env_.cfg->theme().slider.grabSlop);
        if (row.type == Row::Type::AppSlider) {
            const SliderTrack track{r.x + pt(d.padX) + pt(appTrackStartPt()), r.right() - pt(d.padX) - pt(d.appTrackEndInset), knobW};
            const float v = press ? detailDrag_.press(track, x, row.muted ? 0.0f : row.level, slop) : detailDrag_.drag(track, x);
            row.level = v;
            row.muted = row.muted && v <= 0.001f;
            pendingAppKey_ = row.appKey;
            pendingAppV_ = v;
            invalidate(); // отдаём системе в кадре (flushAppVolume), ручка рисуется сразу
            return;
        }
        const SliderTrack track{r.x + pt(d.padX) + pt(d.sliderTrackStart), r.right() - pt(d.padX) - pt(d.sliderTrackEndInset), knobW};
        const Id id = detail_ == Id::Display ? Id::Display : Id::Sound;
        const float v = press ? detailDrag_.press(track, x, systemValue(id), slop) : detailDrag_.drag(track, x);
        endBounceOnValue(detailEndScale_, detailEndPhase_, detailEndSide_, detailLastV_, v, detailDrag_.held());
        applySlider(id, v);
        invalidate();
    };
    auto isSlider = [&](int i) { return i >= 0 && (rows_[i].type == Row::Type::Slider || rows_[i].type == Row::Type::AppSlider); };
    switch (msg) {
    case WM_LBUTTONDOWN: {
        int i = rowAt();
        if (i == -1) {
            closeDetail(); // мимо панели — назад к сетке
            return;
        }
        if (i >= 0 && rows_[i].type == Row::Type::AppSlider && p.x < r.x + pt(d.padX) + pt(d.appNameX) - pt(2)) {
            // Значок программы — без звука / со звуком
            Row& row = rows_[i];
            row.muted = !row.muted;
            if (svc_.audio && !testMode()) svc_.audio->setAppMuted(row.appKey, row.muted);
            invalidate();
            return;
        }
        if (isSlider(i)) {
            detailDragRow_ = i;
            detailKnobGlass_.snap(0);
            detailKnobGlass_.setTarget(1.0, env_.cfg->motion().slider.knobGlass); // [M] ручка становится стеклянной
            sliderValue((float)p.x, true);
            return;
        }
        rowPressed_ = i >= 0 && rows_[i].action ? i : -1;
        invalidate();
        break;
    }
    case WM_MOUSEMOVE: {
        if (detailDrag_.held()) {
            sliderValue((float)p.x, false);
            break;
        }
        const int i = rowAt();
        const int h = i >= 0 && rows_[i].action ? i : -1;
        const int sh = isSlider(i) ? i : -1;
        if (h != rowHover_ || sh != detailSliderHover_) {
            rowHover_ = h;
            detailSliderHover_ = sh;
            invalidate();
        }
        break;
    }
    case WM_LBUTTONUP: {
        if (detailDrag_.held()) {
            detailDrag_.release();
            flushAppVolume(); // последнее значение — сразу
            detailKnobGlass_.setTarget(0.0, env_.cfg->motion().slider.knobGlass);
            const bool master = detailDragRow_ >= 0 && detailDragRow_ < (int)rows_.size() && rows_[detailDragRow_].type == Row::Type::Slider;
            if (detail_ == Id::Sound && master && !testMode()) uisound::volumeFeedback();
            invalidate();
            return;
        }
        int i = rowAt();
        if (i >= 0 && i == rowPressed_) {
            if (rows_[i].type == Row::Type::Header) {
                if (rows_[i].toggle && rows_[i].action) rows_[i].action();
                else if (!menu_) closeDetail();
            } else if (rows_[i].action) {
                rows_[i].action();
            }
        } else if (i >= 0 && rows_[i].type == Row::Type::Header && !rows_[i].toggle && !menu_) {
            closeDetail(); // клик по заголовку — назад
        }
        rowPressed_ = -1;
        invalidate();
        break;
    }
    }
}

void ControlCenter::onMouse(UINT msg, POINT p) {
    const auto& mo = env_.cfg->motion().controlCenter;
    if (msg == WM_MOUSELEAVE) {
        if (rowHover_ >= 0) {
            rowHover_ = -1;
            invalidate();
        }
        if (hover_ >= 0 && !dragging_) setHover(-1, p);
        return;
    }
    if (editing_) {
        // ── режим правки: «−» убирает модуль, модуль переносят мышью (соседи, которых он накроет, съезжают вниз),
        // правая кнопка — меню размера; включать и открывать в нём ничего нельзя ──
        const auto& c = env_.cfg->theme().controlCenter;
        switch (msg) {
        case WM_RBUTTONDOWN: {
            if (moveLifted_) return;
            const int idx = moduleAt(p);
            if (idx < 0 || modules_[idx].id == Id::Edit || !onModuleMenu) return;
            moveId_ = Id::None;
            ReleaseCapture(); // дальше кнопкой распоряжается меню (его хуки)
            const RECT& cr = contentRect();
            onModuleMenu(modules_[idx].id, modules_[idx].size, POINT{cr.left + p.x, cr.top + p.y});
            return;
        }
        case WM_LBUTTONDOWN: {
            if (int b = badgeAt(p); b >= 0) {
                removeModule(b);
                return;
            }
            const int idx = moduleAt(p);
            if (idx >= 0 && modules_[idx].id != Id::Edit) {
                moveId_ = modules_[idx].id;
                moveLifted_ = false;
                moveStart_ = moveCur_ = p;
                grab_ = POINT{p.x - (LONG)modules_[idx].rect.x, p.y - (LONG)modules_[idx].rect.y};
            }
            return;
        }
        case WM_MOUSEMOVE: {
            const int idx = moduleIndex(moveId_);
            if (idx < 0) return;
            moveCur_ = p;
            if (!moveLifted_ && std::hypot((float)(p.x - moveStart_.x), (float)(p.y - moveStart_.y)) > pt((float)mo.dragThreshold)) {
                moveLifted_ = true;
                landing_ = Id::None;
                lift_.setTarget(1.0, mo.lift);
                dropT_.setTarget(1.0, mo.press);
                // Раскладка до перетаскивания: соседи съезжают относительно неё, а не того, что уже сдвинуто
                dragBase_ = placeSlots(editSlots_ ? *editSlots_ : explicitSlots(), nullptr);
                dropTarget_ = Cell{};
            }
            if (moveLifted_) {
                const Module& m = modules_[idx];
                // Над Пунктом управления (с запасом в полъячейки) — место под модулем; дальше — вернётся на своё
                const float margin = pt(c.cell * 0.5f);
                const bool over = p.x > -margin && p.y > -margin && p.x < width_ + margin && p.y < height_ + margin;
                const Id id = m.id;
                const ControlSize size = m.size;
                previewDrop(id, size, over ? dropCell((float)(p.x - grab_.x), (float)(p.y - grab_.y), m.w, m.h) : Cell{});
                invalidate();
            }
            return;
        }
        case WM_LBUTTONUP: {
            const int idx = moduleIndex(moveId_);
            const bool lifted = moveLifted_;
            moveId_ = Id::None;
            moveLifted_ = false;
            lift_.setTarget(0.0, mo.lift);
            dropT_.setTarget(0.0, mo.press);
            if (idx < 0 || !lifted) return;
            // Модуль летит на место с того места, где его отпустили, и уменьшается до обычного
            Module& m = modules_[idx];
            const RectF at{(float)(p.x - grab_.x), (float)(p.y - grab_.y), m.rect.w, m.rect.h};
            m.dx.snap(at.x - m.rect.x);
            m.dy.snap(at.y - m.rect.y);
            m.dx.setTarget(0, mo.move);
            m.dy.setTarget(0, mo.move);
            landing_ = m.id;
            if (previewSlots_ && editSlots_) {
                editSlots_ = std::move(*previewSlots_);
                previewSlots_.reset();
                dropTarget_ = Cell{};
                commitLayout();
            }
            dropTarget_ = Cell{};
            invalidate();
            return;
        }
        default: return;
        }
    }
    if (detail_ != Id::None) {
        if (hover_ >= 0) setHover(-1, p);
        detailMouse(msg, p);
        return;
    }
    if (detailShown_ != Id::None) return; // панель ещё закрывается
    int idx = moduleAt(p);
    if (msg == WM_MOUSEMOVE && !dragging_) setHover(idx, p);
    switch (msg) {
    case WM_RBUTTONDOWN:
        // Меню модуля — и без режима правки: размер, «Скопировать в строку меню», «Удалить»
        if (idx >= 0 && modules_[idx].id != Id::Edit && !dragging_ && onModuleMenu) {
            if (pressed_ >= 0 && pressed_ < (int)modules_.size()) modules_[pressed_].press.setTarget(0.0, mo.press);
            pressed_ = -1;
            ReleaseCapture();
            const RECT& cr = contentRect();
            onModuleMenu(modules_[idx].id, modules_[idx].size, POINT{cr.left + p.x, cr.top + p.y});
        }
        break;
    case WM_LBUTTONDOWN:
        pressed_ = idx;
        if (idx >= 0 && modules_[idx].kind == Kind::Slider) {
            // Заголовок слайдера и кнопка выхода звука открывают панель, полоса — меняет значение
            const auto& c = env_.cfg->theme().controlCenter;
            const Module& m = modules_[idx];
            const bool onTitle = p.y < m.rect.y + pt(c.trackY - 9);
            const bool onOutput = m.id == Id::Sound && m.size == ControlSize::Wide &&
                                  p.x > m.rect.right() - pt(c.outputButtonX + c.outputButtonSize * 0.7f);
            if (!onTitle && !onOutput) {
                dragging_ = true;
                dragSlider_ = modules_[idx].id;
                pressed_ = -1;
                modules_[idx].knobGlass.setTarget(1.0, env_.cfg->motion().slider.knobGlass); // [M] ручка — стекло, плитка — нет
                setSlider(modules_[idx], p, true);
            }
        }
        if (pressed_ >= 0 && modules_[pressed_].kind != Kind::Slider) modules_[pressed_].press.setTarget(1.0, mo.press);
        invalidate();
        break;
    case WM_MOUSEMOVE:
        if (dragging_)
            for (Module& m : modules_)
                if (m.id == dragSlider_) setSlider(m, p, false);
        break;
    case WM_LBUTTONUP:
        if (dragging_) {
            dragging_ = false;
            for (auto& m : modules_)
                if (m.id == dragSlider_) {
                    m.drag.release();
                    m.knobGlass.setTarget(0.0, env_.cfg->motion().slider.knobGlass);
                }
            if (dragSlider_ == Id::Sound && !testMode()) uisound::volumeFeedback(); // отпустили ползунок громкости
        } else if (idx >= 0 && idx == pressed_) {
            activate(modules_[idx], p);
        }
        if (pressed_ >= 0 && pressed_ < (int)modules_.size()) modules_[pressed_].press.setTarget(0.0, mo.press);
        pressed_ = -1;
        invalidate();
        break;
    case WM_MOUSEWHEEL: {
        // Колесо над Пунктом управления — громкость (дельта приходит в x)
        if (svc_.audio) {
            svc_.audio->setVolume(svc_.audio->volume() + (p.x > 0 ? 0.04f : -0.04f));
            if (!testMode()) uisound::volumeFeedback(); // шаг колесом — как шаг клавишей
        }
        invalidate();
        break;
    }
    }
}

void ControlCenter::activate(Module& m, POINT p) {
    const auto& c = env_.cfg->theme().controlCenter;
    if (m.id == Id::Edit) {
        if (onEditControls) onEditControls();
        return;
    }
    const ControlInfo* info = controlInfo(m.id);
    if (!info || !controls_) return;
    // Плитка-переключатель: круг со значком — включить/выключить, подпись — подробная панель (как в Tahoe)
    const bool onIcon = m.kind == Kind::Tile && p.x < m.rect.x + pt(c.tileTextX) - pt(4);
    switch (m.id) {
    case Id::NowPlaying: {
        if (!svc_.media) break;
        // Кнопки — полоса вокруг ряда управления; клик по обложке/названию — ничего
        float cy = m.rect.y + pt(c.npControlsY);
        if (std::abs(p.y - cy) > pt(c.npPlay)) break;
        float dx = p.x - m.rect.cx();
        if (dx < -pt(c.npSkipDX) * 0.5f) svc_.media->previous();
        else if (dx > pt(c.npSkipDX) * 0.5f) svc_.media->next();
        else svc_.media->playPause();
        break;
    }
    case Id::Display:
    case Id::Sound:
    case Id::Battery:
    case Id::SystemStats:
    case Id::UserSwitch: openDetail(m.id); break;
    case Id::WiFi:
    case Id::Bluetooth: {
        // Нет Wi-Fi-модуля или Bluetooth — сразу настройки Windows
        const ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};
        if (!(m.id == Id::WiFi ? net.hasWifi : net.hasBluetooth)) {
            hide();
            if (!testMode()) controls_->perform(m.id);
            return;
        }
        if (m.kind == Kind::Tile && !onIcon) openDetail(m.id);
        else if (!testMode()) controls_->perform(m.id);
        break;
    }
    default:
        if (info->detail && m.kind == Kind::Tile && !onIcon && controls_->available(m.id)) {
            openDetail(m.id);
            break;
        }
        if (controls_->leavesPanel(m.id)) {
            hide();
            if (!testMode()) controls_->perform(m.id);
            return;
        }
        if (!testMode()) controls_->perform(m.id);
        break;
    }
    syncOn(false);
    invalidate();
}

// ───────────────────────────── режим правки ─────────────────────────────

float ControlCenter::editDim() const {
    return env_.cfg->theme().controlCenter.editDim * (float)std::clamp(slotsT_.value(), 0.0, 1.0);
}

// [M] rec14: после «Готово» кнопка проявляется поверх первого ряда пустых ячеек вместе с их таянием
float ControlCenter::editButtonHidden() const {
    return (float)std::clamp(std::max(editT_.value(), slotsT_.value()), 0.0, 1.0);
}

bool ControlCenter::contains(Id id) const {
    int rows = 0;
    for (const Placement& p : placeModules(&rows))
        if (p.id == id) return true;
    return false;
}

void ControlCenter::beginEdit() {
    if (editing_) return;
    const auto& mo = env_.cfg->motion().controlCenter;
    closeDetail();
    detailShown_ = Id::None;
    detailT_.snap(0);
    // Нынешняя раскладка — с явными местами: перестановка одного модуля не сдвигает остальные
    editSlots_ = explicitSlots();
    editing_ = true;
    editT_.setTarget(1.0, mo.edit);
    slotsWait_ = std::max(0.001, mo.editSlotsDelay);
    slotCells_.clear();
    if (hover_ >= 0) setHover(-1, POINT{});
    for (Module& m : modules_) m.hover.snap(0);
    pressed_ = -1;
    dragging_ = false;
    buildLayout();
    updateHitRegion();
    invalidate();
}

void ControlCenter::endEdit() {
    if (!editing_) return;
    const auto& mo = env_.cfg->motion().controlCenter;
    editing_ = false;
    editT_.setTarget(0.0, mo.edit);
    slotsT_.setTarget(0.0, mo.editSlots);
    slotsWait_ = 0;
    editSlots_.reset();
    previewSlots_.reset();
    dragBase_.clear();
    previewHidden_ = Id::None;
    slotCells_.clear();
    moveId_ = Id::None;
    moveLifted_ = false;
    landing_ = Id::None;
    lift_.snap(0);
    dropT_.snap(0);
    dropTarget_ = Cell{};
    galleryDrag_ = Id::None;
    dying_.clear();
    for (Module& m : modules_) {
        m.dx.snap(0);
        m.dy.snap(0);
    }
    resize();
}

int ControlCenter::moduleIndex(Id id) const {
    if (id == Id::None) return -1;
    for (size_t i = 0; i < modules_.size(); ++i)
        if (modules_[i].id == id) return (int)i;
    return -1;
}

bool ControlCenter::cellsFree(int col, int row, int w, int h, Id ignore) const {
    const auto& c = env_.cfg->theme().controlCenter;
    if (col < 0 || row < 0 || col + w > c.columns) return false;
    for (const Module& m : modules_) {
        if (m.id == ignore || m.id == Id::Edit) continue;
        if (col < m.col + m.w && m.col < col + w && row < m.row + m.h && m.row < row + h) return false;
    }
    return true;
}

ControlCenter::Cell ControlCenter::dropCell(float x, float y, int w, int h) const {
    const auto& c = env_.cfg->theme().controlCenter;
    const float pitch = pt(c.cell + c.gap);
    const int rows = std::max(gridRows(), editRowsShown_);
    Cell cell;
    cell.col = std::clamp((int)std::round(x / pitch), 0, std::max(0, c.columns - w));
    cell.row = std::clamp((int)std::round(y / pitch), 0, std::max(0, rows - h));
    cell.valid = true;
    return cell;
}

void ControlCenter::previewDrop(Id id, ControlSize size, Cell target) {
    if (!target.valid) {
        // Мимо Пункта управления — соседи возвращаются на свои места
        dropTarget_ = Cell{};
        if (!previewSlots_) return;
        previewSlots_.reset();
        resize();
        return;
    }
    if (previewSlots_ && dropTarget_.valid && dropTarget_.col == target.col && dropTarget_.row == target.row) return; // то же место
    dropTarget_ = target;
    previewSlots_ = layoutWith(dragBase_, id, size, target.col, target.row);
    resize(); // соседи едут на новые места; сетка растёт, если кого-то вытеснили ниже последнего ряда
}

void ControlCenter::commitLayout() {
    if (!editSlots_) return;
    int rows = 0;
    placeModules(&rows);
    if (editRowsShown_ > 0) editRowsShown_ = std::max(rows + 1, env_.cfg->theme().controlCenter.editRows);
    resize();
    if (onModulesChanged) onModulesChanged(*editSlots_);
}

ControlCenter::SlotCell* ControlCenter::slotCell(int col, int row) {
    const int cols = std::max(1, env_.cfg->theme().controlCenter.columns);
    if (col < 0 || row < 0 || col >= cols) return nullptr;
    const size_t i = (size_t)row * cols + col;
    if (i >= slotCells_.size()) slotCells_.resize(i + 1);
    return &slotCells_[i];
}

const ControlCenter::SlotCell* ControlCenter::slotCell(int col, int row) const {
    const int cols = std::max(1, env_.cfg->theme().controlCenter.columns);
    if (col < 0 || row < 0 || col >= cols) return nullptr;
    const size_t i = (size_t)row * cols + col;
    return i < slotCells_.size() ? &slotCells_[i] : nullptr;
}

void ControlCenter::holdSlots(int col, int row, int w, int h) {
    const double hold = env_.cfg->motion().controlCenter.slotsReappear;
    for (int y = row; y < row + h; ++y)
        for (int x = col; x < col + w; ++x)
            if (SlotCell* sc = slotCell(x, y)) {
                sc->hold = hold;
                sc->a.setEpsilon(0.002);
                sc->a.snap(hold > 0 ? 0.0 : 1.0);
            }
}

void ControlCenter::removeModule(int idx) {
    if (idx < 0 || idx >= (int)modules_.size() || modules_[idx].id == Id::Edit || !editSlots_) return;
    Module dead = modules_[idx];
    dead.gone.snap(0);
    dead.gone.setEpsilon(0.002);
    dead.gone.setTarget(1.0, env_.cfg->motion().controlCenter.remove);
    dying_.push_back(dead);
    // [M] rec16: ячейки модуля стоят пустыми ~1 с, потом в них проявляются круги
    holdSlots(dead.col, dead.row, dead.w, dead.h);
    const ControlInfo* info = controlInfo(dead.id);
    std::erase_if(*editSlots_, [&](const ModuleSlot& s) { return info && s.id == info->key; });
    if (hover_ == idx) hover_ = -1;
    commitLayout();
}

void ControlCenter::removeControl(Id id) {
    const int idx = moduleIndex(id);
    if (idx < 0 || id == Id::Edit) return;
    if (editing_) {
        removeModule(idx);
        return;
    }
    // Без режима правки: модуль тает на месте, остальные стоят (на его месте остаётся пусто, как в Tahoe)
    Module dead = modules_[idx];
    dead.gone.snap(0);
    dead.gone.setEpsilon(0.002);
    dead.gone.setTarget(1.0, env_.cfg->motion().controlCenter.remove);
    dying_.push_back(dead);
    std::vector<ModuleSlot> slots = explicitSlots();
    const ControlInfo* info = controlInfo(id);
    std::erase_if(slots, [&](const ModuleSlot& s) { return info && s.id == info->key; });
    animateLayout_ = true;
    if (onModulesChanged) onModulesChanged(std::move(slots)); // → user.json → layoutChanged() → раскладка
    invalidate();
}

ControlSize ControlCenter::sizeOf(Id id) const {
    for (const Placement& p : placeModules(nullptr))
        if (p.id == id) return p.size;
    const ControlInfo* info = controlInfo(id);
    return info ? info->size : ControlSize::Small;
}

void ControlCenter::setModuleSize(Id id, ControlSize size) {
    const ControlInfo* info = controlInfo(id);
    if (!info || !sizeAllowed(*info, size)) return;
    const std::vector<Placement> base = placeSlots(explicitSlots(), nullptr);
    const auto it = std::find_if(base.begin(), base.end(), [&](const Placement& p) { return p.id == id; });
    if (it == base.end() || it->size == size) return;
    // [M] rec16: модуль растёт вправо и вниз от своего левого верхнего угла (у правого края — влево, чтобы влезть);
    // модули, которые он накрыл, съезжают вниз
    std::vector<ModuleSlot> slots = layoutWith(base, id, size, it->col, it->row);
    animateLayout_ = true;
    if (editSlots_) {
        editSlots_ = std::move(slots);
        commitLayout();
    } else if (onModulesChanged) {
        onModulesChanged(std::move(slots)); // → user.json → layoutChanged() → раскладка с анимацией
    }
}

int ControlCenter::badgeAt(POINT p) const {
    if (editT_.value() < 0.5) return -1;
    for (size_t i = 0; i < modules_.size(); ++i) {
        if (modules_[i].id == Id::Edit) continue;
        RectF b = badgeRect(modules_[i]);
        // Попасть легче, чем видно: +4 pt со всех сторон
        const float e = pt(4);
        if (RectF{b.x - e, b.y - e, b.w + e * 2, b.h + e * 2}.contains((float)p.x, (float)p.y)) return (int)i;
    }
    return -1;
}

bool ControlCenter::addControl(Id id, ControlSize size) {
    const ControlInfo* info = controlInfo(id);
    if (!info || contains(id)) return false;
    if (!sizeAllowed(*info, size)) size = info->size;
    const auto& c = env_.cfg->theme().controlCenter;
    const int w = std::min(sizeCols(size), c.columns), h = sizeRows(size);
    if (!editSlots_) {
        // Не в режиме правки — в конец списка, место найдёт раскладка
        std::vector<ModuleSlot> slots = currentSlots();
        slots.push_back(ModuleSlot{info->key, sizeKey(size)});
        if (onModulesChanged) onModulesChanged(std::move(slots));
        return true;
    }
    // [M] rec14: «Добавить в Пункт управления» кладёт элемент в первое свободное место сетки
    for (int row = 0; row < 64; ++row)
        for (int col = 0; col + w <= c.columns; ++col)
            if (cellsFree(col, row, w, h, Id::None)) {
                editSlots_->push_back(ModuleSlot{info->key, sizeKey(size), col, row});
                commitLayout();
                return true;
            }
    return false;
}

bool ControlCenter::dragFromGallery(Id id, ControlSize size, POINT screen, bool drop) {
    const auto& mo = env_.cfg->motion().controlCenter;
    const auto& c = env_.cfg->theme().controlCenter;
    const RECT& cr = contentRect();
    const ControlInfo* info = controlInfo(id);
    if (!info || !editing_ || !editSlots_) return false;
    if (!sizeAllowed(*info, size)) size = info->size;
    const POINT p{screen.x - cr.left, screen.y - cr.top};
    const float margin = pt(c.gap);
    const bool over = p.x >= -margin && p.y >= -margin && p.x < width_ + margin && p.y < height_ + margin;
    if (!over) {
        cancelGalleryDrag();
        return false;
    }
    const int w = std::min(sizeCols(size), c.columns), h = sizeRows(size);
    if (galleryDrag_ != id) {
        // Элемент вошёл в Пункт управления: раскладка до него — основа предпросмотра. Если он уже здесь, его переносят
        cancelGalleryDrag();
        dragBase_ = placeSlots(*editSlots_, nullptr);
        galleryDrag_ = id;
        galleryDragSize_ = size;
        dropT_.setTarget(1.0, mo.press);
    }
    previewHidden_ = id; // на своём будущем месте он не рисуется — его рисует «призрак» под курсором
    // Курсор — в середине элемента (как держат элемент из галереи)
    const RectF box = cellRect(0, 0, w, h);
    previewDrop(id, size, dropCell((float)p.x - box.w / 2, (float)p.y - box.h / 2, w, h));
    invalidate();
    if (!drop || !previewSlots_) return true;
    // Отпустили — предпросмотр становится раскладкой; элемент «приземляется» из-под курсора
    editSlots_ = std::move(*previewSlots_);
    previewSlots_.reset();
    previewHidden_ = Id::None;
    galleryDrag_ = Id::None;
    dropTarget_ = Cell{};
    dropT_.setTarget(0.0, mo.press);
    commitLayout();
    if (const int i = moduleIndex(id); i >= 0) {
        Module& m = modules_[i];
        m.dx.snap(p.x - box.w / 2 - m.rect.x);
        m.dy.snap(p.y - box.h / 2 - m.rect.y);
        m.dx.setTarget(0, mo.move);
        m.dy.setTarget(0, mo.move);
        m.on.snap(controls_ && controls_->isOn(id) ? 1.0 : 0.0);
    }
    return true;
}

void ControlCenter::cancelGalleryDrag() {
    if (galleryDrag_ == Id::None) return;
    galleryDrag_ = Id::None;
    previewHidden_ = Id::None;
    dropT_.setTarget(0.0, env_.cfg->motion().controlCenter.press);
    dropTarget_ = Cell{};
    if (previewSlots_) {
        previewSlots_.reset();
        resize();
    }
    invalidate();
}

bool ControlCenter::testModuleCenter(Id id, float& xPt, float& yPt) const {
    for (const Module& m : modules_)
        if (m.id == id) {
            xPt = m.rect.cx() / scale();
            yPt = m.rect.cy() / scale();
            return true;
        }
    return false;
}

bool ControlCenter::testModuleCell(Id id, int& col, int& row, ControlSize* size) const {
    for (const Placement& p : placeModules(nullptr))
        if (p.id == id) {
            col = p.col;
            row = p.row;
            if (size) *size = p.size;
            return true;
        }
    return false;
}

void ControlCenter::testRightClick(Id id) {
    for (const Module& m : modules_)
        if (m.id == id) {
            testMode_ = true;
            onMouse(WM_RBUTTONDOWN, POINT{(LONG)std::round(m.rect.cx()), (LONG)std::round(m.rect.cy())});
            return;
        }
}

bool ControlCenter::testSlotVisible(int col, int row) const {
    if (!editing_ || slotsT_.value() < 0.5 || !cellsFree(col, row, 1, 1, Id::None)) return false;
    const SlotCell* sc = slotCell(col, row);
    return !sc || (sc->hold <= 0 && sc->a.value() > 0.5);
}

bool ControlCenter::testRemoveBadge(Id id) {
    for (size_t i = 0; i < modules_.size(); ++i)
        if (modules_[i].id == id) {
            const RectF b = badgeRect(modules_[i]);
            testMode_ = true;
            editT_.snap(1.0);
            onMouse(WM_LBUTTONDOWN, POINT{(LONG)std::round(b.cx()), (LONG)std::round(b.cy())});
            return true;
        }
    return false;
}

} // namespace tahoe
