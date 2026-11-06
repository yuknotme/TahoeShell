// «Остров»: плашка снимка «вживую» [≈ Kadr; дизайн пользователя 04.11] — раскладка, окошки, нажатия, стекло и отрисовка
// (ui/Island.h). Состояние разметки — от App (LiveState), нажатия — onLiveAction. Окошки выплёскиваются из своих кнопок
// движком перетекания (render/LiquidMorph.h): кнопка и окошко — одно стекло
#include "ui/Island.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "design/Design.h"
#include "render/Draw2D.h"

namespace tahoe {

const Color Island::kLivePalette[6] = {{1, 0.271f, 0.227f, 1},     {1, 0.624f, 0.039f, 1}, {1, 0.839f, 0.039f, 1},
                                       {0.188f, 0.82f, 0.345f, 1}, {0.039f, 0.518f, 1, 1}, {1, 1, 1, 1}};

namespace {

// Как в IslandDraw.cpp: плавная ступенька, белый и цвет с прозрачностью
float smooth(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}
D2D1_COLOR_F white(float a) { return D2D1::ColorF(1, 1, 1, a); }
D2D1_COLOR_F withAlpha(const Color& c, float a) { return D2D1::ColorF(c.r, c.g, c.b, c.a * a); }

using Tool = MarkupDoc::Tool;
constexpr UINT_PTR kTimerLiveToast = 15; // сообщение под плашкой: пора гаснуть (свой таймер — подсказка его не перебивает)
constexpr UINT_PTR kTimerLiveTip = 14; // подсказка у кнопки: курсор задержался (onTimer → кадр)
constexpr int kBlurTool = 100;         // значение LiveAction::Tool для размытия: kBlurTool + вид

bool isShape(int t) { return t == (int)Tool::Line || t == (int)Tool::Rect || t == (int)Tool::Oval; }
bool isMore(int t) { return t == (int)Tool::Eraser || t == (int)Tool::Loupe || t == (int)Tool::Highlighter || t == (int)Tool::Hide; }

const char* shapeSymbol(int t) { return t == (int)Tool::Line ? "line.diagonal" : t == (int)Tool::Oval ? "circle" : "rectangle"; }
const char* blurSymbol(int k) { return k == 1 ? "circle.dashed" : k == 2 ? "paintbrush.pointed" : k == 3 ? "rectangle.dashed" : "checkerboard.rectangle"; }
const char* moreSymbol(int t) {
    return t == (int)Tool::Eraser ? "eraser" : t == (int)Tool::Loupe ? "plus.magnifyingglass" : t == (int)Tool::Highlighter ? "highlighter" : "rectangle.inset.filled";
}

} // namespace

// ───────────────────────── состояние ─────────────────────────

void Island::captureLive(const LiveState& s) {
    capture_ = {};
    capture_.on = true;
    capture_.live = true;
    for (PopSlot& p : pop_) {
        p.kind = LivePopKind::None;
        p.p.snap(0);
        p.puff.snap(0);
        p.open = false;
    }
    lensSnap_ = true;
    segKind_ = LivePopKind::None;
    for (auto& h : liveHover_) h.snap(0);
    for (auto& h : popHover_) h.snap(0);
    liveTip_.snap(0);
    liveHot_ = liveTipId_ = liveTipMuted_ = 0;
    liveLogged_ = false;
    expanded_ = false;
    captureLiveState(s);
    apply();
    keepOnTop("capture");
}

void Island::captureLiveState(const LiveState& s) {
    live_ = s;
    // Кнопки с вариантами помнят последний: фигура, вид размытия, инструмент «⋯»
    if (isShape(s.tool)) liveShape_ = s.tool;
    if (s.tool == (int)Tool::Blur) liveBlur_ = s.blurKind;
    if (isMore(s.tool)) liveMore_ = s.tool;
    invalidate();
}

void Island::captureBackdrop(const uint8_t* bgra, UINT w, UINT h, const RECT& monitor) {
    frozenTex_.Reset();
    popBgFrom_ = nullptr; // новый экран может лечь по тому же адресу — готовый фон не годен
    if (!bgra || !w || !h) return;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc = {1, 0};
    d.Usage = D3D11_USAGE_IMMUTABLE;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{bgra, w * 4, 0};
    if (FAILED(env_.dev->d3d->CreateTexture2D(&d, &init, &frozenTex_))) {
        TLOG("island: frozen backdrop failed");
        frozenTex_.Reset();
        return;
    }
    frozenRect_ = monitor;
}

void Island::captureLiveRecents(const std::vector<LiveThumb>& thumbs) {
    liveThumbs_.clear();
    liveCaptions_.clear();
    for (const LiveThumb& t : thumbs) {
        liveThumbs_.push_back(t.pbgra.empty() ? nullptr : bitmap(t.pbgra, t.w, t.h));
        liveCaptions_.push_back(t.caption);
    }
    invalidate();
}

bool Island::livePopoverOpen() const { return capture_.live && pop_[0].kind != LivePopKind::None && livePopOpening(pop_[0]); }

bool Island::closeLivePopover() {
    if (!livePopoverOpen()) return false;
    // Назад тем же путём — своей пружиной к точке внутри кнопки: трогается сразу, окошко сжимается так же неспешно, как
    // раскрывалось, капля втягивается с разгоном (обратный ход пружины раскрытия сначала ~100 мс стоял, пружина к самой
    // кнопке сжимала окошко за 2 кадра и долго «глотала» каплю)
    const auto& mo = env_.cfg->motion().island;
    pop_[0].open = false;
    // Уменьшение движения: без проскока за кнопку — без её подпрыгивания
    pop_[0].p.setTarget(reducedMotion() ? 0.0 : -mo.livePopOutThrough, spring(mo.livePopOut));
    pop_[0].puff.setTarget(0, spring(mo.livePopPuff));
    updateHit();
    invalidate();
    return true;
}

void Island::openLivePop(LivePopKind kind, int anchor) {
    PopSlot& cur = pop_[0];
    // То же окошко ещё раз — закрыть
    if (cur.kind == kind && cur.anchor == anchor && livePopOpening(cur)) {
        closeLivePopover();
        return;
    }
    const auto& mo = env_.cfg->motion().island;
    // Своё же окошко, ещё втягивается (или кнопка ещё пружинит), — вперёд из того же места (тем же путём), а не заново
    bool back = cur.kind == kind && cur.anchor == anchor;
    // Его же только что сменили другим (А → Б → А, вторая ячейка ещё втягивается) — меняются ячейками: А продолжает со своего
    // места и скорости, Б втягивается [аудит 05.11: А начиналось с нуля, Б исчезало за кадр]
    if (!back && pop_[1].kind == kind && pop_[1].anchor == anchor) {
        std::swap(pop_[0], pop_[1]);
        back = true;
        if (pop_[1].kind != LivePopKind::None && pop_[1].p.value() > 0) {
            pop_[1].open = false;
            pop_[1].p.setTarget(-mo.livePopOutThrough, spring(mo.livePopSwap));
            pop_[1].puff.setTarget(0, spring(mo.livePopPuff));
        }
    }
    // Открыто другое — оно втягивается в свою кнопку (вторая ячейка) быстрее обычного: два стекла рядом не наползают
    // друг на друга [своя запись 05.11]; новое выплёскивается из своей. Тем же ходом, что закрытие, — к точке внутри кнопки и
    // пружиной покоя (к самой кнопке капля долго «глотается»)
    if (!back && cur.kind != LivePopKind::None && cur.p.value() > 0) {
        pop_[1] = cur;
        pop_[1].open = false;
        pop_[1].p.setTarget(-mo.livePopOutThrough, spring(mo.livePopSwap));
        pop_[1].puff.setTarget(0, spring(mo.livePopPuff));
    }
    cur.kind = kind;
    cur.anchor = anchor;
    if (!back) {
        cur.p.snap(0);
        // Уменьшение движения: кнопка не «вспухает», окошко проявляется на месте (livePopNow)
        cur.puff.snap(reducedMotion() ? 0 : 1);
    }
    cur.open = true;
    cur.p.setTarget(1, spring(mo.livePopIn));
    cur.puff.setTarget(reducedMotion() ? 0 : 1, spring(mo.livePopPuff));
    for (auto& h : popHover_) h.snap(0);
    updateHit();
    invalidate();
}

void Island::toggleLivePopover(int kind) {
    static const std::pair<LivePopKind, int> map[] = {{LivePopKind::None, 0},           {LivePopKind::Style, kLiveWell}, {LivePopKind::Shapes, kLiveShapes},
                                                      {LivePopKind::Blur, kLiveBlur},   {LivePopKind::More, kLiveMore},  {LivePopKind::Censor, kLiveCensor},
                                                      {LivePopKind::Record, kLiveRecord}, {LivePopKind::Recents, kLiveRecents}};
    if (kind > 0 && kind < (int)std::size(map) && capture_.live) openLivePop(map[kind].first, map[kind].second);
}

void Island::liveToast(const std::wstring& text) {
    // Сообщение — под плашкой, на liveToastHold (долгое дело «…» — пока не придёт следующее, не дольше liveToastBusy)
    if (!capture_.live || text.empty()) return;
    liveToastText_ = text;
    const auto& mo = env_.cfg->motion().island;
    const bool busy = text.back() == L'\u2026';
    const UINT ms = (UINT)std::max(1.0, (busy ? mo.liveToastBusy : mo.liveToastHold) * 1000);
    liveToastUntil_ = GetTickCount64() + ms;
    SetTimer(inputWindow(), kTimerLiveToast, ms + 10, nullptr);
    invalidate();
}

bool Island::livePopShown(int slot) const {
    // Влилось (ход меньше 0) — кнопка ещё пружинит, её рисует окошко
    return capture_.on && capture_.live && view_ == View::Capture && !layers_.empty() && pop_[slot].kind != LivePopKind::None &&
           (livePopP(pop_[slot]) > 0.004 || pop_[slot].p.value() < 0);
}

bool Island::liveTick(double dt) {
    if (!capture_.live) return false;
    const auto& mo = env_.cfg->motion().island;
    bool anim = false;
    for (PopSlot& s : pop_) {
        if (s.kind == LivePopKind::None || livePopFrozen_) continue;
        anim |= s.p.step(dt);
        anim |= s.puff.step(dt);
        if (s.open) continue;
        // Капля влилась — кнопка пружинит к покою (проскакивает за 0 — чуть больше — и обратно)
        if (s.p.target() < 0 && s.p.value() <= 0) s.p.setTarget(0, spring(mo.livePopSettle));
        if (s.p.resting() || (s.p.target() >= 0 && s.p.value() > 0 && s.p.value() < 0.002)) {
            s.p.snap(0);
            s.kind = LivePopKind::None; // втянулось — окошка нет
            updateHit();
        }
    }
    // Выбранное переезжает [≈ сегменты Tahoe]: линза инструмента, «таблетка» сегментов окошка, кольцо цвета. Первый кадр
    // плашки и только что открытое окошко — сразу на месте
    if (view_ == View::Capture && !layers_.empty() && layers_.back().view == View::Capture) {
        const LiveBar bar = liveBar(designRect(layers_.back()));
        for (const LiveItem& it : bar.items) {
            if (it.kind != LiveKind::Tool || !it.selected || it.id < kLiveSelect || it.id > kLiveMore) continue;
            if (lensSnap_) {
                lensX_.snap(it.r.x);
                lensW_.snap(it.r.w);
                lensSnap_ = false;
            } else if (lensX_.target() != it.r.x || lensW_.target() != it.r.w) {
                lensX_.setTarget(it.r.x, spring(mo.liveSelect));
                lensW_.setTarget(it.r.w, spring(mo.liveSelect));
            }
        }
        anim |= lensX_.step(dt);
        anim |= lensW_.step(dt);
        if (pop_[0].kind != LivePopKind::None) {
            const bool fresh = segKind_ != pop_[0].kind;
            segKind_ = pop_[0].kind;
            const LivePop lp = livePopLayout(bar, pop_[0].kind, pop_[0].anchor);
            for (const PopItem& it : lp.items) {
                const int k = it.action == LiveAction::Width ? 0 : it.action == LiveAction::TextStyle ? 1 : it.action == LiveAction::BlurStrength ? 2 : -1;
                if (it.kind != PopKind::Segment || !it.selected || k < 0) continue;
                if (fresh) segX_[k].snap(it.r.x);
                else if (segX_[k].target() != it.r.x) segX_[k].setTarget(it.r.x, spring(mo.liveSelect));
            }
            for (int i = 0; i < 6; ++i) {
                const double want = live_.color == i ? 1.0 : 0.0;
                if (fresh) swatchSel_[i].snap(want);
                else if (swatchSel_[i].target() != want) swatchSel_[i].setTarget(want, spring(mo.liveSelect));
            }
        } else {
            segKind_ = LivePopKind::None;
        }
        for (auto& sx : segX_) anim |= sx.step(dt);
        for (auto& sw : swatchSel_) anim |= sw.step(dt);
    }
    // Наведение: кнопки плашки и пункты окошка
    const int hot = hot_.kind == Hit::Button ? hot_.index : 0;
    for (int i = 0; i < (int)liveHover_.size(); ++i) {
        const double want = hot == i ? 1.0 : 0.0;
        if (liveHover_[i].target() != want) liveHover_[i].setTarget(want, spring(mo.hover));
        anim |= liveHover_[i].step(dt);
    }
    for (int i = 0; i < (int)popHover_.size(); ++i) {
        const double want = hot == kLivePopBase + i ? 1.0 : 0.0;
        if (popHover_[i].target() != want) popHover_[i].setTarget(want, spring(mo.hover));
        anim |= popHover_[i].step(dt);
    }
    // Подсказка [≈ Kadr]: курсор на кнопке liveTipDelay — название и клавиша; окошко открыто — нет
    const int barHot = hot > 0 && hot < kLiveIds ? hot : 0;
    if (liveTip_.value() > 0.5) liveTipSeenAt_ = GetTickCount64();
    if (barHot != liveHot_) {
        liveHot_ = barHot;
        liveHotSince_ = GetTickCount64();
        // «Прогрев» [≈ подсказки macOS]: подсказка только что была видна — у соседней кнопки сразу, без ожидания
        if (barHot && GetTickCount64() - liveTipSeenAt_ < (ULONGLONG)(mo.liveTipWarm * 1000))
            liveHotSince_ -= (ULONGLONG)(mo.liveTipDelay * 1000);
        if (barHot != liveTipMuted_) liveTipMuted_ = 0;
        if (barHot) SetTimer(inputWindow(), kTimerLiveTip, (UINT)std::max(1.0, mo.liveTipDelay * 1000) + 10, nullptr);
    }
    const bool due = liveHot_ && liveHot_ != liveTipMuted_ && !livePopShown(0) && GetTickCount64() - liveHotSince_ >= (ULONGLONG)(mo.liveTipDelay * 1000);
    if (due && liveTipId_ != liveHot_) {
        // Прогретая — переезжает к новой кнопке видимой (капсула меняет место и надпись), а не гаснет и проявляется снова
        if (liveTip_.value() < 0.5) liveTip_.snap(0);
        liveTipId_ = liveHot_;
    }
    // Сообщение — вместо подсказки
    const bool toast = GetTickCount64() < liveToastUntil_;
    if (liveToastK_.target() != (toast ? 1.0 : 0.0)) liveToastK_.setTarget(toast ? 1 : 0, spring(mo.liveTip));
    anim |= liveToastK_.step(dt);
    const bool tipOn = due && liveToastK_.value() < 0.01;
    if (liveTip_.target() != (tipOn ? 1.0 : 0.0)) liveTip_.setTarget(tipOn ? 1 : 0, spring(mo.liveTip));
    anim |= liveTip_.step(dt);
    return anim;
}

void Island::backdropChanged() {
    // Под плашкой «вживую» стекло окошек видит замёрзший экран, а не рабочий стол: живые обои и видео под ним кадров не будят
    // [аудит 05.11]
    if (capture_.on && capture_.live && frozenTex_ && !placing_) return;
    invalidate();
}

// ───────────────────────── раскладка ─────────────────────────

Island::LiveBar Island::liveBar(const RectF& r) const {
    LiveBarKey k;
    k.x = r.x;
    k.unit = px(1);
    k.tool = live_.tool;
    k.width = live_.width;
    k.censor = live_.censor;
    k.shape = liveShape_;
    k.blur = liveBlur_;
    k.translated = live_.translated;
    k.canUndo = live_.canUndo;
    k.canRedo = live_.canRedo;
    k.color[0] = live_.colorValue.r, k.color[1] = live_.colorValue.g, k.color[2] = live_.colorValue.b, k.color[3] = live_.colorValue.a;
    k.thumbs = liveThumbs_.size();
    k.gen = layoutGen_;
    k.langGen = lang::generation();
    // Две ячейки: раскладка от нуля (размер окна, contentW) и на месте
    const int i = r.x == 0 ? 0 : 1;
    if (!liveBarHave_[i] || !(liveBarKey_[i] == k)) {
        liveBarMemo_[i] = liveBarBuild(r);
        liveBarKey_[i] = k;
        liveBarHave_[i] = true;
    }
    return liveBarMemo_[i];
}

Island::LiveBar Island::liveBarBuild(const RectF& r) const {
    // Один ряд — пилюля острова [пользователь 05.11: два ряда капсул в капсулах «громоздко»; ≈ панель снимка экрана macOS и
    // разметка iOS]: «×» | инструменты, цвет | отмена, повтор | цензура, запись, закрепить, текст, перевод | недавние,
    // «Сохранить», главное «Копировать». Подложек у групп нет — группы разделяют только промежуток и тонкая черта; стекло —
    // только у выбранного и наведённого и у «Копировать» (один акцент на поверхность)
    const auto& t = env_.cfg->theme().island;
    LiveBar bar;
    const float pad = px(t.liveBarPad), row = px(t.liveBarRow), sp = px(t.liveBarSpace);
    const float tool = px(t.liveBarTool), step = tool + px(t.liveBarButtonGap);
    auto tw = [&](const std::wstring& s) { return std::ceil(textWidth(s, t.liveBarText, DWRITE_FONT_WEIGHT_SEMI_BOLD, false)) + px(2); };
    const int tl = live_.tool;
    struct Slot {
        int id;
        const char* symbol;
        bool selected, variants;
    };
    const Slot slots[] = {
        {kLiveSelect, "cursorarrow", tl == (int)Tool::Select, false},
        {kLiveArrow, "arrow.up.right", tl == (int)Tool::Arrow, false},
        {kLiveShapes, shapeSymbol(liveShape_), isShape(tl), true},
        {kLivePen, "pencil", tl == (int)Tool::Pen, false},
        {kLiveText, "textformat", tl == (int)Tool::Text, false},
        {kLiveStep, "1.circle", tl == (int)Tool::Step, false},
        {kLiveBlur, blurSymbol(liveBlur_), tl == (int)Tool::Blur, true},
        {kLiveMore, isMore(tl) ? moreSymbol(tl) : "ellipsis", isMore(tl), false},
    };
    // У кнопок с вариантами (фигуры, размытие, «Сохранить») — шеврон рядом со значком, кнопка шире [≈ кнопки-меню macOS]
    const float chev = px(10);
    const float y = pad + (row - tool) * 0.5f;
    float x = r.x + pad;
    auto add = [&](LiveKind k, RectF rc, int id = 0, const char* sym = nullptr) -> LiveItem& {
        LiveItem it;
        it.kind = k;
        it.r = rc;
        it.id = id;
        it.symbol = sym;
        bar.items.push_back(it);
        return bar.items.back();
    };
    auto button = [&](LiveKind k, int id, const char* sym, float w = 0) -> LiveItem& {
        LiveItem& it = add(k, RectF{x, y, w > 0 ? w : tool, tool}, id, sym);
        x += it.r.w + (step - tool);
        return it;
    };
    // Граница групп: промежуток, черта, промежуток
    auto divider = [&]() {
        x += sp - (step - tool);
        add(LiveKind::Divider, RectF{x, pad + (row - px(16)) * 0.5f, px(1), px(16)});
        x += px(1) + sp;
    };
    button(LiveKind::Icon, kLiveClose, "xmark");
    divider();
    // Разметка
    for (const Slot& s : slots) {
        LiveItem& it = button(LiveKind::Tool, s.id, s.symbol, tool + (s.variants ? chev : 0.0f));
        it.selected = s.selected;
        it.variants = s.variants;
    }
    LiveItem& well = button(LiveKind::Well, kLiveWell, nullptr);
    well.color = live_.colorValue;
    const auto& m = env_.cfg->theme().markup;
    const float widths[3] = {m.width1, m.width2, m.width3};
    well.value = widths[std::clamp(live_.width, 0, 2)];
    divider();
    LiveItem& undo = button(LiveKind::Icon, kLiveUndo, "arrow.uturn.backward");
    undo.dim = !live_.canUndo;
    LiveItem& redo = button(LiveKind::Icon, kLiveRedo, "arrow.uturn.forward");
    redo.dim = !live_.canRedo;
    divider();
    // Действия над снимком
    LiveItem& censor = button(LiveKind::Tool, kLiveCensor, "shield.lefthalf.filled");
    censor.active = live_.censor > 0;
    button(LiveKind::Tool, kLiveRecord, "record");
    button(LiveKind::Tool, kLivePin, "pin");
    button(LiveKind::Tool, kLiveOcr, "text.viewfinder");
    LiveItem& trn = button(LiveKind::Tool, kLiveTranslate, "character.bubble");
    trn.active = live_.translated;
    divider();
    // Результат
    const std::wstring count = liveThumbs_.empty() ? std::wstring() : std::to_wstring(liveThumbs_.size());
    // Недавние — стопка миниатюр с числом-бейджем в углу [≈ бейджи значков Apple], шириной в кнопку и место под бейдж
    LiveItem& rec = button(LiveKind::Recents, kLiveRecents, nullptr, tool + px(4));
    rec.label = count;
    LiveItem& sv = button(LiveKind::Tool, kLiveSave, "square.and.arrow.down", tool + px(t.liveBarSaveChevron));
    sv.variants = true;
    const std::wstring copy = lang::tr(L"Копировать");
    x += sp - (step - tool);
    LiveItem& cp = button(LiveKind::Label, kLiveCopy, nullptr, px(12) + tw(copy) + px(12));
    cp.label = copy;
    cp.primary = true;
    x -= step - tool;
    bar.width = std::max(px(t.liveBarWidth), x + pad - r.x);
    bar.height = 2 * pad + row;
    return bar;
}

const Island::LiveItem* Island::liveItem(const LiveBar& bar, int id) const {
    for (const LiveItem& it : bar.items)
        if (it.id == id) return &it;
    return nullptr;
}

Island::LivePop Island::livePopLayout(const LiveBar& bar, LivePopKind kind, int anchor) const {
    const auto& t = env_.cfg->theme().island;
    LivePop pop;
    pop.kind = kind;
    const LiveItem* a = liveItem(bar, anchor);
    if (!a || kind == LivePopKind::None) return pop;
    pop.anchor = a->r;
    const int tl = live_.tool;
    const float pad = px(t.livePopPad);
    std::vector<PopItem>& items = pop.items;
    float w = 0, h = 0;
    // Окошко — под кнопкой, по её середине, в пределах плашки [окошки-меню: поле livePopMenuPad, строка livePopRow]
    auto place = [&](float width) {
        w = width;
        // Прямо под кнопкой, по центру [пользователь 05.11: «должны быть прямо под ней по центру»] — и у крайней кнопки (окно
        // острова с запасом livePopOverhang по бокам)
        pop.rect = RectF{a->r.cx() - w * 0.5f, a->r.bottom() + px(t.livePopOffset), w, 0};
    };
    auto segments = [&](float y, int n, LiveAction act, int sel, auto&& fill) {
        // Дорожка с сегментами (толщина, оформление текста, сила размытия): высота livePopSegment, поле 2
        const float inner = w - 2 * pad, segH = px(t.livePopSegment);
        PopItem track;
        track.kind = PopKind::Track;
        track.r = RectF{pop.rect.x + pad, y, inner, segH + px(4)};
        items.push_back(track);
        const float seg = (inner - px(4) - (n - 1) * px(2)) / n;
        for (int i = 0; i < n; ++i) {
            PopItem g;
            g.kind = PopKind::Segment;
            g.r = RectF{track.r.x + px(2) + i * (seg + px(2)), y + px(2), seg, segH};
            g.action = act;
            g.value = i;
            g.selected = i == sel;
            fill(g, i);
            items.push_back(g);
        }
        return track.r.bottom();
    };
    auto menu = [&](float y, const char* sym, const std::wstring& label, const std::wstring& key, LiveAction act, int value, bool sel) {
        PopItem it;
        it.kind = PopKind::Item;
        it.r = RectF{pop.rect.x + px(t.livePopMenuPad), y, w - 2 * px(t.livePopMenuPad), px(t.livePopRow)};
        it.symbol = sym;
        it.label = label;
        it.key = key;
        it.action = act;
        it.value = value;
        it.selected = sel;
        items.push_back(it);
        return it.r.bottom();
    };
    auto header = [&](float y, const std::wstring& label, const std::wstring& sub = {}) {
        PopItem it;
        it.kind = PopKind::Header;
        it.r = RectF{pop.rect.x + px(t.livePopMenuPad) + px(10), y, w - 2 * px(t.livePopMenuPad) - px(20), px(t.livePopHeader)};
        it.label = label;
        it.sub = sub;
        items.push_back(it);
        return it.r.bottom();
    };
    auto sep = [&](float y) {
        PopItem it;
        it.kind = PopKind::Sep;
        it.r = RectF{pop.rect.x + px(t.livePopMenuPad) + px(10), y + px(4), w - 2 * px(t.livePopMenuPad) - px(20), px(1)};
        items.push_back(it);
        return y + px(9);
    };
    const auto& mk = env_.cfg->theme().markup;
    switch (kind) {
    case LivePopKind::Style: {
        // [дизайн пользователя] цвета и толщина; у текста — ещё оформление (кегль — по толщине), у размытия — сила вместо цвета
        place(px(t.livePopWidth));
        float y = pop.rect.y + pad;
        const bool blur = tl == (int)Tool::Blur, text = tl == (int)Tool::Text;
        if (!blur && tl != (int)Tool::Loupe) {
            const float sw = px(t.liveBarSwatch), inner = w - 2 * pad, sg = (inner - 6 * sw) / 5;
            for (int i = 0; i < 6; ++i) {
                PopItem s;
                s.kind = PopKind::Swatch;
                s.r = RectF{pop.rect.x + pad + i * (sw + sg), y, sw, sw};
                s.color = kLivePalette[i];
                s.action = LiveAction::Color;
                s.value = i;
                s.selected = i == live_.color;
                items.push_back(s);
            }
            y += sw + px(t.livePopGap);
        }
        if (blur) {
            static const wchar_t* names[3] = {L"Слабое", L"Среднее", L"Сильное"};
            y = segments(y, 3, LiveAction::BlurStrength, live_.blurStrength, [&](PopItem& g, int i) { g.label = lang::tr(names[i]); }) + px(t.livePopGap);
        }
        const float widths[3] = {mk.width1, mk.width2, mk.width3};
        y = segments(y, 3, LiveAction::Width, live_.width, [&](PopItem& g, int i) {
                if (text) {
                    g.label = L"Aa";
                    g.metric = 10.5f + 2.5f * i; // кегль подписи — растёт, как кегль текста
                } else {
                    g.label = lang::trf(L"{0} pt", {std::to_wstring((int)widths[i])});
                    g.metric = widths[i];
                }
            });
        if (text) {
            static const char* syms[4] = {"textformat", "a.square.fill", "a.square", "text.bubble"};
            y += px(t.livePopGap);
            y = segments(y, 4, LiveAction::TextStyle, live_.textStyle, [&](PopItem& g, int i) { g.symbol = syms[i]; });
        }
        pop.rect.h = y + pad - pop.rect.y;
        // [концентрично] свотч 13 (дорожка 13) на поле 12 → 25, «непрерывный» угол ×1.25
        pop.radius = px(t.livePopRadius);
        break;
    }
    case LivePopKind::Shapes: {
        place(px(t.livePopMenuWidth));
        float y = pop.rect.y + px(t.livePopMenuPad);
        y = menu(y, "line.diagonal", lang::tr(L"Линия"), L"L", LiveAction::Tool, (int)Tool::Line, tl == (int)Tool::Line);
        y = menu(y, "rectangle", lang::tr(L"Рамка"), L"R", LiveAction::Tool, (int)Tool::Rect, tl == (int)Tool::Rect);
        y = menu(y, "circle", lang::tr(L"Овал"), L"O", LiveAction::Tool, (int)Tool::Oval, tl == (int)Tool::Oval);
        pop.rect.h = y + px(t.livePopMenuPad) - pop.rect.y;
        pop.radius = 1.25f * (px(t.livePopRow) * 0.5f + px(t.livePopMenuPad));
        break;
    }
    case LivePopKind::Blur: {
        place(px(t.livePopMenuWidth));
        float y = pop.rect.y + px(t.livePopMenuPad);
        const bool on = tl == (int)Tool::Blur;
        y = menu(y, "checkerboard.rectangle", lang::tr(L"Размыть область"), L"B", LiveAction::Tool, kBlurTool + 0, on && live_.blurKind == 0);
        y = menu(y, "circle.dashed", lang::tr(L"Размыть овал"), L"E", LiveAction::Tool, kBlurTool + 1, on && live_.blurKind == 1);
        y = menu(y, "paintbrush.pointed", lang::tr(L"Кисть размытия"), L"U", LiveAction::Tool, kBlurTool + 2, on && live_.blurKind == 2);
        y = menu(y, "rectangle.dashed", lang::tr(L"Размыть вокруг"), L"I", LiveAction::Tool, kBlurTool + 3, on && live_.blurKind == 3);
        pop.rect.h = y + px(t.livePopMenuPad) - pop.rect.y;
        pop.radius = 1.25f * (px(t.livePopRow) * 0.5f + px(t.livePopMenuPad));
        break;
    }
    case LivePopKind::More: {
        place(px(t.livePopMenuWidth));
        float y = pop.rect.y + px(t.livePopMenuPad);
        y = menu(y, "eraser", lang::tr(L"Ластик"), L"M", LiveAction::Tool, (int)Tool::Eraser, tl == (int)Tool::Eraser);
        y = menu(y, "plus.magnifyingglass", lang::tr(L"Лупа"), L"G", LiveAction::Tool, (int)Tool::Loupe, tl == (int)Tool::Loupe);
        y = menu(y, "highlighter", lang::tr(L"Маркер"), L"H", LiveAction::Tool, (int)Tool::Highlighter, tl == (int)Tool::Highlighter);
        y = menu(y, "rectangle.inset.filled", lang::tr(L"Закрасить"), L"X", LiveAction::Tool, (int)Tool::Hide, tl == (int)Tool::Hide);
        y = sep(y);
        y = header(y, lang::tr(L"Сохранять в"));
        y = menu(y, "photo.on.rectangle", lang::tr(L"Снимки экрана"), {}, LiveAction::SaveTo, 0, live_.saveTo == 0);
        y = menu(y, "desktopcomputer", lang::tr(L"Рабочий стол"), {}, LiveAction::SaveTo, 1, live_.saveTo == 1);
        y = menu(y, "doc", lang::tr(L"Документы"), {}, LiveAction::SaveTo, 2, live_.saveTo == 2);
        y = sep(y);
        PopItem lp;
        lp.kind = PopKind::Toggle;
        lp.r = RectF{pop.rect.x + px(t.livePopMenuPad), y, w - 2 * px(t.livePopMenuPad), px(t.livePopRow)};
        lp.symbol = "eyedropper";
        lp.label = lang::tr(L"Лупа у курсора");
        lp.action = LiveAction::Loupe;
        lp.selected = live_.loupe;
        items.push_back(lp);
        y = lp.r.bottom();
        pop.rect.h = y + px(t.livePopMenuPad) - pop.rect.y;
        pop.radius = 1.25f * (px(t.livePopRow) * 0.5f + px(t.livePopMenuPad));
        break;
    }
    case LivePopKind::Censor: {
        // [≈ Kadr] уровни с подписью — что скрыто
        place(px(t.livePopCensorWidth));
        float y = pop.rect.y + px(t.livePopMenuPad);
        static const wchar_t* titles[4] = {L"Без цензуры", L"Лёгкая", L"Жёсткая", L"Полная"};
        static const wchar_t* subs[4] = {L"Снимок как есть", L"Контакты и коды", L"Плюс имена и адреса", L"Весь текст"};
        static const char* syms[4] = {"eye", "shield", "shield.lefthalf.filled", "shield.fill"};
        for (int i = 0; i < 4; ++i) {
            PopItem it;
            it.kind = PopKind::Item;
            it.r = RectF{pop.rect.x + px(t.livePopMenuPad), y, w - 2 * px(t.livePopMenuPad), px(t.livePopRowTall)};
            it.symbol = syms[i];
            it.label = lang::tr(titles[i]);
            it.sub = lang::tr(subs[i]);
            it.action = LiveAction::Censor;
            it.value = i;
            it.selected = i == live_.censor;
            items.push_back(it);
            y = it.r.bottom();
        }
        pop.rect.h = y + px(t.livePopMenuPad) - pop.rect.y;
        pop.radius = 1.25f * (px(12) + px(t.livePopMenuPad));
        break;
    }
    case LivePopKind::Record: {
        // [≈ Kadr «Запись области»] звук компьютера, микрофон, «Начать запись»
        place(px(t.livePopRecordWidth));
        float y = pop.rect.y + px(t.livePopMenuPad);
        y = header(y, lang::tr(L"Запись области"));
        auto toggle = [&](const char* sym, const std::wstring& label, LiveAction act, bool on) {
            PopItem it;
            it.kind = PopKind::Toggle;
            it.r = RectF{pop.rect.x + px(t.livePopMenuPad), y, w - 2 * px(t.livePopMenuPad), px(t.livePopRow)};
            it.symbol = sym;
            it.label = label;
            it.action = act;
            it.selected = on;
            items.push_back(it);
            y = it.r.bottom();
        };
        toggle("speaker.wave.2", lang::tr(L"Звук компьютера"), LiveAction::RecordAudio, live_.recordAudio);
        toggle("mic", lang::tr(L"Микрофон"), LiveAction::RecordMic, live_.recordMic);
        y += px(6);
        PopItem go;
        go.kind = PopKind::Button;
        go.r = RectF{pop.rect.x + px(t.livePopMenuPad) + px(4), y, w - 2 * px(t.livePopMenuPad) - px(8), px(t.livePopRow) + px(2)};
        go.symbol = "record.circle";
        go.label = lang::tr(L"Начать запись");
        go.action = LiveAction::Record;
        items.push_back(go);
        y = go.r.bottom();
        pop.rect.h = y + px(t.livePopMenuPad) + px(4) - pop.rect.y;
        pop.radius = 1.25f * (px(t.livePopRow) * 0.5f + px(t.livePopMenuPad));
        break;
    }
    case LivePopKind::Recents: {
        // [≈ Kadr «Недавние»] новые первыми, не больше 6; колонок — сколько снимков (до 3), окошко — по ним, а не пустое
        // поле справа [видео пользователя 05.11: два снимка в окошке на три]. Нажатие — снимок снова в буфер обмена
        const int n = (int)liveThumbs_.size(), shown = std::min(n, 6), cols = std::clamp(shown, 1, 3);
        const float tw = px(t.livePopThumbW), th = px(t.livePopThumbH), g = px(t.livePopThumbGap);
        const std::wstring title = lang::tr(L"Недавние"), count = n ? lang::plural(n, L"снимок", L"снимка", L"снимков", L"capture", L"captures")
                                                                   : std::wstring();
        const std::wstring none = lang::tr(L"Снимков пока нет");
        // Шапка — название слева, число справа: окошко не уже её (и подписи «нет снимков»)
        const float headW = std::ceil(textWidth(title, 12, DWRITE_FONT_WEIGHT_SEMI_BOLD, false) + textWidth(count, 12, DWRITE_FONT_WEIGHT_REGULAR, false)) +
                            px(24) + 2 * px(t.livePopMenuPad) + px(20);
        const float noneW = std::ceil(textWidth(none, 12, DWRITE_FONT_WEIGHT_REGULAR, false)) + 2 * pad + px(24);
        place(std::max({2 * pad + cols * tw + (cols - 1) * g, headW, n ? 0.0f : noneW}));
        float y = pop.rect.y + px(t.livePopMenuPad);
        y = header(y, title, count);
        y += px(2);
        const float gx = pop.rect.x + (w - cols * tw - (cols - 1) * g) * 0.5f;
        if (!n) {
            PopItem it;
            it.kind = PopKind::Header;
            it.r = RectF{pop.rect.x + pad, y, w - 2 * pad, px(t.livePopRow)};
            it.sub = none;
            items.push_back(it);
            y = it.r.bottom();
        }
        for (int i = 0; i < shown; ++i) {
            PopItem it;
            it.kind = PopKind::Thumb;
            it.r = RectF{gx + (i % cols) * (tw + g), y + (i / cols) * (th + g), tw, th};
            it.action = LiveAction::Recent;
            it.value = i;
            it.label = i < (int)liveCaptions_.size() ? liveCaptions_[i] : std::wstring();
            items.push_back(it);
        }
        if (n) y += ((shown + cols - 1) / cols) * (th + g) - g;
        pop.rect.h = y + pad - pop.rect.y;
        // [концентрично] миниатюра — угол 8 на поле pad, «непрерывный» угол ×1.25
        pop.radius = 1.25f * (px(8) + pad);
        break;
    }
    default: break;
    }
    return pop;
}

LiquidMorph Island::livePopNow(const LivePop& pop, const PopSlot& slot) const {
    // Окошко в миг p — общий движок перетекания (render/LiquidMorph.h): вытекает из-под своей кнопки и втягивается обратно
    const auto& t = env_.cfg->theme().island;
    LiquidMorphParams m;
    m.seed = t.livePopSeed;
    m.drop = t.livePopDrop;
    m.dropTall = t.livePopDropTall;
    m.dropGap = t.livePopDropGap;
    m.dropAt = t.livePopDropAt;
    m.neck = t.livePopNeck;
    m.neckReach = t.livePopNeckReach;
    m.gulp = t.livePopGulp;
    m.gulpTo = t.livePopGulpTo;
    m.contentFrom = t.livePopContentFrom;
    m.contentTo = t.livePopContentTo;
    m.bounce = t.livePopBounce;
    // Уменьшение движения [≈ Reduce Motion: движение — растворением]: окошко сразу своей формы, проявляется и тает
    if (reducedMotion()) {
        LiquidMorph full = LiquidMorph::at(pop.anchor, pop.rect, pop.radius, 1.0f, m, 0.0f);
        full.content = (float)std::clamp(slot.p.value(), 0.0, 1.0);
        return full;
    }
    return LiquidMorph::at(pop.anchor, pop.rect, pop.radius, (float)std::min(slot.p.value(), 1.0), m, (float)std::clamp(slot.puff.value(), 0.0, 1.0));
}

std::wstring Island::liveTip(int id) const {
    // [≈ Kadr] название и клавиша
    switch (id) {
    case kLiveSelect: return lang::tr(L"Выбор") + L"  V";
    case kLiveArrow: return lang::tr(L"Стрелка") + L"  A";
    case kLiveShapes: return lang::tr(L"Фигуры") + L"  L R O";
    case kLivePen: return lang::tr(L"Перо") + L"  P";
    case kLiveText: return lang::tr(L"Текст") + L"  T";
    case kLiveStep: return lang::tr(L"Нумерация") + L"  N";
    case kLiveBlur: return lang::tr(L"Размытие") + L"  B E U I";
    case kLiveMore: return lang::tr(L"Ещё инструменты");
    case kLiveWell: return lang::tr(L"Цвет и толщина") + L"  1–6  [ ]";
    case kLiveCensor: return lang::tr(L"Цензура");
    case kLiveUndo: return lang::trc(L"меню", L"Отменить") + L"  Ctrl+Z";
    case kLiveRedo: return lang::trc(L"меню", L"Повторить") + L"  Ctrl+Shift+Z";
    case kLiveClose: return lang::tr(L"Закрыть") + L"  Esc";
    case kLiveRecents: return lang::tr(L"Недавние") + L"  Ctrl+H";
    case kLiveRecord: return lang::tr(L"Записать область");
    case kLivePin: return lang::tr(L"Закрепить поверх окон") + L"  Ctrl+D";
    case kLiveOcr: return lang::tr(L"Скопировать текст") + L"  Ctrl+Shift+C";
    case kLiveTranslate: return lang::tr(L"Перевести") + L"  Ctrl+T";
    case kLiveSave: return lang::tr(L"Сохранить") + L"  Ctrl+S";
    case kLiveSaveAs: return lang::tr(L"Сохранить как…") + L"  Ctrl+Shift+S";
    case kLiveCopy: return lang::tr(L"Скопировать") + L"  Return";
    default: return {};
    }
}

// ───────────────────────── нажатия ─────────────────────────

Island::Hit Island::liveHit(const RectF& r, POINT p) const {
    const LiveBar bar = liveBar(r);
    const float x = (float)p.x, y = (float)p.y;
    // Открытое окошко — сверху: его пункты (пока выплёскивается — только целиком), мимо пунктов — оно само
    if (livePopShown(0) && livePopP(pop_[0]) > env_.cfg->theme().island.livePopClickable) {
        const LivePop pop = livePopLayout(bar, pop_[0].kind, pop_[0].anchor);
        for (int i = 0; i < (int)pop.items.size(); ++i)
            if (pop.items[i].hoverable() && pop.items[i].r.contains(x, y)) return Hit{Hit::Button, kLivePopBase + i};
        if (pop.rect.contains(x, y)) return Hit{Hit::Button, kLivePopBase + 999}; // фон окошка: нажатие его не закрывает
    }
    for (const LiveItem& it : bar.items) {
        if (it.id == 0 || !RectF{it.r.x - px(2), it.r.y - px(2), it.r.w + px(4), it.r.h + px(4)}.contains(x, y)) continue;
        // «Сохранить» — справа шеврон: «Сохранить как…» [≈ Kadr]
        if (it.id == kLiveSave && x > it.r.right() - px(env_.cfg->theme().island.liveBarSaveChevron) - px(2)) return Hit{Hit::Button, kLiveSaveAs};
        return Hit{Hit::Button, it.id};
    }
    return Hit{Hit::Body, 0};
}

void Island::liveClick(int id) {
    using A = LiveAction;
    auto act = [&](A a, int v = 0) {
        if (onLiveAction) onLiveAction(a, v);
    };
    if (id >= kLivePopBase) {
        if (!livePopShown(0)) return;
        const LiveBar bar = liveBar(designRect(layers_.back()));
        const LivePop pop = livePopLayout(bar, pop_[0].kind, pop_[0].anchor);
        const int i = id - kLivePopBase;
        if (i >= 0 && i < (int)pop.items.size()) livePopClick(pop.items[i]);
        return;
    }
    // Нажали — подсказка гаснет сразу (сквозь выплёскивающееся окошко она просвечивала) и не возвращается, пока курсор на
    // кнопке [видео пользователя 05.11]
    liveTipMuted_ = id;
    liveTip_.snap(0);
    const int tl = live_.tool;
    // Окошко открыто, нажали кнопку плашки — закрыть его (своя кнопка — тоже, это и есть «закрыть»)
    const bool popOpen = livePopoverOpen();
    switch (id) {
    case kLiveSelect: closeLivePopover(), act(A::Tool, (int)Tool::Select); break;
    case kLiveArrow: closeLivePopover(), act(A::Tool, (int)Tool::Arrow); break;
    case kLivePen: closeLivePopover(), act(A::Tool, (int)Tool::Pen); break;
    case kLiveText: closeLivePopover(), act(A::Tool, (int)Tool::Text); break;
    case kLiveStep: closeLivePopover(), act(A::Tool, (int)Tool::Step); break;
    case kLiveShapes:
        // Выбран — варианты; нет — последняя фигура [≈ кнопки-меню macOS]
        if (isShape(tl)) openLivePop(LivePopKind::Shapes, id);
        else closeLivePopover(), act(A::Tool, liveShape_);
        break;
    case kLiveBlur:
        if (tl == (int)Tool::Blur) openLivePop(LivePopKind::Blur, id);
        else closeLivePopover(), act(A::Tool, kBlurTool + liveBlur_);
        break;
    case kLiveMore: openLivePop(LivePopKind::More, id); break;
    case kLiveWell: openLivePop(LivePopKind::Style, id); break;
    case kLiveCensor: openLivePop(LivePopKind::Censor, id); break;
    case kLiveRecord: openLivePop(LivePopKind::Record, id); break;
    case kLiveRecents: openLivePop(LivePopKind::Recents, id); break;
    case kLiveUndo:
        if (live_.canUndo) act(A::Undo);
        break;
    case kLiveRedo:
        if (live_.canRedo) act(A::Redo);
        break;
    default: {
        if (popOpen) closeLivePopover();
        const A a = id == kLiveClose ? A::Close : id == kLivePin ? A::Pin : id == kLiveOcr ? A::Ocr : id == kLiveTranslate ? A::Translate
                    : id == kLiveSave ? A::Save : id == kLiveSaveAs ? A::SaveAs : A::Copy;
        act(a);
        break;
    }
    }
}

void Island::livePopClick(const PopItem& it) {
    using A = LiveAction;
    if (!onLiveAction) return;
    switch (it.kind) {
    case PopKind::Swatch:
    case PopKind::Segment:
    case PopKind::Toggle:
        // Окошко остаётся [≈ Kadr]: подобрать цвет, толщину, оформление, переключить
        onLiveAction(it.action, it.kind == PopKind::Toggle ? !it.selected : it.value);
        break;
    case PopKind::Item:
        // Инструмент — окошко уходит; уровень цензуры, папка — остаётся (видно, что выбрано)
        if (it.action == A::Tool) closeLivePopover();
        onLiveAction(it.action, it.value);
        break;
    case PopKind::Button:
    case PopKind::Thumb:
        closeLivePopover();
        onLiveAction(it.action, it.value);
        break;
    default: break;
    }
}

std::vector<RECT> Island::livePopHitRects() const {
    std::vector<RECT> out;
    if (!livePopShown(0) || !livePopOpening(pop_[0])) return out;
    const LiveBar bar = liveBar(designRect(layers_.back()));
    const LivePop pop = livePopLayout(bar, pop_[0].kind, pop_[0].anchor);
    const float gap = topGap();
    out.push_back(RECT{(LONG)std::floor(pop.rect.x), (LONG)std::floor(pop.rect.y + gap), (LONG)std::ceil(pop.rect.right()), (LONG)std::ceil(pop.rect.bottom() + gap)});
    return out;
}

// ───────────────────────── стекло ─────────────────────────

void Island::liveGlass(const RectF& r, float q, std::vector<GlassItem>& out) {
    // Выбранный инструмент — стеклянная линза, наведённое — та же линза бледнее (liveHoverGlass), «Копировать» — стекло
    // акцента; включённые «Цензура» и «Перевести» — линза. Кнопка открытого окошка — в его стекле (drawLivePopGlass)
    // [пользователь 04.11: «выбор просто синим, а у нас везде Liquid Glass»]
    const auto& t = env_.cfg->theme().island;
    const LiveBar bar = liveBar(r);
    auto add = [&](const RectF& rc, float alpha, float glow, Color tint, float press) {
        GlassItem g;
        const float rad = std::min(rc.w, rc.h) * 0.5f;
        g.r = rc;
        g.radius = rad;
        if (press > 0.001f) {
            const float grow = rc.h * env_.cfg->theme().island.buttonPressGrow * press * 0.5f;
            g.r = RectF{rc.x - grow, rc.y - grow, rc.w + 2 * grow, rc.h + 2 * grow};
            g.radius = rad + grow;
        }
        g.alpha = alpha;
        g.glow = glow;
        g.tint = tint;
        out.push_back(g);
    };
    int k = 0;
    for (const LiveItem& it : bar.items) {
        const float s = stage(q, 1 + std::min(k++ / 4, 6));
        if (!it.id) continue;
        const bool lens = it.selected && it.kind == LiveKind::Tool && it.id >= kLiveSelect && it.id <= kLiveMore;
        // Кнопку открытого окошка рисует его стекло. Линза выбранного — пока едет к ней, своя [аудит 05.11: выбрали инструмент
        // в «⋯» — линза прежнего пропадала за кадр, а не переезжала]
        if ((livePopShown(0) && pop_[0].anchor == it.id) || (livePopShown(1) && pop_[1].anchor == it.id))
            if (!lens || lensSnap_ || std::abs((float)lensX_.value() - it.r.x) < px(1)) continue;
        const float hv = it.id < kLiveIds ? (float)liveHover_[it.id].value() : 0.0f;
        const float press = pressOf(Hit::Button, it.id);
        switch (it.kind) {
        case LiveKind::Tool:
        case LiveKind::Icon:
            if (lens) {
                // Выбранный инструмент — линза, которая переезжает от прежнего (lensX_, liveTick) [≈ сегменты Tahoe]
                const RectF lr = lensSnap_ ? it.r : RectF{(float)lensX_.value(), it.r.y, (float)lensW_.value(), it.r.h};
                add(lr, s, 0.0f, Color{0, 0, 0, 0}, press);
            } else if (it.selected || it.active) add(it.r, s, 0.0f, Color{0, 0, 0, 0}, press);
            else if (!it.dim) {
                // «Сохранить как…» — шеврон той же кнопки
                const float hs = it.id == kLiveSave ? std::max(hv, (float)liveHover_[kLiveSaveAs].value()) : hv;
                const float ps = it.id == kLiveSave ? std::max(press, pressOf(Hit::Button, kLiveSaveAs)) : press;
                if (hs > 0.01f) add(it.r, s * t.liveHoverGlass * hs, 0.0f, Color{0, 0, 0, 0}, ps);
            }
            break;
        case LiveKind::Well:
        case LiveKind::Recents:
            if (hv > 0.01f) add(it.r, s * t.liveHoverGlass * hv, 0.0f, Color{0, 0, 0, 0}, press);
            break;
        case LiveKind::Label: add(it.r, s, 0.3f * hv, env_.cfg->palette().accent, press); break;
        default: break;
        }
    }
}

BackdropView Island::livePopBackdrop(const BackdropView& bg, const IslandShape::Params& shape) {
    // Копия того, что под окном острова, с нарисованным островом — тем же проходом, что на экране; уровни детализации — для
    // размытия стекла. Под плашкой «вживую» — замёрзший экран (captureBackdrop), иначе — фон окна (рабочий стол); нет —
    // чёрный
    const BackdropView black{blackSrv_.Get(), 4, 4, 0, 0};
    if (!bg.srv || bg.offsetX != 0 || bg.offsetY != 0) return black;
    ComPtr<ID3D11Resource> src;
    bg.srv->GetResource(&src);
    ComPtr<ID3D11Texture2D> srcTex;
    if (!src || FAILED(src.As(&srcTex))) return black;
    D3D11_TEXTURE2D_DESC sd{};
    srcTex->GetDesc(&sd);
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
    bg.srv->GetDesc(&vd);
    // Замёрзший экран: окно острова — его часть (окно на мониторе острова); формат — его
    D3D11_BOX box{};
    bool frozen = false;
    if (frozenTex_) {
        D3D11_TEXTURE2D_DESC fd{};
        frozenTex_->GetDesc(&fd);
        const RECT& wr = windowRect();
        const LONG x0 = wr.left - frozenRect_.left, y0 = wr.top - frozenRect_.top;
        if (x0 >= 0 && y0 >= 0 && x0 + (LONG)sd.Width <= (LONG)fd.Width && y0 + (LONG)sd.Height <= (LONG)fd.Height) {
            box = D3D11_BOX{(UINT)x0, (UINT)y0, 0, (UINT)x0 + sd.Width, (UINT)y0 + sd.Height, 1};
            sd.Format = vd.Format = fd.Format;
            srcTex = frozenTex_;
            frozen = true;
        }
    }
    D3D11_TEXTURE2D_DESC cd{};
    if (popBg_) popBg_->GetDesc(&cd);
    // Замёрзший экран не меняется — готовый фон годен, пока то же место и та же форма острова
    if (frozen && popBg_ && cd.Width == sd.Width && cd.Height == sd.Height && cd.Format == sd.Format && popBgFrom_ == frozenTex_.Get() &&
        std::memcmp(&popBgBox_, &box, sizeof box) == 0 && std::memcmp(&popBgShape_, &shape, sizeof shape) == 0)
        return BackdropView{popBgSrv_.Get(), bg.width, bg.height, 0, 0};
    popBgFrom_ = nullptr;
    if (!popBg_ || cd.Width != sd.Width || cd.Height != sd.Height || cd.Format != sd.Format) {
        popBg_.Reset();
        popBgRtv_.Reset();
        popBgSrv_.Reset();
        D3D11_TEXTURE2D_DESC nd = sd;
        nd.MipLevels = 0;
        nd.ArraySize = 1;
        nd.SampleDesc = {1, 0};
        nd.Usage = D3D11_USAGE_DEFAULT;
        nd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        nd.CPUAccessFlags = 0;
        nd.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        ID3D11Device* dev = env_.dev->d3d.Get();
        D3D11_RENDER_TARGET_VIEW_DESC rd{};
        rd.Format = vd.Format;
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = vd.Format;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = (UINT)-1;
        if (FAILED(dev->CreateTexture2D(&nd, nullptr, &popBg_)) || FAILED(dev->CreateRenderTargetView(popBg_.Get(), &rd, &popBgRtv_)) ||
            FAILED(dev->CreateShaderResourceView(popBg_.Get(), &sv, &popBgSrv_))) {
            TLOG("island: popover backdrop failed (format %d)", (int)sd.Format);
            popBg_.Reset();
            popBgRtv_.Reset();
            popBgSrv_.Reset();
            return black;
        }
    }
    ID3D11DeviceContext* ctx = env_.dev->ctx.Get();
    ctx->CopySubresourceRegion(popBg_.Get(), 0, 0, 0, 0, srcTex.Get(), 0, frozen ? &box : nullptr);
    shape_.draw(popBgRtv_.Get(), sd.Width, sd.Height, shape);
    ctx->GenerateMips(popBgSrv_.Get());
    if (frozen) {
        popBgFrom_ = frozenTex_.Get();
        popBgBox_ = box;
        popBgShape_ = shape;
    }
    return BackdropView{popBgSrv_.Get(), bg.width, bg.height, 0, 0};
}

void Island::drawLivePopGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float gap, const IslandShape::Params& shape) {
    // Окошки плашки — Liquid Glass поверх острова: вырастают из стекла своей кнопки (кнопка и окошко — одна фигура: капсула
    // кнопки слита с окошком перемычкой, она тянется и рвётся) [пользователь 04.11: «из кнопки выползать и быть чутка над
    // островом», «создаётся второе стекло, а не перетекает»; ≈ аватар Telegram у Dynamic Island]. Над островом стекло видит
    // остров, ниже края — рабочий стол
    const auto& t = env_.cfg->theme().island;
    if (!blackSrv_ || (!livePopShown(0) && !livePopShown(1) && liveTip_.value() < 0.01 && liveToastK_.value() < 0.01)) return;
    const LiveBar bar = liveBar(designRect(layers_.back()));
    // Фон стекла — рабочий стол под окном с островом поверх, как на экране: край острова сквозь окошко размыт, а не
    // резкой чертой
    const BackdropView under = livePopBackdrop(bg, shape);
    const BackdropView black{blackSrv_.Get(), 4, 4, 0, 0};
    const ShapeClip inside = islandClip();
    // Над островом — материал его кнопок; у «таблетки» выбранного (свой светлый тон) и красной кнопки — их тон
    auto inner = [&](const GlassStyle& outer) {
        GlassStyle st = env_.cfg->islandGlass();
        if (&outer != &env_.cfg->controlGlass()) st.tint = outer.tint;
        return st;
    };
    const float a = clamp01((float)layers_.back().presence.value()); // вместе с плашкой
    for (int slot = 1; slot >= 0; --slot) {
        if (!livePopShown(slot)) continue;
        const PopSlot& ps = pop_[slot];
        const LivePop lp = livePopLayout(bar, ps.kind, ps.anchor);
        if (lp.items.empty() && lp.rect.h <= 0) continue;
        const float p = livePopP(ps);
        const LiquidMorph pop = livePopNow(lp, ps);
        // Кнопка — капля той же фигуры: слита с окошком перемычкой, к концу она рвётся (k → 0 — кнопка отдельной частью)
        GlassBlobs blobs;
        blobs.count = 1;
        blobs.blob[0] = pop.source;
        blobs.ellipse = pop.ellipse;
        blobs.blob[0].y += gap;
        // Нажатие на кнопку — та же «вспухающая» капсула, что у кнопок острова, и пока окошко открыто [пользователь 05.11:
        // «нажать ещё раз, чтобы свернуть, — она уже не прыгает»]
        if (const float pr = pressOf(Hit::Button, ps.anchor); pr > 0.001f)
            blobs.blob[0].r += ps.anchor < kLiveIds && liveItem(bar, ps.anchor) ? liveItem(bar, ps.anchor)->r.h * t.buttonPressGrow * pr * 0.5f : 0.0f;
        // Одна фигура — два материала, граница — край острова: над островом — стекло его кнопок (видит только чёрный остров, как
        // сами кнопки), за краем — стекло Пункта управления над рабочим столом (подобрано по Mac; пользователь 04.11:
        // «используй уже существующий шейдер стекла»). [видео пользователя 05.11] Одним стеклом Пункта управления кнопка
        // ловила оранжевые обои из-за края острова (его размытие шире поля острова), а одним стеклом кнопок капля за краем
        // была тёмной
        const GlassStyle& style = env_.cfg->controlGlass();
        // Кнопка не была стеклом (значок без подложки) — её капсула проявляется вместе с окошком
        const LiveItem* an = liveItem(bar, ps.anchor);
        // Стекло под кнопкой на плашке постоянно — у выбранной и включённой (liveGlass), у остальных — только наведение
        // [аудит 05.11: после плашки-пилюли у кружка цвета и «Недавних» постоянного стекла нет — оно вспыхивало до 100 %]
        const bool glassAnchor = an && (an->selected || an->active);
        // Кнопка без стекла (значок): её капсула — от подсветки под курсором (нажали — подсветка уже есть, ей и продолжаться;
        // [видео пользователя 05.11] пропадала на два кадра — «рваный» прыжок) и проявляется с окошком; закрываясь — гаснет к
        // концу (не висит бледным призраком под кнопкой)
        const float hoverA = ps.anchor < kLiveIds ? t.liveHoverGlass * (float)liveHover_[ps.anchor].value() : 0.0f;
        // Одна кривая в обе стороны [аудит 05.11: у раскрытия и закрытия были разные — передумал посреди хода, и прозрачность
        // прыгала]. Уменьшение движения — стекло окошка проявляется вместе с содержимым
        const float fade = reducedMotion() ? clamp01(p) : 1.0f;
        const float alpha = a * fade * (glassAnchor ? 1.0f : std::max(hoverA, smooth(0.0f, t.livePopAnchorFade, p)));
        const RectF rr{pop.r.x, pop.r.y + gap, pop.r.w, pop.r.h};
        // Граница материалов мягкая — полоса livePopSeam внутри острова, у самого края (резкая черта поперёк окошка читалась
        // полосой); стекло кнопок за край не выходит — его тёмная кромка на полоске за краем читалась чёрной чертой
        const float seam = px(t.livePopSeam);
        ShapeClip band = inside;
        band.r = RectF{inside.r.x + seam * 0.5f, inside.r.y + seam * 0.5f, inside.r.w - seam, inside.r.h - seam};
        band.radius = std::max(0.0f, inside.radius - seam * 0.5f);
        band.feather = seam * 0.5f;
        auto twoGlasses = [&](const GlassStyle& outer, const RectF& r, float radius, float op, const GlassBlobs* b) {
            shapeClip_ = band;
            glassShape(rtv, w, h, black, inner(outer), r, radius, op, 1.0f, nullptr, nullptr, b);
            // За краем — проявляется, пока выходит: тонкая полоска стекла читалась чёрной чертой (кромка и тень касания)
            shapeClip_.mode = -1;
            const float ext = r.bottom() - inside.r.bottom();
            const float out = smooth(0.0f, seam * 2.5f, ext);
            if (out > 0.004f) {
                // Линза, кромка и тень касания — по размеру того, что вышло: у полоски в несколько точек линза тянет на нижний край
                // чёрный остров сверху, и вместе с кромкой это читалось «чертой»
                GlassStyle st = outer;
                const float edge = smooth(0.0f, seam * 6.0f, ext);
                st.outline.a *= edge;
                st.shadowOpacity *= edge;
                const float lens = smooth(0.0f, seam * 14.0f, ext); // линза дотягивается до острова, пока край ближе её размаха
                glassShape(rtv, w, h, under, st, r, radius, op * out, lens, nullptr, nullptr, b);
            }
            shapeClip_ = {};
        };
        twoGlasses(style, rr, pop.radius, alpha, &blobs);
        // Выбранное и наведённое в окошке — стеклянная «таблетка» поверх него (светлее, без тени) [≈ сегменты и меню Tahoe]:
        // тем же движением, что содержимое (drawLivePop)
        if (pop.content <= 0.01f) continue;
        GlassStyle thumb = style;
        thumb.tint = Color{1, 1, 1, 0.16f};
        thumb.shadowOpacity = 0;
        for (int i = 0; i < (int)lp.items.size(); ++i) {
            const PopItem& it = lp.items[i];
            const float hv = slot == 0 && i < (int)popHover_.size() ? (float)popHover_[i].value() : 0.0f;
            float on = 0;
            if (it.kind == PopKind::Segment) on = it.selected ? 1.0f : 0.5f * hv;
            else if (it.kind == PopKind::Item) on = std::max(it.selected ? 0.55f : 0.0f, hv); // выбранное — стеклом и галочкой
            else if (it.kind == PopKind::Toggle) on = hv;
            else if (it.kind == PopKind::Button) on = 0.6f + 0.4f * hv;
            if (on <= 0.01f) continue;
            const float k = pop.scale;
            // Выбранный сегмент — «таблетка» переезжает (liveTick)
            RectF ir = it.r;
            if (it.kind == PopKind::Segment && it.selected && slot == 0 && segKind_ == ps.kind) {
                const int sk = it.action == LiveAction::Width ? 0 : it.action == LiveAction::TextStyle ? 1 : it.action == LiveAction::BlurStrength ? 2 : -1;
                if (sk >= 0) ir.x = (float)segX_[sk].value();
            }
            const RectF tr{pop.r.cx() + (ir.x - lp.rect.cx()) * k, pop.r.cy() + (ir.y - lp.rect.cy()) * k + gap, ir.w * k, ir.h * k};
            // Сегмент — концентрично дорожке; строка меню — капсула; строка с подписью — угол 12, концентрично окошку
            const float rad = it.kind == PopKind::Segment ? px(t.livePopThumbRadius) * k : it.r.h > px(t.livePopRow) + 1 ? px(12) * k : tr.h * 0.5f;
            GlassStyle st = thumb;
            if (it.kind == PopKind::Button) st.tint = Color{t.red.r, t.red.g, t.red.b, 0.55f}; // «Начать запись» — красное стекло
            twoGlasses(st, tr, rad, pop.content * a * on, nullptr);
        }
    }
    // Подсказка у кнопки и сообщение — стеклянная капсула под островом
    float tp = 0, cx = 0;
    std::wstring tip;
    if (liveTipCapsule(bar, tip, cx, tp)) {
        const float tw = std::ceil(textWidth(tip, t.liveTipText, DWRITE_FONT_WEIGHT_MEDIUM, false)) + 2 * px(t.liveTipPad);
        const float th = px(t.liveTipHeight);
        const float x0 = bar.items.front().r.x - px(t.liveBarPad);
        const float x = std::clamp(cx - tw * 0.5f, x0, x0 + bar.width - tw);
        const RectF tr{x, bar.height + px(t.liveTipOffset) + gap - (1 - tp) * px(reducedMotion() ? 0.0f : t.liveTipRise), tw, th};
        glassShape(rtv, w, h, under, env_.cfg->controlGlass(), tr, th * 0.5f, a * tp, 1.0f);
    }
}

// ───────────────────────── кадр ─────────────────────────

void Island::symbol(ID2D1DeviceContext* d2d, const char* name, float x, float y, float size, D2D1_COLOR_F c, bool bold) {
    if (!name || c.a <= 0.003f) return;
    brush_->SetColor(c);
    design().drawSymbol(d2d, name, D2D1::Point2F(x, y), size, brush_.Get(), bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_MEDIUM, true);
}

void Island::drawLiveBar(ID2D1DeviceContext* d2d, const RectF& r, float q) {
    // Выбранное, наведённое и «Копировать» — стекло (liveGlass), здесь — значки, черты между группами и подписи
    const auto& t = env_.cfg->theme().island;
    const LiveBar bar = liveBar(r);
    if (!liveLogged_ && q > 0.99f) {
        // Где кнопки плашки на экране — в журнал, один раз (живые проверки щёлкают по ним настоящей мышью)
        liveLogged_ = true;
        const RECT c = contentRect();
        std::string line;
        for (const LiveItem& it : bar.items)
            if (it.id) line += std::to_string(it.id) + "@" + std::to_string(c.left + (long)it.r.cx()) + "," + std::to_string(c.top + (long)(it.r.cy() + topGap())) + " ";
        TLOG("island: live buttons %s", line.c_str());
    }
    const Color accent = env_.cfg->palette().accent;
    const float is = px(t.liveBarIcon);
    auto label = [&](const std::wstring& s, float x, float cy, D2D1_COLOR_F c, bool tabular = false) {
        const float w = std::ceil(textWidth(s, t.liveBarText, DWRITE_FONT_WEIGHT_SEMI_BOLD, tabular)) + px(2);
        text(d2d, s, x, cy - px(t.liveBarText) * 0.62f, w + px(2), t.liveBarText, DWRITE_FONT_WEIGHT_SEMI_BOLD, c, tabular);
        return w;
    };
    // Окошки висят под плашкой (один ряд) — значков не накрывают, всё рисуется как есть
    {
        int k = 0;
        for (const LiveItem& it : bar.items) {
            const float a = stage(q, 1 + std::min(k++ / 4, 6));
            if (a <= 0.004f) continue;
            const float cx = it.r.cx(), cy = it.r.cy();
            switch (it.kind) {
            case LiveKind::Divider:
                brush_->SetColor(white(0.14f * a));
                d2d->FillRectangle(D2D1::RectF(it.r.x, it.r.y, it.r.right(), it.r.bottom()), brush_.Get());
                break;
            case LiveKind::Tool:
            case LiveKind::Icon: {
                const float hv = it.id < kLiveIds ? (float)liveHover_[it.id].value() : 0.0f;
                const D2D1_COLOR_F c = it.active ? withAlpha(accent, a)
                                                 : white((it.selected ? 1.0f : it.dim ? 0.3f : (it.id == kLiveClose ? 0.6f : 0.86f) + 0.14f * hv) * a);
                if (std::string_view(it.symbol) == "record") {
                    // Кольцо и точка — цветом значков [≈ record.circle панели снимка экрана macOS]: цвет на плашке — только у
                    // «Копировать»
                    brush_->SetColor(c);
                    d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), is * 0.42f, is * 0.42f), brush_.Get(), px(1.5f));
                    d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), is * 0.21f, is * 0.21f), brush_.Get());
                } else if (it.variants) {
                    // Значок и шеврон рядом [≈ кнопки-меню панелей macOS]: варианты — повторным нажатием
                    const float gx = it.r.x + px(t.liveBarTool) * 0.5f + px(1);
                    symbol(d2d, it.symbol, gx, cy, is, c);
                    symbol(d2d, "chevron.down", it.r.right() - px(9), cy + px(1), px(7), white((it.selected ? 0.85f : 0.5f) * a), true);
                } else {
                    symbol(d2d, it.symbol, cx, cy, std::string_view(it.symbol) == "xmark" ? is * 0.82f : is, c);
                }
                break;
            }
            case LiveKind::Well: {
                // Кружок цвета в тонком кольце [≈ кнопка цвета разметки macOS]; толщина — в окошке
                brush_->SetColor(white(0.5f * a));
                // Размер — по значкам ряда (кольцо чуть шире значка, как кружок цвета в разметке macOS)
                const float rr = is * 0.6f;
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rr, rr), brush_.Get());
                brush_->SetColor(D2D1::ColorF(0, 0, 0, a));
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rr - px(1), rr - px(1)), brush_.Get());
                brush_->SetColor(withAlpha(it.color, a));
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rr - px(2.5f), rr - px(2.5f)), brush_.Get());
                break;
            }
            case LiveKind::Recents: {
                // Стопка из двух миниатюр недавних снимков (есть — настоящие), число — бейджем в правом верхнем углу
                const float tx = it.r.x + px(4), ty = cy - px(8);
                auto thumb = [&](float x, float y, float w, float h, D2D1_COLOR_F fill, float ring, ID2D1Bitmap1* bmp) {
                    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), px(4), px(4));
                    brush_->SetColor(fill);
                    d2d->FillRoundedRectangle(rr, brush_.Get());
                    if (bmp) {
                        // Кистью-картинкой по скруглённому прямоугольнику: без геометрии и слоя на каждый кадр (плашка видна всё
                        // время снимка) [аудит 05.11]
                        const D2D1_SIZE_F s = bmp->GetSize();
                        const float k = std::max(w / s.width, h / s.height);
                        const D2D1_MATRIX_3X2_F m = D2D1::Matrix3x2F::Scale(k, k) *
                                                    D2D1::Matrix3x2F::Translation(x + w * 0.5f - s.width * k * 0.5f, y + h * 0.5f - s.height * k * 0.5f);
                        ComPtr<ID2D1BitmapBrush1> img;
                        if (SUCCEEDED(d2d->CreateBitmapBrush(bmp, D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_INTERPOLATION_MODE_LINEAR),
                                                             D2D1::BrushProperties(a, m), &img)))
                            d2d->FillRoundedRectangle(rr, img.Get());
                    }
                    brush_->SetColor(white(ring * a));
                    d2d->DrawRoundedRectangle(rr, brush_.Get(), px(1));
                };
                ID2D1Bitmap1* b0 = liveThumbs_.size() > 0 ? liveThumbs_[0].Get() : nullptr;
                ID2D1Bitmap1* b1 = liveThumbs_.size() > 1 ? liveThumbs_[1].Get() : nullptr;
                thumb(tx + px(4), ty, px(16), px(11), D2D1::ColorF(0.227f, 0.227f, 0.243f, a), 0.18f, b1);
                thumb(tx, ty + px(4), px(19), px(13), D2D1::ColorF(0.29f, 0.353f, 0.451f, a), 0.3f, b0);
                if (!it.label.empty()) {
                    const float fs = t.liveBarBadgeText;
                    const float bw = std::max(px(t.liveBarBadge), std::ceil(textWidth(it.label, fs, DWRITE_FONT_WEIGHT_SEMI_BOLD, true)) + px(6));
                    const float bh = px(t.liveBarBadge), bx = it.r.right() - bw, by = cy - px(13);
                    const D2D1_ROUNDED_RECT br = D2D1::RoundedRect(D2D1::RectF(bx, by, bx + bw, by + bh), bh * 0.5f, bh * 0.5f);
                    // Чёрная кромка отделяет бейдж от миниатюры
                    brush_->SetColor(D2D1::ColorF(0, 0, 0, a));
                    d2d->DrawRoundedRectangle(br, brush_.Get(), px(3));
                    brush_->SetColor(D2D1::ColorF(0.36f, 0.36f, 0.38f, a));
                    d2d->FillRoundedRectangle(br, brush_.Get());
                    const float lw = std::ceil(textWidth(it.label, fs, DWRITE_FONT_WEIGHT_SEMI_BOLD, true)) + px(2);
                    text(d2d, it.label, bx + (bw - lw) * 0.5f, by + bh * 0.5f - px(fs) * 0.62f, lw + px(2), fs, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(a), true);
                }
                break;
            }
            case LiveKind::Label: {
                label(it.label, it.r.x + px(12), cy, white(a));
                break;
            }
            }
        }
    }
}

void Island::drawLivePop(ID2D1DeviceContext* d2d) {
    if (!capture_.on || !capture_.live || view_ != View::Capture || layers_.empty()) return;
    const LiveBar bar = liveBar(designRect(layers_.back()));
    for (int slot = 1; slot >= 0; --slot)
        if (livePopShown(slot) && livePopP(pop_[slot]) > 0.4) drawLivePopSlot(d2d, bar, slot);
    drawLiveTip(d2d);
}

void Island::drawLivePopSlot(ID2D1DeviceContext* d2d, const LiveBar& bar, int slot) {
    // Содержимое окошка: вписано в нынешнее стекло (растёт вместе с ним), проявляется к концу — из размытого в чёткое
    const auto& t = env_.cfg->theme().island;
    const PopSlot& ps = pop_[slot];
    const LivePop lp = livePopLayout(bar, ps.kind, ps.anchor);
    const LiquidMorph pop = livePopNow(lp, ps);
    // Вместе с плашкой (её проявлением), как и стекло окошка (drawLivePopGlass)
    const float a = pop.content * clamp01((float)layers_.back().presence.value());
    if (a <= 0.01f) return;
    D2D1_MATRIX_3X2_F base;
    d2d->GetTransform(&base);
    d2d->SetTransform(D2D1::Matrix3x2F::Translation(-lp.rect.cx(), -lp.rect.cy()) * D2D1::Matrix3x2F::Scale(pop.scale, pop.scale) *
                      D2D1::Matrix3x2F::Translation(pop.r.cx(), pop.r.cy()) * base);
    const float blurPx = reducedMotion() ? 0.0f : px(t.livePopBlur) * (1.0f - a); // из размытого — в чёткое
    ComPtr<ID2D1CommandList> list;
    ComPtr<ID2D1Image> old;
    if (blurPx > 0.3f && blur_ && SUCCEEDED(d2d->CreateCommandList(&list))) {
        d2d->GetTarget(&old);
        d2d->SetTarget(list.Get());
    } else {
        list.Reset();
    }
    const Color accent = env_.cfg->palette().accent;
    const float is = px(t.liveBarIcon);
    auto pill = [&](const RectF& rc, D2D1_COLOR_F c) {
        brush_->SetColor(c);
        const float rr = std::min(rc.w, rc.h) * 0.5f;
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(rc.x, rc.y, rc.right(), rc.bottom()), rr, rr), brush_.Get());
    };
    for (int i = 0; i < (int)lp.items.size(); ++i) {
        const PopItem& it = lp.items[i];
        const float cx = it.r.cx(), cy = it.r.cy();
        const float hv = slot == 0 && i < (int)popHover_.size() ? (float)popHover_[i].value() : 0.0f;
        switch (it.kind) {
        case PopKind::Swatch: {
            const float rr = it.r.w * 0.5f * (1 + 0.06f * hv);
            // Кольцо выбранного — проявляется и расходится к своему месту (liveTick), а не перескакивает
            const float sel = slot == 0 && segKind_ == ps.kind && it.value >= 0 && it.value < 6 ? (float)swatchSel_[it.value].value() : it.selected ? 1.0f : 0.0f;
            if (sel > 0.01f) {
                const float ring = it.r.w * 0.5f + px(1.5f + 1.5f * sel);
                brush_->SetColor(white(0.95f * a * std::min(1.0f, sel)));
                d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), ring, ring), brush_.Get(), px(2));
            }
            brush_->SetColor(withAlpha(it.color, a));
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rr, rr), brush_.Get());
            brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.18f * a));
            d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rr - px(0.25f), rr - px(0.25f)), brush_.Get(), px(0.5f));
            break;
        }
        case PopKind::Track:
            // Дорожка — «непрерывный» угол, концентричный углу окошка
            brush_->SetColor(white(0.07f * a));
            if (ComPtr<ID2D1PathGeometry> g = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(it.r.x, it.r.y, it.r.right(), it.r.bottom()),
                                                                 px(t.livePopTrackRadius), env_.cfg->theme().cornerExponent))
                d2d->FillGeometry(g.Get(), brush_.Get());
            break;
        case PopKind::Segment: {
            // Выбранная — стеклянная «таблетка» (drawLivePopGlass): здесь — полоска толщины, «Aa» кегля, значок или подпись
            const D2D1_COLOR_F c = white((it.selected ? 1.0f : 0.8f + 0.2f * hv) * a);
            if (it.symbol) {
                symbol(d2d, it.symbol, cx, cy, is * 0.9f, c);
            } else if (it.metric > 0 && it.label == L"Aa") {
                const float lw = std::ceil(textWidth(it.label, it.metric, DWRITE_FONT_WEIGHT_SEMI_BOLD, false)) + px(2);
                text(d2d, it.label, cx - lw * 0.5f, cy - px(it.metric) * 0.62f, lw + px(2), it.metric, DWRITE_FONT_WEIGHT_SEMI_BOLD, c, false);
            } else if (it.metric > 0) {
                const float lw = std::ceil(textWidth(it.label, 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, false)) + px(2);
                const float bw = px(16), total = bw + px(6) + lw, sx = cx - total * 0.5f;
                brush_->SetColor(c);
                const float bh = px(it.metric);
                d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sx, cy - bh * 0.5f, sx + bw, cy + bh * 0.5f), bh * 0.5f, bh * 0.5f), brush_.Get());
                text(d2d, it.label, sx + bw + px(6), cy - px(11.5f) * 0.62f, lw + px(2), 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, c, false);
            } else {
                const float lw = std::ceil(textWidth(it.label, 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, false)) + px(2);
                text(d2d, it.label, cx - lw * 0.5f, cy - px(11.5f) * 0.62f, lw + px(2), 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, c, false);
            }
            break;
        }
        case PopKind::Item:
        case PopKind::Toggle: {
            // Строка меню [≈ меню Tahoe]: значок, название (и подпись), справа клавиша или галочка; переключатель — справа
            const bool tall = !it.sub.empty();
            const float ix = it.r.x + px(10) + is * 0.5f;
            symbol(d2d, it.symbol, ix, cy, is * 0.88f, white((it.selected ? 1.0f : 0.86f) * a));
            const float tx = ix + is * 0.5f + px(10);
            const float right = it.r.right() - px(12);
            if (tall) {
                text(d2d, it.label, tx, cy - px(13) - px(1), right - tx - px(18), 13, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(a), false);
                text(d2d, it.sub, tx, cy + px(1), right - tx - px(18), 11.5f, DWRITE_FONT_WEIGHT_REGULAR, white(0.6f * a), false);
            } else {
                text(d2d, it.label, tx, cy - px(13) * 0.62f, right - tx - px(24), 13, DWRITE_FONT_WEIGHT_MEDIUM, white(a), false);
            }
            if (it.kind == PopKind::Toggle) {
                // Переключатель [≈ Tahoe]: дорожка — акцент (включён) или белый 18 %, кружок белый
                const float tw = px(30), th = px(18), tx0 = right - tw, ty0 = cy - th * 0.5f;
                pill(RectF{tx0, ty0, tw, th}, it.selected ? withAlpha(accent, a) : white(0.18f * a));
                const float kx = it.selected ? tx0 + tw - th * 0.5f : tx0 + th * 0.5f;
                brush_->SetColor(white(a));
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy), th * 0.5f - px(2), th * 0.5f - px(2)), brush_.Get());
            } else if (it.selected) {
                symbol(d2d, "checkmark", right - px(6), cy, px(11), white(0.9f * a), true);
            } else if (!it.key.empty()) {
                const float kw = std::ceil(textWidth(it.key, 12, DWRITE_FONT_WEIGHT_MEDIUM, false)) + px(2);
                text(d2d, it.key, right - kw, cy - px(12) * 0.62f, kw + px(2), 12, DWRITE_FONT_WEIGHT_MEDIUM, white(0.45f * a), false);
            }
            break;
        }
        case PopKind::Button: {
            const float lw = std::ceil(textWidth(it.label, 13, DWRITE_FONT_WEIGHT_SEMI_BOLD, false)) + px(2);
            const float total = is + px(8) + lw, sx = cx - total * 0.5f;
            symbol(d2d, it.symbol, sx + is * 0.5f, cy, is, white(a));
            text(d2d, it.label, sx + is + px(8), cy - px(13) * 0.62f, lw + px(2), 13, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(a), false);
            break;
        }
        case PopKind::Header:
            if (!it.label.empty()) text(d2d, it.label, it.r.x, cy - px(12) * 0.62f, it.r.w, 12, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(0.55f * a), false);
            if (!it.sub.empty()) {
                const float sw = std::ceil(textWidth(it.sub, 12, DWRITE_FONT_WEIGHT_REGULAR, false)) + px(2);
                const float sx = it.label.empty() ? cx - sw * 0.5f : it.r.right() - sw;
                text(d2d, it.sub, sx, cy - px(12) * 0.62f, sw + px(2), 12, DWRITE_FONT_WEIGHT_REGULAR, white(0.45f * a), false);
            }
            break;
        case PopKind::Sep:
            brush_->SetColor(white(0.12f * a));
            d2d->FillRectangle(D2D1::RectF(it.r.x, it.r.y, it.r.right(), it.r.y + std::max(1.0f, px(0.5f))), brush_.Get());
            break;
        case PopKind::Thumb: {
            // Миниатюра недавнего: угол 8, под курсором — светлее и чуть крупнее; время — подписью в углу
            const float k = 1 + 0.03f * hv;
            const RectF rr{cx - it.r.w * 0.5f * k, cy - it.r.h * 0.5f * k, it.r.w * k, it.r.h * k};
            const D2D1_ROUNDED_RECT shape = D2D1::RoundedRect(toD2D(rr), px(8), px(8));
            brush_->SetColor(white(0.08f * a));
            d2d->FillRoundedRectangle(shape, brush_.Get());
            if (it.value < (int)liveThumbs_.size() && liveThumbs_[it.value]) {
                ID2D1Bitmap1* bmp = liveThumbs_[it.value].Get();
                ComPtr<ID2D1RoundedRectangleGeometry> g;
                env_.dev->d2dFactory->CreateRoundedRectangleGeometry(shape, &g);
                d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), g.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), a), nullptr);
                const D2D1_SIZE_F s = bmp->GetSize();
                const float f = std::max(rr.w / s.width, rr.h / s.height);
                d2d->DrawBitmap(bmp, D2D1::RectF(rr.cx() - s.width * f * 0.5f, rr.cy() - s.height * f * 0.5f, rr.cx() + s.width * f * 0.5f, rr.cy() + s.height * f * 0.5f));
                if (!it.label.empty()) {
                    const float cw = std::ceil(textWidth(it.label, 11, DWRITE_FONT_WEIGHT_SEMI_BOLD, true)) + px(12), ch = px(18);
                    const RectF cr{rr.right() - cw - px(5), rr.bottom() - ch - px(5), cw, ch};
                    pill(cr, D2D1::ColorF(0, 0, 0, 0.55f));
                    text(d2d, it.label, cr.x + px(6), cr.cy() - px(11) * 0.62f, cw, 11, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(0.95f), true);
                }
                d2d->PopLayer();
            }
            brush_->SetColor(white((0.14f + 0.3f * hv) * a));
            d2d->DrawRoundedRectangle(shape, brush_.Get(), px(1));
            break;
        }
        }
    }
    if (list) {
        list->Close();
        d2d->SetTarget(old.Get());
        blur_->SetInput(0, list.Get());
        blur_->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, blurPx);
        d2d->SetTransform(D2D1::Matrix3x2F::Identity());
        d2d->DrawImage(blur_.Get());
        blur_->SetInput(0, nullptr);
    }
    d2d->SetTransform(base);
}

bool Island::liveTipCapsule(const LiveBar& bar, std::wstring& text, float& cx, float& shown) const {
    // Сообщение (посередине плашки) — главнее подсказки у кнопки
    if (const float k = (float)liveToastK_.value(); k > 0.01f && !liveToastText_.empty()) {
        text = liveToastText_;
        cx = bar.items.front().r.x - px(env_.cfg->theme().island.liveBarPad) + bar.width * 0.5f;
        shown = k;
        return true;
    }
    const float tp = (float)liveTip_.value();
    if (tp <= 0.01f || !liveTipId_) return false;
    const LiveItem* it = liveItem(bar, liveTipId_ == kLiveSaveAs ? kLiveSave : liveTipId_);
    text = liveTip(liveTipId_);
    if (!it || text.empty()) return false;
    cx = it->r.cx();
    shown = tp;
    return true;
}

void Island::drawLiveTip(ID2D1DeviceContext* d2d) {
    // Подсказка у кнопки: название и клавиша (клавиша — бледнее); сообщение — одной строкой; на стеклянной капсуле
    // (drawLivePopGlass)
    const auto& t = env_.cfg->theme().island;
    const LiveBar bar = liveBar(designRect(layers_.back()));
    std::wstring tip;
    float cx = 0, tp = 0;
    if (!liveTipCapsule(bar, tip, cx, tp)) return;
    const float tw = std::ceil(textWidth(tip, t.liveTipText, DWRITE_FONT_WEIGHT_MEDIUM, false)) + 2 * px(t.liveTipPad);
    const float th = px(t.liveTipHeight);
    const float x0 = bar.items.front().r.x - px(t.liveBarPad);
    const float x = std::clamp(cx - tw * 0.5f, x0, x0 + bar.width - tw);
    const float y = bar.height + px(t.liveTipOffset) - (1 - tp) * px(reducedMotion() ? 0.0f : t.liveTipRise);
    const size_t gapAt = tip.find(L"  ");
    const std::wstring name = gapAt == std::wstring::npos ? tip : tip.substr(0, gapAt);
    const std::wstring key = gapAt == std::wstring::npos ? std::wstring() : tip.substr(gapAt);
    const float nw = std::ceil(textWidth(name, t.liveTipText, DWRITE_FONT_WEIGHT_MEDIUM, false));
    text(d2d, name, x + px(t.liveTipPad), y + th * 0.5f - px(t.liveTipText) * 0.62f, nw + px(2), t.liveTipText, DWRITE_FONT_WEIGHT_MEDIUM, white(tp), false);
    if (!key.empty())
        text(d2d, key, x + px(t.liveTipPad) + nw, y + th * 0.5f - px(t.liveTipText) * 0.62f, tw, t.liveTipText, DWRITE_FONT_WEIGHT_MEDIUM, white(0.5f * tp), false);
}

// ───────────────────────── снимки макета ─────────────────────────

void Island::testLivePop(int kind, bool opening, float t) {
    // Окошко kind через t с после нажатия (закрывается — через t с после начала закрытия): те же пружины, что у мыши
    testLiveOpen(kind);
    const auto& mo = env_.cfg->motion().island;
    PopSlot& s = pop_[0];
    s.p.snap(opening ? 0.0 : 1.0);
    s.p.setTarget(opening ? 1.0 : -mo.livePopOutThrough, spring(opening ? mo.livePopIn : mo.livePopOut));
    s.puff.snap(1);
    s.puff.setTarget(opening ? 1.0 : 0.0, spring(mo.livePopPuff));
    // Мелкими шагами, как такт: влилось — к покою своей пружиной
    for (float done = 0; done < t;) {
        const float dt = std::min(1.0f / 240, t - done);
        s.p.step(dt);
        s.puff.step(dt);
        if (!opening && s.p.target() < 0 && s.p.value() <= 0) s.p.setTarget(0, spring(mo.livePopSettle));
        done += dt;
    }
    s.open = opening;
    livePopFrozen_ = true;
    invalidate();
}

void Island::testLiveOpen(int kind) {
    static const std::pair<LivePopKind, int> map[] = {{LivePopKind::None, 0},           {LivePopKind::Style, kLiveWell}, {LivePopKind::Shapes, kLiveShapes},
                                                      {LivePopKind::Blur, kLiveBlur},   {LivePopKind::More, kLiveMore},  {LivePopKind::Censor, kLiveCensor},
                                                      {LivePopKind::Record, kLiveRecord}, {LivePopKind::Recents, kLiveRecents}};
    if (kind <= 0 || kind >= (int)std::size(map)) return;
    pop_[0].kind = map[kind].first;
    pop_[0].anchor = map[kind].second;
    pop_[0].p.snap(1);
    pop_[0].open = true;
    invalidate();
}

} // namespace tahoe
