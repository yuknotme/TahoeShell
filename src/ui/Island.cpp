#include "ui/Island.h"
#include "core/Focus.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "design/Design.h"
#include "platform/AppleIcons.h"
#include "platform/Launcher.h"
#include "render/Draw2D.h"
#include "render/IconTile.h"

#include <chrono>
#include <cwctype>
#include <mmsystem.h>
#include <shellapi.h>

namespace tahoe {

namespace {

constexpr UINT_PTR kTimerHover = 1, kTimerLeave = 2, kTimerGone = 4, kTimerWave = 5, kTimerTick = 6, kTimerBanner = 7, kTimerHud = 8,
                   kTimerFinish = 9, kTimerRaise = 10, kTimerVerify = 11, kTimerRecord = 12;
// Разбудить кадр в назначенный миг вместо кадров подряд: конец паузы бегущей строки, кнопка плеера посерела (13 — DragOut,
// 14–15 — плашка «вживую»)
constexpr UINT_PTR kTimerMarquee = 16, kTimerCtlOff = 17;
constexpr UINT_PTR kTimerCaret = 19; // мигание курсора в поле ответа (18 — kTimerLogo)
constexpr UINT_PTR kTimerTransfer=21;
constexpr UINT_PTR kTimerWaveStep = 20; // волна в движении, а сообщения о звуке кончились — следующий шаг (см. tickWave)
constexpr UINT kVerifyMs = 700; // проверка «остров сверху и ловит мышь» — когда форма уже улеглась

UINT ms(double seconds) { return (UINT)std::max(1.0, seconds * 1000.0); }

} // namespace

Island::Island() {
    dismissOnOutsideClick = false;
    windowTitle = L"Остров";
    for (Spring* s : {&w_, &h_, &radius_, &magnet_, &swipeX_, &swipeY_, &bubbleR_, &bubbleX_, &otherR_, &otherX_, &outerR_, &shelfScrollShown_, &noticeScrollShown_}) s->setEpsilon(0.05);
    for (Spring* s : {&hover_, &press_, &seekGrow_, &artFade_, &hudLevel_, &bump_, &hudOld_, &hudNew_, &tabX_, &tabN_, &clearHot_, &header_, &headerShow_,
                      &shelfCount_})
        s->setEpsilon(0.002);
    for (auto& g : hotGlow_) g.setEpsilon(0.002);
    for (auto& g : tabHot_) g.setEpsilon(0.002);
    for (auto& g : shelfArrow_) g.setEpsilon(0.002);
    for (Spring* s : {&pick_, &timerMode_, &startHot_, &pauseK_, &artPause_, &glyphScale_, &glyphAlpha_, &artFlip_, &skipBounce_[0], &skipBounce_[1], &liveTip_,
                      &liveToastK_})
        s->setEpsilon(0.002);
    for (auto& h : liveHover_) h.setEpsilon(0.002);
    for (auto& h : popHover_) h.setEpsilon(0.002);
    for (auto* s : {&lensX_, &lensW_}) s->setEpsilon(0.05);
    for (auto& s : segX_) s.setEpsilon(0.05);
    for (auto& s : swatchSel_) s.setEpsilon(0.002);
}

Island::~Island() = default;

void Island::initShape(const std::wstring& shaderDir, const std::wstring& shelfRoot) {
    shelfRoot_ = shelfRoot;
    if (!shelfRoot.empty()) shelfImages_ = shelfRoot + L"\\ShelfImages";
    shape_.init(*env_.dev, shaderDir);
    // Чёрный фон для стекла кнопок: сквозь них виден чёрный вырез
    uint32_t black[16];
    std::fill(std::begin(black), std::end(black), 0xff000000u);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = 4;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{black, 16, 0};
    ComPtr<ID3D11Texture2D> tex;
    if (SUCCEEDED(env_.dev->d3d->CreateTexture2D(&td, &init, &tex))) env_.dev->d3d->CreateShaderResourceView(tex.Get(), nullptr, &blackSrv_);
    shelfPad_.init(env_);
    createEdge();
    loadShelf();
    syncShelf();
}

bool Island::reducedMotion() const {
    // Настройка Windows читается раз и до её смены (settingsChanged): спрашивали систему 5–10 раз за кадр [аудит 05.11]
    if (reducedCache_ < 0) {
        BOOL anim = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim, 0);
        reducedCache_ = anim ? 0 : 1;
    }
    return reducedCache_==1 && env_.cfg->motion().windowTransition.respectWindows;
}

const SpringParams& Island::spring(const SpringParams& normal) const {
    return reducedMotion() ? env_.cfg->motion().island.reduced : normal;
}

// ───────────────────────── размеры ─────────────────────────

float Island::contentW() const {
    const auto& t = env_.cfg->theme().island;
    const float widest = std::max({t.cardWidth, t.hudWidth, t.layoutWidth, t.chargeWidth, t.compactWidth + 4 * (t.activeHeight + t.bubbleGap)});
    // Плашка снимка «вживую» — по подписям кнопок (шире всего остального); окошко прямо под крайней кнопкой выходит за край
    // плашки — запас livePopOverhang по бокам
    return 2.0f * std::ceil(std::max(px(widest + 2 * t.overflow), liveBar(RectF{}).width + px(2 * (t.overflow + t.livePopOverhang))) * 0.5f);
}

float Island::contentH() const {
    const auto& t = env_.cfg->theme().island;
    // Раскрытые страницы — с шапкой (переключатель страниц, «Очистить»)
    const float header = t.tabInset + t.tabHeight + t.headerGap - t.contentTop;
    const float notes = t.contentTop + t.notesRows * t.notesRow + t.notesBottom;
    const float tallest = std::max({std::max({t.mediaHeight, t.shelfHeight, t.timerHeight, t.pickerHeight, notes, t.contentTop+transferRows*transferLine+t.notesBottom}) + header, t.bannerHeight,
                                    // плашка «вживую»: окошки свисают за край острова (+ перелёт пружины и подсказка)
                                    2 * t.liveBarPad + t.liveBarRow + t.livePopOffset + t.livePopMaxHeight + 12});
    return std::ceil(px(tallest + t.overflow));
}

float Island::shadowExtentPt() const {
    const auto& t = env_.cfg->theme().island;
    return t.shadowSigma * 3 + std::abs(t.shadowOffsetY);
}

Island::Shape Island::shapeFor(View v, int sub) const {
    const auto& t = env_.cfg->theme().island;
    auto even = [this](float v) { return 2.0f * std::round(px(v) * 0.5f); };
    const float ch = std::round(px(t.compactHeight));
    switch (v) {
    case View::None: return Shape{even(t.idleWidth * t.hiddenScale), 0, px(t.radiusCompact)};
    case View::Idle: return Shape{even(t.idleWidth), ch, px(t.radiusCompact)};
    // Капсула с делом — выше пустой (activeHeight): обложке и значкам нужны пиксели; торцы — полукруги (радиус — половина)
    case View::Compact: return Shape{even(primary() == Act::Privacy ? t.privacyWidth : t.compactWidth), activeH(), activeH() * 0.5f};
    case View::Hud: {
        // Капсула раздаётся вбок ровно под содержимое (как в drawHudView): отступ, значок, hudGap, полоска или текст, отступ;
        // не уже пустой капсулы, не шире hudWidth / layoutWidth. [M] Было — всегда 220/240: язык «слишком тонкий и длинный»
        const Hud k = (Hud)sub;
        const bool bar = k == Hud::Volume || k == Hud::Brightness;
        const std::wstring label = k == Hud::CapsLock ? std::wstring(L"Caps Lock") : hud_.text;
        // У текста — запас 2 px: DirectWrite округляет иначе, и «Русский» обрезался многоточием
        const float content = bar ? px(t.hudBar) : std::ceil(textWidth(label, t.capsuleText, DWRITE_FONT_WEIGHT_SEMI_BOLD)) + px(2);
        const float need = px(t.artCompactX) + px(t.artCompact) + px(t.hudGap) + content + px(t.waveCompactX);
        const float most = px(k == Hud::Layout || k == Hud::Info ? t.layoutWidth : t.hudWidth);
        const float w = std::clamp(need, std::min(px(t.idleWidth), most), most);
        return Shape{2.0f * std::round(w * 0.5f), activeH(), activeH() * 0.5f};
    }
    // Баннеры — одного размера (cardWidth × bannerHeight), как всплывающие виды Dynamic Island: ширина острова не зависит от
    // того, что случилось, и раскрытая карточка той же ширины растёт из баннера только вниз [пользователь 05.11: «снимок —
    // маленькая плашка, а новая песня — прям большая»; было 170…384 × 56…80]. Угол — половина высоты (торцы-полукруги,
    // концентричны значку и круглым кнопкам на поле (высота − кнопка) / 2)
    case View::Drop: {
        // Исключение из одного размера: у приёма файлов справа ничего нет (ни кнопок, ни времени) — при cardWidth там была
        // пустая чёрная половина [пользователь 05.11]. Высота и ведущий значок — как у баннеров, ширина — по подписям
        const float h = std::round(px(t.bannerHeight));
        return Shape{2.0f * std::round(dropFit() * 0.5f), h, h * 0.5f};
    }
    case View::Capture: {
        if (sub == 3) { // плашка «вживую»: по рядам; угол — концентричен капсулам ряда
            const LiveBar bar = liveBar(RectF{});
            return Shape{2.0f * std::round(bar.width * 0.5f), std::round(bar.height), std::min(px(t.liveBarRadius), std::round(bar.height) * 0.5f)};
        }
        const float h = std::round(px(t.bannerHeight)); // запись экрана (sub 2)
        return Shape{even(t.cardWidth), h, h * 0.5f};
    }
    case View::Banner: {
        const Banner* b = nullptr;
        for (const Banner& x : banners_)
            if (x.id == sub % kStageStride) b = &x;
        const BannerKind k = b ? b->kind : BannerKind::Notice;
        if (b && k == BannerKind::Notice && sub / kStageStride > 0)
            return Shape{even(t.cardWidth), std::round(noticeFullHeight(b->notice, sub / kStageStride)), px(t.radiusNoticeOpen)};
        if (k == BannerKind::Charging || k == BannerKind::LowBattery) {
            // «Зарядка» — не баннер, а капсула (как у iPhone): по содержимому
            const float h = std::round(px(t.chargeHeight));
            return Shape{b ? 2.0f * std::round(chargeFit(*b) * 0.5f) : even(t.chargeWidth), h, h * 0.5f};
        }
        if (k == BannerKind::Shelf) {
            // Как «Положить на полку»: высота баннера, ширина — по подписям
            const float h = std::round(px(t.bannerHeight));
            return Shape{b ? 2.0f * std::round(trayFit(lang::tr(L"Полка"), b->text, true) * 0.5f) : even(t.cardWidth), h, h * 0.5f};
        }
        // Остальные — баннер одного размера
        return Shape{even(t.cardWidth), std::round(px(t.bannerHeight)), px(k == BannerKind::Notice ? t.radiusNotice : t.radiusBanner)};
    }
    case View::Expanded: {
        // Страница по содержимому; с шапкой — выше на неё. Ширина у всех страниц одна (cardWidth): переключатель в шапке не
        // уезжает из-под курсора при смене страницы, меняется только высота
        const Page page = (Page)sub;
        Shape ps = pageShape(page);
        const auto all = pages();
        if (all.size() >= 2) {
            float w = 0;
            for (Page p : all) w = std::max(w, pageShape(p).w);
            // Шапке нужно место: переключатель, «Очистить», промежуток
            const float clearW = std::ceil(textWidth(lang::trc(L"остров", L"Очистить"), t.clearText, DWRITE_FONT_WEIGHT_SEMI_BOLD, true)) + px(2) + 2 * px(t.clearPad);
            w = std::max(w, tabTrack(RectF{}, (float)all.size()).w + clearW + 2 * px(t.tabInset) + px(t.margin));
            ps.w = 2.0f * std::round(w * 0.5f);
        }
        if (headerFor(page)) ps.h += headerExtra();
        ps.radius = px(t.radiusExpanded);
        return ps;
    }
    }
    return Shape{};
}

Island::Shape Island::targetShape() const { return shapeFor(view_, sub_); }

Island::Shape Island::pageShape(Page page) const {
    const auto& t = env_.cfg->theme().island;
    auto even = [this](float v) { return 2.0f * std::round(px(v) * 0.5f); };
    switch (page) {
    // Все страницы — шириной cardWidth (как баннеры): полка с плитками сверх ширины прокручивается, длинные строки
    // уведомлений — с многоточием, как в баннере, из которого список раскрывается
    case Page::Media: return Shape{even(t.cardWidth), std::round(px(t.mediaHeight)), 0};
    case Page::Downloads:
        return Shape{even(t.cardWidth),std::round(px(t.contentTop+transferLine*std::clamp(transferCount(),1,transferRows)+t.notesBottom)),0};
    case Page::Shelf: return Shape{even(t.cardWidth), std::round(px(t.shelfHeight)), 0};
    case Page::Stopwatch: return Shape{even(t.cardWidth), std::round(px(t.timerHeight)), 0};
    case Page::Timer:
        // [M iOS 27] идёт — капсула timerHeight (угол карточки больше половины высоты — торцы полукругами); не идёт — карточка
        // с линейкой pickerHeight
        return Shape{even(t.cardWidth), std::round(px(timerTotal_ > 0 ? t.timerHeight : t.pickerHeight)), 0};
    case Page::Notices: {
        const int rows = std::clamp((int)history_.size(), 1, (int)t.notesRows);
        return Shape{even(t.cardWidth), std::round(px(t.contentTop + rows * t.notesRow + t.notesBottom)), 0};
    }
    }
    return Shape{};
}

bool Island::headerFor(Page page) const {
    // Страниц несколько — переключатель; у полки и уведомлений — «Очистить» и при одной странице
    return pages().size() >= 2 || page == Page::Shelf || page == Page::Notices || page==Page::Downloads;
}

float Island::headerExtra() const {
    const auto& t = env_.cfg->theme().island;
    return std::round(px(t.tabInset + t.tabHeight + t.headerGap - t.contentTop));
}

float Island::pageTop() const { return px(env_.cfg->theme().island.contentTop) + (float)header_.value() * headerExtra(); }

RectF Island::tabTrack(const RectF& s, float n) const {
    const auto& t = env_.cfg->theme().island;
    const float in = px(t.tabThumbInset);
    return RectF{s.x + px(t.tabInset), px(t.tabInset), n * px(t.tabSegment) + 2 * in, px(t.tabHeight)};
}

RectF Island::tabRect(const RectF& s, int i) const {
    const auto& t = env_.cfg->theme().island;
    const RectF tr = tabTrack(s, 0);
    const float in = px(t.tabThumbInset);
    return RectF{tr.x + in + i * px(t.tabSegment), tr.y + in, px(t.tabSegment), tr.h - 2 * in};
}

void Island::markSeen() {
    if (view_ == View::Expanded) unseen_ &= ~(1 << (int)page_);
}

void Island::showPage(Page p) {
    if (p == page_ || !hasPage(p)) return;
    page_ = p;
    selectClock(p);
    noticeScroll_ = 0;
    apply();
}

float Island::shapeProgress() const {
    // Доля пути от формы при смене цели к новой (по ширине и высоте — по отстающей); перелёт пружины считается «на месте»
    auto part = [](const Spring& s, float from) {
        const double total = std::abs(s.target() - from);
        if (total < 1.0) return 1.0f;
        return clamp01(1.0f - (float)(std::abs(s.target() - s.value()) / total));
    };
    return std::min(part(w_, shapeFrom_.w), part(h_, shapeFrom_.h));
}

RectF Island::shapeRect() const {
    const auto& t = env_.cfg->theme().island;
    const float squeeze = 1.0f - (1.0f - t.squeeze) * clamp01((float)press_.value());
    const float bump = (float)bump_.value(); // «толчок»: вырез на миг раздаётся и возвращается
    float gw = (float)w_.value(), gh = (float)h_.value();
    grownSize(view_, gw, gh);
    const float w = std::max(1.0f, (gw + px(t.hoverGrowWidth) * bump) * squeeze);
    const float h = std::max(0.0f, (gh + px(t.hoverGrowHeight) * bump + (float)std::min(0.0, swipeY_.value())) * squeeze);
    const float cx = centerX() + (float)swipeX_.value();
    return RectF{cx - w * 0.5f, 0, w, h};
}

void Island::grownSize(View v, float& w, float& h) const {
    // Капсула под курсором раздаётся на hoverGrow*, баннер — на долю bannerHoverGrow (на пружине наведения — с лёгким
    // перелётом): видно, что отзывается [04.11: «навёлся — ничего не происходит, непонятно»]
    const auto& t = env_.cfg->theme().island;
    const float hv = (float)hover_.value();
    if (v == View::Idle || v == View::Compact || v == View::Hud) {
        w += px(t.hoverGrowWidth) * clamp01(hv);
        h += px(t.hoverGrowHeight) * clamp01(hv);
    } else if (v == View::Banner) {
        const float k = bannerScale();
        w *= k;
        h *= k;
    }
}

float Island::bannerScale() const {
    // [пользователь 04.11, запись 14:24: росла только ширина — «расширяется влево и вправо, странно»] баннер под курсором — чуть
    // больше весь, во все стороны: форма от своей середины, содержимое тем же масштабом. Только у баннеров без кнопок
    // (уведомление, новая песня): стеклянные круги кнопок рисуются отдельно и не растут — у снимка экрана и загрузки значки
    // уезжали из своих кругов [M запись 04.11 14:40]
    const Banner* b = view_ == View::Banner ? bannerById(sub_) : nullptr;
    if (!b || (b->kind != BannerKind::Notice && b->kind != BannerKind::Track)) return 1.0f;
    if (sub_ / kStageStride > 0) return 1.0f; // раскрытое уведомление уже выросло — само по себе
    return 1.0f + env_.cfg->theme().island.bannerHoverGrow * std::max(0.0f, (float)hover_.value());
}

float Island::topGap() const { return std::round(px(env_.cfg->theme().island.capsuleGap)); }

float Island::activeH() const { return std::round(px(env_.cfg->theme().island.activeHeight)); }

float Island::shapeTop(float h) const {
    const float gap = topGap();
    if (gap <= 0) return 0;
    const float ch = std::round(px(env_.cfg->theme().island.compactHeight));
    // Баннер под курсором растёт от середины — и вверх, на половину прибавки (в зазор над ним)
    const float lift = std::min(gap - 1.0f, std::max(0.0f, (bannerScale() - 1.0f) * (float)h_.value() * 0.5f));
    return gap + std::max(0.0f, (ch - h) * 0.5f) - lift;
}

POINT Island::toScreen(float x, float y) const {
    const RECT c = contentRect();
    return POINT{c.left + (LONG)std::lround(x), c.top + (LONG)std::lround(y + topGap())};
}

RectF Island::designRect(const Layer& l) const {
    const RectF s = shapeRect();
    if (l.fluid) return RectF{s.x, 0, s.w, std::max(s.h, 1.0f)};
    return RectF{s.cx() - l.w * 0.5f, 0, l.w, l.h};
}

bool Island::testResting() const { return w_.resting() && h_.resting() && radius_.resting() && bubbleR_.resting() && bubbleX_.resting() && otherR_.resting() && otherX_.resting() && outerR_.resting(); }

float Island::testBubbleGoo() const { return (float)bubbleX_.value() / scale(); }

// ───────────────────────── активности ─────────────────────────

bool Island::mediaActive() const {
    const auto& t = env_.cfg->theme().island;
    if (!t.media) return false;
    const ULONGLONG now = GetTickCount64();
    const auto& mo = env_.cfg->motion().island;
    if (media_.has && media_.playing) return true;
    if (media_.has && mediaPausedAt_ && now - mediaPausedAt_ < ms(mo.pausedHold)) return true;
    if (!media_.has && mediaWasActive_ && mediaLostAt_ && now - mediaLostAt_ < ms(mo.goneDelay)) return true;
    return false;
}

double Island::timerRemaining() const {
    if (timerTotal_ <= 0) return 0;
    if (timerPaused_ >= 0) return timerPaused_;
    const ULONGLONG now = GetTickCount64();
    return now >= timerEnd_ ? 0 : (double)(timerEnd_ - now) / 1000.0;
}

double Island::stopwatchElapsed() const {
    if (testMode() && watchTestTime_>=0) return watchTestTime_;
    return stopwatchAcc_ + (stopwatchRunning_ ? std::chrono::duration<double>(std::chrono::steady_clock::now() - stopwatchStart_).count() : 0);
}

Island::Activities Island::activities() const {
    const auto& t = env_.cfg->theme().island;
    Activities a;
    const bool watchFirst = t.timer && stopwatchOn_ && preferredClock_==Act::Stopwatch;
    if (watchFirst) a.push_back(Act::Stopwatch);
    if (t.timer && timerTotal_ > 0) a.push_back(Act::Timer);
    if (t.timer && stopwatchOn_ && !watchFirst) a.push_back(Act::Stopwatch);
    if (shownDownloads() > 0) a.push_back(Act::Download);
    if (mediaActive()) a.push_back(Act::Media);
    const auto preferred=t.priority=="media"?Act::Media:t.priority=="download"?Act::Download:
        t.priority=="timer"?a[0]:Act::None;
    for (unsigned i=1;i<a.size();++i)
        if (a[i]==preferred) std::rotate(a.values.begin(),a.values.begin()+i,a.values.begin()+i+1);
    // Микрофон или камера — точка в вырезе. В простое «всегда» её рисует пустой вырез (Idle), рядом с другим событием — его
    // капсула (drawCompact); а в простое «при наведении» и «только события» выреза без событий нет вовсе — точки не было
    // [аудит 09.11]. Тогда — своей капсулой (privacyWidth), и только одна: «каплей» рядом с другим событием её не рисовать
    if (a.empty() && t.privacy && (privacy_.mic || privacy_.camera) && hiddenIdle()) a.push_back(Act::Privacy);
    return a;
}

Island::Act Island::primary() const {
    const auto a = activities();
    return a.empty() ? Act::None : a.front();
}

Island::Page Island::pageFor(Act a) const {
    switch (a) {
    case Act::Timer: return Page::Timer;
    case Act::Stopwatch: return Page::Stopwatch;
    case Act::Download: return Page::Downloads;
    case Act::Media: return Page::Media;
    default: break;
    }
    return hasPage(page_) ? page_ : Page::Media; // ничего не идёт — где остановились в прошлый раз
}

std::vector<Island::Page> Island::pages() const {
    const auto& t = env_.cfg->theme().island;
    std::vector<Page> out;
    if (t.media && media_.has) out.push_back(Page::Media);
    if (t.timer && (timerTotal_ > 0 || timerPicker_)) out.push_back(Page::Timer);
    if (t.timer && stopwatchOn_) out.push_back(Page::Stopwatch);
    if (t.shelf && (shelfAvailable() || shownDownloads() > 0)) out.push_back(Page::Shelf);
    if (t.downloads && transferCount()>0) out.push_back(Page::Downloads);
    if (t.notifications && !history_.empty()) out.push_back(Page::Notices);
    return out;
}

bool Island::hasPage(Page p) const {
    const auto ps = pages();
    return std::find(ps.begin(), ps.end(), p) != ps.end();
}

void Island::selectClock(Page page) {
    if (page==Page::Timer) preferredClock_=Act::Timer;
    if (page==Page::Stopwatch) preferredClock_=Act::Stopwatch;
}

void Island::openExpanded(Page preferred) {
    if (suppressed_) return; // над полноэкранной программой видна только подсказка — раскрывать некуда
    const auto ps = pages();
    if (ps.empty()) {
        bump(); // раскрывать нечего — вырез только отзывается
        return;
    }
    if (auto w=inputWindow()) {
        KillTimer(w, kTimerHover);
        KillTimer(w, kTimerLeave);
    }
    page_ = std::find(ps.begin(), ps.end(), preferred) != ps.end() ? preferred : ps.front();
    selectClock(page_);
    expanded_ = true;
    apply();
}

void Island::flipPage(int delta) {
    const auto ps = pages();
    auto it = std::find(ps.begin(), ps.end(), page_);
    if (ps.size() < 2 || it == ps.end()) return;
    const int i = std::clamp((int)(it - ps.begin()) + delta, 0, (int)ps.size() - 1);
    if (ps[i] == page_) {
        bump(); // дальше страниц нет — упирается
        return;
    }
    showPage(ps[i]);
}

void Island::bump() {
    if (reducedMotion()) return;
    bump_.setParams(env_.cfg->motion().island.bump);
    bump_.setVelocity(env_.cfg->motion().island.bumpKick); // толчок: пик ~0.75 «наведения» (≈6 pt вширь), пружина с отскоком сама вернёт к нулю
    invalidate();
}

bool Island::testOnTop() const {
    // Над островом нет строки меню (её окно — ниже окна ввода острова или его нет вовсе)
    HWND hit = const_cast<Island*>(this)->inputWindow();
    if (!hit) return false;
    for (HWND w = GetWindow(hit, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
        wchar_t cls[64]{};
        GetClassNameW(w, cls, (int)std::size(cls));
        if (wcscmp(cls, L"TahoeShell.MenuBar") == 0 && IsWindowVisible(w)) return false;
    }
    return true;
}

int Island::testVisibleLayers() const {
    int n = 0;
    for (const Layer& l : layers_) n += l.presence.value() > 0.05;
    return n;
}

bool Island::hiddenIdle() const {
    const auto& idle = env_.cfg->theme().island.idle;
    return idle == "hover" || idle == "events";
}

// ───────────────────────── состояние ─────────────────────────

Island::View Island::wantedView(int& sub) const {
    const auto& t = env_.cfg->theme().island;
    sub = 0;
    if (!t.enabled || !haveMonitor_) return View::None;
    // Снимок экрана — главнее всего, и над полноэкранной программой тоже (строка меню уехала, а снимать её можно)
    if (capture_.on || capture_.recording) {
        sub = capture_.recording ? 2 : 3; // запись — точка, время и «стоп»; иначе — плашка «вживую»
        return View::Capture;
    }
    if (suppressed_) {
        // Полноэкранная программа: строка меню и вырез ушли. Подсказки громкости, яркости, раскладки и Caps Lock — всё равно, на
        // время подсказки, как у острова iPhone над видео: индикаторы Windows заменены, и без них громкость в полноэкранном видео
        // менялась вслепую [M 03.11]
        if (hud_.on) {
            sub = (int)hud_.kind;
            return View::Hud;
        }
        // Уведомление — поверх игры или видео во весь экран, как у iPhone: окно острова фокус не берёт (WS_EX_NOACTIVATE,
        // SWP_NOACTIVATE), ввод игры не трогает. Раскрыть его над игрой нельзя (openExpanded), нажатие — откроет программу
        if (!banners_.empty() && overFullscreen(banners_.front().kind)) {
            sub = banners_.front().id + (noticeStageId_ == banners_.front().id ? noticeStage_ : 0) * kStageStride;
            return View::Banner;
        }
        return View::None;
    }
    if (dropping_) return View::Drop;
    if (expanded_) {
        sub = (int)page_;
        return View::Expanded;
    }
    if (hud_.on) {
        sub = (int)hud_.kind;
        return View::Hud;
    }
    if (!banners_.empty()) {
        sub = banners_.front().id + (noticeStageId_ == banners_.front().id ? noticeStage_ : 0) * kStageStride;
        return View::Banner;
    }
    if (auto active=primary(); active != Act::None) { sub=int(active); return View::Compact; }
    if (t.idle == "always" || (t.idle == "hover" && revealed_)) return View::Idle;
    return View::None;
}

void Island::apply(bool) {
    if (batchingNotices_) return;
    std::erase_if(banners_,[](const Banner& b){
        return b.kind==BannerKind::Device && !b.shown && GetTickCount64()-b.received>6000;
    });
    // Раскрытому — страница, которой есть что показать; нечего — сворачивается
    if (expanded_) {
        const auto ps = pages();
        if (ps.empty()) expanded_ = keyboard_ = false;
        else if (std::find(ps.begin(), ps.end(), page_) == ps.end()) {
            const auto other=page_==Page::Timer ? Page::Stopwatch : Page::Timer;
            const bool clock=page_==Page::Timer || page_==Page::Stopwatch;
            page_=clock && std::find(ps.begin(),ps.end(),other)!=ps.end()?other:ps.front();
            selectClock(page_);
        }
    }
    if (!expanded_) timerPicker_ = false;
    int sub = 0;
    const View v = wantedView(sub);
    const bool wasExpanded = view_ == View::Expanded;
    setView(v, sub);
    if (view_ == View::Expanded) {
        // Шапка: появилась вторая страница (или ушла) — содержимое опускается вместе с формой той же пружиной. Раскрылись только
        // что — сразу на месте (содержимое и так проявляется заново)
        const double want = headerFor(page_) ? 1.0 : 0.0;
        const auto& mo = env_.cfg->motion().island;
        if (!wasExpanded) {
            header_.snap(want);
            // Раскрылись — прокрутка сразу на месте (содержимое и так проявляется заново)
            shelfScrollShown_.snap(shelfScroll_);
            noticeScrollShown_.snap(noticeScroll_);
        }
        else if (header_.target() != want) header_.setTarget(want, spring(mo.open));
        // «Таблетка» переключателя — к открытой странице; раскрылись только что — сразу там
        const auto ps = pages();
        const auto at = std::find(ps.begin(), ps.end(), page_);
        const double index = at == ps.end() ? 0.0 : (double)(at - ps.begin());
        if (!wasExpanded || headerShow_.value() < 0.05) {
            tabX_.snap(index);
            tabN_.snap((double)ps.size());
        } else {
            if (tabX_.target() != index) tabX_.setTarget(index, spring(mo.tab));
            if (tabN_.target() != (double)ps.size()) tabN_.setTarget((double)ps.size(), spring(mo.tab));
        }
        markSeen();
    }
    shelfLayout();
    noticeLayout();
    retarget();
    updateHit();
    updateGap();
    syncSpectrum();
    syncTimers();
    updateEdge();
    setTitleForAccessibility();
    if (HWND hit = inputWindow(); hit && view_ != View::None) SetTimer(hit, kTimerVerify, kVerifyMs, nullptr);
    invalidate();
}

bool Island::ownsScreenPoint(POINT p) {
    HWND hit = inputWindow();
    if (edge_ && IsWindowVisible(edge_)) {
        RECT r{};
        if (GetWindowRect(edge_, &r) && PtInRect(&r, p)) {
            if (hit) SetTimer(hit, kTimerRaise, 1, nullptr); // строка над полосой — z-порядок сбит: поднять
            return true;
        }
    }
    if (!hit || !isOpen() || !IsWindowVisible(hit)) return false;
    RECT wr{};
    if (!GetWindowRect(hit, &wr) || !PtInRect(&wr, p)) return false;
    // Ровно то, что ловит окно ввода: его форма (SetWindowRgn)
    HRGN rgn = CreateRectRgn(0, 0, 0, 0);
    const int kind = GetWindowRgn(hit, rgn);
    const bool inside = kind != ERROR && kind != NULLREGION && PtInRegion(rgn, p.x - wr.left, p.y - wr.top);
    DeleteObject(rgn);
    if (inside) SetTimer(hit, kTimerRaise, 1, nullptr);
    return inside;
}

void Island::keepOnTop(const char* why) {
    const bool edge = edge_ && IsWindowVisible(edge_);
    if (!isOpen() && !edge) return;
    raise(); // визуальное окно, затем окно ввода — над ним
    if (edge) SetWindowPos(edge_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    TLOG("island: raised (%s)", why);
}

void Island::verifyReachable() {
    HWND hit = inputWindow();
    if (!hit || !isOpen() || view_ == View::None || !IsWindowVisible(hit)) return;
    const RECT c = contentRect();
    const RectF s = shapeRect();
    if (s.h < 4) return;
    const LONG y0 = c.top + (LONG)shapeTop(s.h);
    RECT shape{c.left + (LONG)s.x, y0, c.left + (LONG)s.right(), y0 + (LONG)s.h};
    // Журнал: форма окна ввода — при каждой перемене (а не в каждом кадре анимации)
    char line[160];
    snprintf(line, sizeof(line), "view %d.%d hit %ldx%ld at %ld,%ld", (int)view_, sub_, shape.right - shape.left, shape.bottom - shape.top, shape.left,
             shape.top);
    if (hitLog_ != line) {
        hitLog_ = line;
        TLOG("island: %s", line);
    }
    // Кто лежит над островом там, где его форма: свои меню и панели — можно (их открыли поверх), строка меню и чужие
    // окна «поверх всех» — нет
    for (HWND w = GetWindow(hit, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
        if (w == visualWindow() || w == edge_ || !IsWindowVisible(w)) continue;
        const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
        if (ex & WS_EX_TRANSPARENT) continue; // мышь проходит сквозь
        RECT r{}, both{};
        if (!GetWindowRect(w, &r) || !IntersectRect(&both, &r, &shape)) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        wchar_t cls[64]{};
        GetClassNameW(w, cls, (int)std::size(cls));
        if (pid == GetCurrentProcessId() && wcscmp(cls, L"TahoeShell.MenuBar") != 0) continue;
        TLOG("island: covered by %ls (pid %lu) — raising", cls, pid);
        keepOnTop("covered");
        break;
    }
}

void Island::place() {
    if (!haveMonitor_) return;
    prepareFor(monitor_);
    // Measurements and scrolling are in physical pixels. Keep the same item
    // in view when changing display, OS DPI, or island size.
    const auto nextScale=px(1);
    if(std::abs(nextScale-layoutScale_)>.0001f) {
        const auto& t=env_.cfg->theme().island;
        const float factor=layoutScale_>0?nextScale/layoutScale_:1.f;
        layoutScale_=nextScale;
        textCache_.clear();widthCache_.clear();nameCache_.clear();marqueeCache_.clear();
        ++layoutGen_;
        const auto count=static_cast<float>(shelf_.size()+shownDownloads());
        const auto width=count*px(t.tile)+std::max(0.f,count-1)*px(t.tileGap);
        shelfScroll_=std::clamp(shelfScroll_*factor,0.f,std::max(0.f,width-pageShape(Page::Shelf).w+2*px(t.margin)));
        noticeScroll_=std::clamp(noticeScroll_*factor,0.f,std::max(0.f,float(history_.size())-t.notesRows)*px(t.notesRow));
        shelfScrollShown_.snap(shelfScroll_);
        noticeScrollShown_.snap(noticeScroll_);
        pressed_=hot_=pressGlass_={};
        rulerDrag_=false;btnPress_.snap(0);
    }
    const int W = (int)contentW(), H = (int)contentH();
    const LONG left = monitor_.rect.left + ((monitor_.rect.right - monitor_.rect.left) - W) / 2;
    // Рабочий стол под окном — только пока открыта плашка снимка «вживую»: её окошко цвета — стекло над ним. В остальное
    // время фон не нужен (стекло острова — над чёрным), и остров не перерисовывается от каждого кадра рабочего стола
    liveBackdrop_ = capture_.on && capture_.live;
    Backdrop* bd = liveBackdrop_ && backdropFor ? backdropFor(monitor_.handle) : nullptr;
    // Пока окно встаёт на место, отклик рабочего стола будит кадр и под замёрзшим экраном (backdropChanged): иначе окно
    // могло показаться на кадр чёрным, ещё не нарисованным [flicker-scan 05.11, 1 из 4 прогонов]
    placing_ = true;
    show(RECT{left, monitor_.rect.top, left + W, monitor_.rect.top + H}, monitor_, bd);
    placing_ = false;
}

void Island::setView(View v, int sub) {
    if (v == view_ && sub == sub_) return;
    const View was = view_;
    if (pressed_.kind==Hit::Button || pressed_.kind==Hit::Tab || pressed_.kind==Hit::Preset || pressed_.kind==Hit::Ruler) {
        pressed_=pressGlass_=Hit{};
        rulerDrag_=false;
        btnPress_.snap(0);
    }
    if (isOpen() && (capture_.on && capture_.live) != liveBackdrop_) place(); // рабочий стол под окном — только плашке «вживую»
    if (v != View::None && !isOpen()) {
        // Вырез появляется: монитор (с курсором — если так настроено), окно на месте, форма — из-за края экрана
        monitor_ = targetMonitor();
        place();
        const Shape from = shapeFor(View::None, 0);
        w_.snap(from.w);
        h_.snap(0);
        radius_.snap(from.radius);
        magnet_.snap(0);
        swipeX_.snap(0);
        swipeY_.snap(0);
        bubbleR_.snap(0);
        bubbleX_.snap(0);
        otherR_.snap(0);otherX_.snap(0);outerR_.snap(0);
        shapeFrom_ = Shape{from.w, 0, from.radius};
        pendingWait_ = -1;
        layers_.clear();
        raise();
    }
    // Над полноэкранной игрой: она сама «поверх всех» и могла встать выше острова, пока его не было видно
    if (v == View::Banner && was != View::Banner && suppressed_) keepOnTop("banner over fullscreen");
    // Баннер: его время идёт, только пока его видно (подсказка громкости или раскрытый остров его заслоняют)
    if (was == View::Banner && v != View::Banner) bannerVisible(false);
    view_ = v;
    sub_ = sub;
    if(v!=View::Expanded || sub!=int(Page::Downloads)) transferFocus_=0;
    if (v == View::Banner) bannerVisible(true);
    if (v == View::Expanded && (Page)sub == Page::Shelf) shelfRefresh();
    const auto& mo = env_.cfg->motion().island;
    // Содержимое: у прежних видов цель — уйти; новое проявится в tickContent, когда прежние уйдут и форма пройдёт
    // revealAt пути. Тот же вид, не успевший уйти, возвращается с того места, где был
    for (Layer& l : layers_)
        if (!l.leaving && !(l.view == v && l.sub == sub)) {
            l.leaving = true;
            l.presence.setTarget(0, spring(mo.contentOut));
        }
    if (v != View::None) {
        auto it = std::find_if(layers_.begin(), layers_.end(), [&](const Layer& l) { return l.view == v && l.sub == sub; });
        if (it != layers_.end()) {
            it->leaving = false;
            it->delay = 0;
            Layer l = std::move(*it);
            layers_.erase(it);
            layers_.push_back(std::move(l));
        } else {
            Layer l;
            l.view = v;
            l.sub = sub;
            l.presence.setEpsilon(0.002);
            const Shape s = shapeFor(v, sub);
            l.w = s.w;
            l.h = s.h;
            layers_.push_back(std::move(l));
        }
    }
    if (was == View::None && v != View::None) TLOG("island: shown (%d)", (int)v);
}

void Island::retarget() {
    const auto& mo = env_.cfg->motion().island;
    const auto& t = env_.cfg->theme().island;
    const Shape s = targetShape();
    // Тот же вид на экране сменил размер (плитка на полке, строка уведомлений): его раскладка дальше — по форме
    if (!layers_.empty()) {
        Layer& top = layers_.back();
        if (!top.leaving && top.view == view_ && top.sub == sub_ && top.presence.value() > 0.05 && (std::abs(top.w - s.w) > 0.5f || std::abs(top.h - s.h) > 0.5f)) {
            top.fluid = true;
            top.w = s.w;
            top.h = s.h;
        }
    }
    const bool appear = h_.value() < 0.5 && s.h > 0;
    const bool growing = s.w * std::max(s.h, 1.0f) > (float)(w_.target() * std::max(h_.target(), 1.0));
    // Отложенное сворачивание — тоже цель формы: сравниваем с ним. Иначе баннер того же размера, пришедший, пока прежний
    // уходил (сворачивание ждёт его содержимое), «ничего не менял» — и форма потом всё равно сжималась до простой
    // капсулы с баннером внутри (самопроверка: «view 4.24 hit 95x24»)
    const Shape aim = pendingWait_ >= 0 ? pendingShape_ : Shape{(float)w_.target(), (float)h_.target(), (float)radius_.target()};
    const bool changed = s.w != aim.w || s.h != aim.h || s.radius != aim.radius;
    // Тот же вид сменил размер на месте (другой язык, плитка на полке, строка уведомлений, шапка страниц) — пружиной раскрытия в
    // обе стороны: «сворачивание» (0.47) — для ухода вида, а сжатие на 6 pt им тянулось треть секунды, и содержимое плыло
    // Смена страницы раскрытого (вкладкой, колесом, клавишами) — тоже «на месте»: карточка уже открыта, меняется только её
    // высота, и сворачиванию ждать уходящую страницу незачем
    // Капсула той же высоты сменила содержимое (музыка → громкость, раскладка → музыка) — тоже на месте [M живая запись 03.11:
    // Alt+Shift при музыке — 0.1 с пустой капсулы, чёткое имя языка только через 0.3 с после нажатия: сжатие шло пружиной
    // сворачивания, а подсказка ждала половину его пути]
    // Пустой вырез — тоже капсула: громкость и язык из него — сразу, без ожидания, пока «уйдёт» невидимое [аудит 05.11]
    auto capsule = [](View v) { return v == View::Idle || v == View::Compact || v == View::Hud; };
    const bool swap = capsule(view_) && capsule(shapeView_) && (view_ != shapeView_ || sub_ != shapeSub_);
    if (swap) capsuleSwap_ = true;
    else if (view_ != shapeView_ || sub_ != shapeSub_) capsuleSwap_ = false;
    // Обложка — сквозь смену капсулы с музыкой и плеера (в обе стороны); другая смена — без неё
    if (view_ != shapeView_ || sub_ != shapeSub_) {
        const bool fromMedia = shapeView_ == View::Banner ? shapeTrack_ : heroMedia(shapeView_, shapeSub_);
        heroPair_ = heroMedia(view_, sub_) && fromMedia && view_ != shapeView_;
        heroFrom_ = shapeView_;
        heroFromSub_ = shapeSub_;
        heroFromShape_ = aim;
        // Под курсором прежний вид был подросшим (капсула, баннер): у нового подроста нет — форма едет с того размера, что на
        // экране [M запись 04.11 14:06: баннер в начале раскрытия сжимался на свои 3 % и только потом рос]
        float w0 = (float)w_.value(), h0 = (float)h_.value(), w1 = w0, h1 = h0;
        const Banner* was = shapeView_ == View::Banner ? bannerById(shapeSub_) : nullptr;
        heroScale_ = was && (was->kind == BannerKind::Notice || was->kind == BannerKind::Track) ? 1.0f + t.bannerHoverGrow * std::max(0.0f, (float)hover_.value()) : 1.0f;
        if (shapeView_ == View::Banner) w0 *= heroScale_, h0 *= heroScale_;
        else grownSize(shapeView_, w0, h0);
        grownSize(view_, w1, h1);
        if (std::abs(w0 - w1) > 0.25f || std::abs(h0 - h1) > 0.25f) {
            const double vw = w_.velocity(), vh = h_.velocity();
            w_.snap(w_.value() + (w0 - w1));
            h_.snap(h_.value() + (h0 - h1));
            w_.setVelocity(vw);
            h_.setVelocity(vh);
        }
        // Баннер уведомления → список: его содержимое едет в свою строку
        heroNotice_ = false;
        const Banner* from = shapeView_ == View::Banner ? bannerById(shapeSub_) : nullptr;
        if (from && from->kind == BannerKind::Notice && view_ == View::Expanded && (Page)sub_ == Page::Notices) {
            for (size_t i = 0; i < history_.size() && i < (size_t)t.notesRows; ++i)
                if (history_[i].n.id == from->notice.id) {
                    heroNotice_ = true;
                    heroRow_ = (int)i;
                    heroNote_ = from->notice;
                }
        }
    }
    shapeTrack_ = view_ == View::Banner && heroMedia(view_, sub_);
    const bool inPlace = (view_ == shapeView_ && (sub_ == shapeSub_ || view_ == View::Expanded) && view_ != View::None) || swap;
    shapeView_ = view_;
    shapeSub_ = sub_;
    const SpringParams& sp = spring(view_ == View::None ? mo.vanish : appear ? mo.appear : growing || inPlace ? mo.open : mo.close);
    // Уходящее содержимое ещё видно? Тогда сворачивание формы ждёт его (содержимое уходит первым)
    float leavingMax = 0;
    for (const Layer& l : layers_)
        if (l.leaving) leavingMax = std::max(leavingMax, (float)l.presence.value());
    if (changed && !growing && !appear && !inPlace && view_ != View::None && leavingMax > mo.collapseAt && !reducedMotion()) {
        pendingShape_ = s;
        if (pendingWait_ < 0) pendingWait_ = 0;
    } else if (changed) {
        // Одна форма: ширина, высота и радиус — к одной цели одной пружиной, с нынешних места и скорости
        pendingWait_ = -1;
        shapeFrom_ = Shape{(float)w_.value(), (float)h_.value(), (float)radius_.value()};
        w_.setTarget(s.w, sp);
        h_.setTarget(s.h, sp);
        radius_.setTarget(s.radius, sp);
    }
    // Вторая активность — «каплей» справа от выреза
    const auto acts = activities();
    const bool split = t.split && view_ == View::Compact && acts.size() >= 2;
    const float r = activeH() * 0.5f;
    bubbleR_.setTarget(split ? r : 0, spring(mo.bubble));
    bubbleX_.setTarget(split ? px(t.bubbleGap) + r : 0, spring(mo.bubble));
    const bool third=split && t.showThird && acts.size()>2;
    otherX_.setTarget(third?px(t.bubbleGap)+r:0,spring(mo.bubble));
    otherR_.setTarget(third?r:0,spring(mo.bubble));
    outerR_.setTarget(third && acts.size()>3?r:0,spring(mo.bubble));
    if (!dropping_) magnet_.setTarget(0, spring(mo.magnet));
    if (view_ != View::Banner) {
        swipeX_.setTarget(0, spring(mo.close));
        swipeY_.setTarget(0, spring(mo.close));
    }
}

RectF Island::satellite(unsigned side) const {
    // One geometry for shader, hit testing and icons. Never grow a button through
    // the body or beyond the reserved compact strip, even on reversed springs.
    const auto s=shapeRect();
    if (s.h<1 || side>2) return {};
    const auto& t=env_.cfg->theme().island;
    const float full=activeH()*.5f;
    const float sep=std::max(px(2),px(t.bubbleGap));
    const bool left=side==1;
    const auto r1=std::clamp(float(left?otherR_.value():bubbleR_.value()),0.f,full);
    const float radius=side==2?std::clamp(float(outerR_.value()),0.f,r1):r1;
    const float gap=std::clamp(float(left?otherX_.value():bubbleX_.value())-r1,sep*.35f,sep);
    float edge=left?s.x:s.right();
    if (side==2) edge+=gap+2*r1;
    const float half=px(t.compactWidth+t.hoverGrowWidth*2)*.5f+(2*full+sep)*(side==2?2:1);
    const float available=std::min(half,left?centerX():placedWidth()-centerX())-std::abs(edge-centerX())-gap;
    const float r=std::max(0.f,std::min({radius,available*.5f,s.h*.5f}));
    const float cx=edge+(left?-1.f:1.f)*(gap+r);
    const float cy=std::min(s.h,activeH())*.5f;
    return {cx-r,cy-r,r*2,r*2};
}

void Island::updateHit() { updateHitRegion(); }

std::vector<RECT> Island::hitRects() {
    std::vector<RECT> out;
    if (view_ == View::None || !isOpen()) return out;
    const RectF s = shapeRect();
    if (s.h < 2) return out;
    // Скруглённые углы — двумя прямоугольниками: углы почти не ловят нажатий мимо формы. Отдельная форма («Остров 2.0») —
    // со своим верхом (shapeTop) и скруглена сверху тоже; вырез — от верха экрана, скруглён только снизу
    const float r = std::min((float)radius_.value(), s.h * 0.5f) * 0.3f;
    const float y0 = shapeTop(s.h), y1 = y0 + s.h;
    const bool detached = topGap() > 0;
    out.push_back(RECT{(LONG)std::floor(s.x), (LONG)std::floor(detached ? y0 + r : y0), (LONG)std::ceil(s.right()), (LONG)std::ceil(y1 - r)});
    out.push_back(RECT{(LONG)std::floor(s.x + r), (LONG)std::floor(y0), (LONG)std::ceil(s.right() - r), (LONG)std::ceil(y1)});
    for (unsigned side=0;side<3;++side) {
        const auto b=satellite(side);
        if (b.w>4 && view_==View::Compact)
            out.push_back(RECT{LONG(std::floor(b.x)),LONG(std::floor(b.y+topGap())),LONG(std::ceil(b.right())),LONG(std::ceil(b.bottom()+topGap()))});
    }
    for (const RECT& hit : livePopHitRects()) out.push_back(hit); // окошко плашки «вживую» — под островом
    return out;
}

void Island::updateGap() {
    const auto& t = env_.cfg->theme().island;
    float gap = 0;
    if (view_ != View::None) {
        const Act a = primary();
        gap = px((a != Act::None ? (a == Act::Privacy ? t.privacyWidth : t.compactWidth) : t.idleWidth) + t.gapPadding * 2);
        const unsigned count=activities().size();
        if (t.split && count>=2) gap+=2*(activeH()+std::max(px(2),px(t.bubbleGap)))*(count>=4 && t.showThird?2:1);
        // Reflow once per state change. Keep menu icons outside a clock card while it opens.
        if (view_==View::Expanded && (page_==Page::Timer || page_==Page::Stopwatch))
            gap=std::max(gap,targetShape().w+2*px(t.gapPadding));
    }
    if (gap == gap_ && monitor_.handle == gapMonitor_) return;
    if (gapMonitor_ && gapMonitor_ != monitor_.handle && onGapChanged) onGapChanged(gapMonitor_, 0);
    gap_ = gap;
    gapMonitor_ = monitor_.handle;
    if (onGapChanged) onGapChanged(monitor_.handle, gap);
}

void Island::syncSpectrum() {
    // Захват звука — только пока волна на экране: капсула с музыкой, страница плеера, баннер новой песни (drawCompact,
    // drawMediaPage). Прежде — при любом виде, пока играет музыка: под таймером, полкой, уведомлениями остров перерисовывался
    // 60 раз в секунду впустую [аудит 09.11]. Все эти перемены (вид, страница, главная активность, баннер) идут через apply()
    bool shown = false;
    switch (view_) {
    case View::Compact: shown = primary() == Act::Media; break;
    case View::Expanded: shown = (Page)sub_ == Page::Media; break;
    case View::Banner: {
        const Banner* b = bannerById(sub_);
        shown = b && b->kind == BannerKind::Track;
        break;
    }
    default: break;
    }
    if (svc_.spectrum) svc_.spectrum->setActive(!testMedia_ && shown && media_.playing && env_.cfg->theme().island.media);
}

bool Island::watchAnimating() const {
    return stopwatchRunning_ && view_==View::Expanded && page_==Page::Stopwatch && !reducedMotion();
}

void Island::syncTimers() {
    HWND hit = inputWindow();
    if (!hit) return;
    // Часы на виду (таймер, секундомер, время трека, загрузка) — обновлять раз в progressTick; иначе — никаких кадров
    const bool watching=stopwatchRunning_ && view_==View::Expanded && page_==Page::Stopwatch;
    const bool ticking=timerTotal_>0 && timerPaused_<0 &&
        ((view_==View::Expanded && page_==Page::Timer) || (view_==View::Compact && primary()==Act::Timer));
    const bool clock=view_!=View::None && (ticking || (watching && reducedMotion()) ||
        (view_==View::Compact && stopwatchRunning_ && primary()==Act::Stopwatch) ||
        (view_==View::Expanded && page_==Page::Media && media_.playing) || !downloads_.empty());
    if (clock) SetTimer(hit,kTimerTick,watching && reducedMotion()?50:ms(env_.cfg->motion().island.progressTick),nullptr);
    else KillTimer(hit, kTimerTick);
    if (spinVisible()) SetTimer(hit,kTimerTransfer,33,nullptr);
    else KillTimer(hit,kTimerTransfer);
}

MonitorInfo Island::targetMonitor() const {
    if (env_.cfg->theme().island.monitor == "cursor" && cursorMonitor && monitorInfo) {
        const MonitorInfo m = monitorInfo(cursorMonitor());
        if (m.handle) return m;
    }
    return home_;
}

void Island::setMonitor(const MonitorInfo& monitor) {
    home_ = monitor;
    haveMonitor_ = true;
    const MonitorInfo want = isOpen() ? (env_.cfg->theme().island.monitor == "cursor" ? monitor_ : home_) : home_;
    // Монитор, на котором остров, пропал или сменился — пересчитываем по тому, что есть сейчас
    MonitorInfo next = want;
    if (monitorInfo && want.handle && !monitorInfo(want.handle).handle) next = home_;
    else if (monitorInfo && want.handle) next = monitorInfo(want.handle);
    const bool moved = monitor_.handle == nullptr || next.handle != monitor_.handle || !EqualRect(&next.rect, &monitor_.rect) || next.scale != monitor_.scale;
    monitor_ = next;
    if (moved && shelfPad_.isOpen()) dismissShelfPad();
    if (moved && isOpen()) {
        place();
        layers_.clear();
        const Shape s = targetShape();
        w_.snap(s.w);
        h_.snap(s.h);
        radius_.snap(s.radius);
        sub_ = -12345; // слой содержимого — заново
    }
    if (svc_.media && !testMedia_ && !media_.has) {
        MediaState m = svc_.media->stateWithArt(artSerial_);
        const bool usable = m.has && !m.title.empty();
        if (m.artworkSerial != artSerial_) {
            artSerial_ = m.artworkSerial;
            art_ = m.artPixels.empty() ? nullptr : bitmap(m.artPixels, m.artSide, m.artSide);
            setArtTints(m);
        }
        m.artPixels.clear();
        m.has = usable;
        media_ = std::move(m); // первая песня после запуска — без баннера «новая песня»
        mediaWasActive_ = media_.has && media_.playing;
    }
    updateEdge();
    apply();
}

void Island::setSuppressed(bool on) {
    on = on || testFullscreen_;
    if (on == suppressed_) return;
    suppressed_ = on;
    if (on) {
        dismissShelfPad();
        expanded_ = keyboard_ = dropping_ = false;
        // Над игрой — только уведомления, таймер, батарея и снимок. Остальное (новая песня, загрузка, зарядка) не копится
        // до выхода из игры: тогда оно уже не новость, а пачка устаревших баннеров подряд
        std::erase_if(banners_, [](const Banner& b) { return !overFullscreen(b.kind); });
    }
    apply();
    if (!on) flushMissed();
}

bool Island::overFullscreen(BannerKind k) {
    return k == BannerKind::Notice || k == BannerKind::TimerDone || k == BannerKind::LowBattery || k == BannerKind::Screenshot;
}

void Island::setArtTints(const MediaState& m) {
    // [M iOS 27, IMG_3028] волна — сверху цвет верха обложки, снизу — её низа; обложка бесцветная — белый сверху, серый снизу
    tint_ = D2D1::ColorF(m.artTint[0], m.artTint[1], m.artTint[2], 1);
    tint2_ = D2D1::ColorF(m.artTint[0] * 0.6f, m.artTint[1] * 0.6f, m.artTint[2] * 0.6f, 1);
    if (m.artPixels.empty() || m.artSide < 2 || m.artPixels.size() < (size_t)m.artSide * m.artSide * 4) return;
    const size_t half = (size_t)m.artSide * 4 * (m.artSide / 2);
    const std::vector<uint8_t> top(m.artPixels.begin(), m.artPixels.begin() + half), bottom(m.artPixels.begin() + half, m.artPixels.end());
    float a[3] = {1, 1, 1}, b[3] = {1, 1, 1};
    mediaArtTint(top, a);
    mediaArtTint(bottom, b);
    auto white = [](const float c[3]) { return c[0] >= 0.999f && c[1] >= 0.999f && c[2] >= 0.999f; };
    const bool aw = white(a), bw = white(b);
    if (aw && bw) {
        tint_ = D2D1::ColorF(0.95f, 0.95f, 0.95f, 1);
        tint2_ = D2D1::ColorF(0.5f, 0.5f, 0.52f, 1);
    } else {
        const float* t0 = aw ? b : a;
        const float* t1 = bw ? a : b;
        const float k = bw ? 0.6f : 1.0f; // низ бесцветный — тот же цвет, темнее
        tint_ = D2D1::ColorF(t0[0], t0[1], t0[2], 1);
        tint2_ = D2D1::ColorF(t1[0] * k, t1[1] * k, t1[2] * k, 1);
    }
}

void Island::trackSwap(const std::wstring& title, const std::wstring& artist) {
    // Плеер на виду — прежние подписи тают, новые проявляются (пружиной смены обложки); не на виду — сразу новые
    // На виду — плеер или баннер новой песни (меняется на месте, когда песни листают подряд)
    const bool shown = (view_ == View::Expanded && page_ == Page::Media) ||
                       (view_ == View::Banner && !banners_.empty() && banners_.front().kind == BannerKind::Track && banners_.front().visibleSince);
    titleSwap_.setEpsilon(0.002);
    if (!shown) {
        prevTitle_ = title;
        prevArtist_ = artist;
        titleSwap_.snap(1);
        return;
    }
    // Смена ещё идёт, а новая подпись не проявилась (листают подряд): уходит та, что на виду, — прежняя, своим ходом.
    // [аудит 05.11] Иначе невиданная промежуточная песня вспыхивала на кадр во всю яркость
    const auto& t = env_.cfg->theme().island;
    if (titleSwap_.value() < 1.0 && !titleSwap_.resting() && titleSwap_.value() < t.titleSwapIn) {
        invalidate();
        return;
    }
    prevTitle_ = title;
    prevArtist_ = artist;
    titleSwap_.snap(0);
    titleSwap_.setTarget(1, spring(env_.cfg->motion().island.artFade));
    invalidate();
}

bool Island::heroMedia(View v, int sub) const {
    if (v == View::Banner) {
        const Banner* b = bannerById(sub);
        return b && b->kind == BannerKind::Track;
    }
    return (v == View::Compact && (Act)sub == Act::Media) || (v == View::Expanded && (Page)sub == Page::Media && media_.has);
}

void Island::configChanged() {
    resetDownloads(false);
    syncShelf();
    if(focus::active(env_.cfg->theme().island.focusUntil)) clearSystemEvents();
    const auto& prefs = env_.cfg->theme().island;
    if (!prefs.enabled || !prefs.notifications) clearNotifications();
    else {
        if (focus::active(prefs.focusUntil)) silenceNotices(true);
        if (!prefs.notifyPreview) {
            noticePrevTitle_.clear();
            noticePrevBody_.clear();
            noticeSwap_.snap(1);
        }
    }
    textCache_.clear();
    widthCache_.clear();
    ++layoutGen_;
    marqueeCache_.clear();
    nameCache_.clear();
    iconCache_.clear();
    iconUsed_.clear();
    iconWait_.clear();
    iconTile_.clear();
    logoWait_.clear();
    photoCache_.clear();
    pictureCache_.clear();
    for (auto& it : shelf_) it.icon.Reset();
    for (auto& r : history_) r.icon.Reset();
    // «Монитор: основной» — остров возвращается на основной, даже если до этого был на мониторе курсора
    if (haveMonitor_ && env_.cfg->theme().island.monitor != "cursor") monitor_ = home_;
    if (isOpen()) {
        place();
        layers_.clear();
        sub_ = -12345; // слой содержимого — заново, по новым размерам
    }
    updateEdge();
    apply();
}

// ───────────────────────── кадры ─────────────────────────

bool Island::tickContent(double dt) {
    const auto& mo = env_.cfg->motion().island;
    bool anim = false;
    // Сворачивание ждёт уходящее содержимое: прозрачнее collapseAt — форма поехала (не дольше collapseMax)
    if (pendingWait_ >= 0) {
        pendingWait_ += dt;
        float leavingMax = 0;
        for (const Layer& l : layers_)
            if (l.leaving) leavingMax = std::max(leavingMax, (float)l.presence.value());
        if (leavingMax <= mo.collapseAt || pendingWait_ >= mo.collapseMax) {
            pendingWait_ = -1;
            const SpringParams& sp = spring(mo.close);
            shapeFrom_ = Shape{(float)w_.value(), (float)h_.value(), (float)radius_.value()};
            w_.setTarget(pendingShape_.w, sp);
            h_.setTarget(pendingShape_.h, sp);
            radius_.setTarget(pendingShape_.radius, sp);
        }
        anim = true;
    }
    for (Spring* s : {&w_, &h_, &radius_, &hover_, &press_, &magnet_, &swipeX_, &swipeY_, &bubbleR_, &bubbleX_, &otherR_, &otherX_, &outerR_, &seekGrow_, &artFade_, &hudLevel_, &bump_,
                      &btnPress_, &hudOld_, &hudNew_, &titleSwap_, &noticeSwap_})
        anim |= s->step(dt);
    for (auto& g : hotGlow_) anim |= g.step(dt);
    {
        // Кнопки плеера серые, только если «нельзя» держится buttonOffDelay: при смене трека программа на миг их выключает
        const auto& t = env_.cfg->theme().island;
        const bool can[3] = {!media_.has || media_.canPrevious, true, !media_.has || media_.canNext};
        const ULONGLONG now = GetTickCount64();
        for (int i = 0; i < 3; ++i) {
            if (can[i]) ctlOffAt_[i] = 0;
            else if (!ctlOffAt_[i]) ctlOffAt_[i] = now;
            const bool off = ctlOffAt_[i] && (double)(now - ctlOffAt_[i]) >= mo.buttonOffDelay * 1000.0;
            const double want = off ? t.disabledAlpha : 1.0;
            if (ctlAlpha_[i].target() != want) ctlAlpha_[i].setTarget(want, spring(mo.hover));
            anim |= ctlAlpha_[i].step(dt);
            // Дождаться и показать серую — таймером, а не кадрами подряд [аудит 05.11]
            if (ctlOffAt_[i] && !off && view_ == View::Expanded)
                SetTimer(inputWindow(), kTimerCtlOff, (UINT)std::max<LONGLONG>(1, (LONGLONG)(mo.buttonOffDelay * 1000.0) - (LONGLONG)(now - ctlOffAt_[i])) + 5, nullptr);
        }
    }
    for (size_t i = 0; i < shelf_.size(); ++i) {
        ShelfItem& it = shelf_[i];
        anim |= it.appear.step(dt);
        // Наведение — пружиной, как у остальных кнопок острова [аудит 05.11: подложка и «×» включались в кадр]
        const double want = (hot_.kind == Hit::Tile || hot_.kind == Hit::TileClose) && hot_.index == (int)i ? 1.0 : 0.0;
        if (it.hover.target() != want) it.hover.setTarget(want, spring(mo.hover));
        anim |= it.hover.step(dt);
    }
    anim |= tickDownloadTiles(dt);
    // Уходящие плитки и строки тают и удаляются
    for (auto& g : shelfGhosts_) anim |= g.fade.step(dt);
    for (auto& g : rowGhosts_) anim |= g.fade.step(dt);
    std::erase_if(shelfGhosts_, [](const ShelfGhost& g) { return g.fade.value() < 0.01; });
    std::erase_if(rowGhosts_, [](const RowGhost& g) { return g.fade.value() < 0.01; });
    for (size_t i = 0; i < history_.size(); ++i) {
        NoticeRow& row = history_[i];
        const double want = (hot_.kind == Hit::Row || hot_.kind == Hit::RowClose) && hot_.index == (int)i ? 1.0 : 0.0;
        if (row.hover.target() != want) row.hover.setTarget(want, spring(mo.hover));
        anim |= row.hover.step(dt);
    }
    // Содержимое — одно за раз: новый слой проявляется, когда остальные прозрачнее contentGone и форма прошла revealAt
    // пути (или уже на месте). Вернувшийся вид, пока виден другой, сначала тоже уходит — двух видов вместе не бывает
    // Смена страницы в открытой карточке (шапка на месте) — новая страница проявляется, как только ушла прежняя: форме идти
    // половину пути незачем, она и так открыта [M живая запись 03.11: между страницами было 100 мс пустой карточки]
    const bool pageSwitch = view_ == View::Expanded && headerShow_.value() > 0.5;
    const bool shapeReady = pendingWait_ < 0 && (pageSwitch || capsuleSwap_ || shapeProgress() >= mo.revealAt || (w_.resting() && h_.resting()));
    const float gone = (float)(pageSwitch || capsuleSwap_ ? mo.swapGone : mo.contentGone);
    for (Layer& l : layers_) {
        if (l.leaving) continue;
        float others = 0;
        for (const Layer& o : layers_)
            if (&o != &l) others = std::max(others, (float)o.presence.value());
        const bool clockLayer=(l.view==View::Expanded && (Page(l.sub)==Page::Timer || Page(l.sub)==Page::Stopwatch))
            || (l.view==View::Compact && (Act(l.sub)==Act::Timer || Act(l.sub)==Act::Stopwatch));
        const bool clear = others <= (clockLayer?std::min(gone,.025f):gone);
        if (clear && shapeReady && l.presence.target() < 0.5) l.presence.setTarget(1, spring(mo.contentIn));
        else if (!clear && l.presence.target() > 0.5) l.presence.setTarget(0, spring(mo.contentOut));
        anim |= l.presence.target() > 0.5 && l.presence.value() < 0.999;
    }
    for (auto it = layers_.begin(); it != layers_.end();) {
        anim |= it->presence.step(dt);
        if (it->leaving && it->presence.resting() && it->presence.value() <= 0.003) it = layers_.erase(it);
        else ++it;
    }
    // Шапка (переключатель страниц) — своим слоем поверх страниц: проявляется вместе с первой страницей раскрытого острова и
    // остаётся, пока страницы сменяют друг друга (не мигает между ними); уходит, когда остров сворачивается
    {
        const bool want = view_ == View::Expanded && headerFor(page_);
        bool pageIn = false;
        for (const Layer& l : layers_)
            if (!l.leaving && l.view == View::Expanded && l.presence.target() > 0.5) pageIn = true;
        if (want && headerShow_.target() < 0.5 && (pageIn || headerShow_.value() > 0.5)) headerShow_.setTarget(1, spring(mo.contentIn));
        else if (!want && headerShow_.target() > 0.5) headerShow_.setTarget(0, spring(mo.contentOut));
        anim |= headerShow_.step(dt);
        for (Spring* s : {&tabX_, &tabN_, &clearHot_, &header_, &shelfCount_}) anim |= s->step(dt);
        // Прокрутка полки и уведомлений: колесо, новая плитка в конце ряда — видимое положение догоняет цель
        const SpringParams& sc = spring(env_.cfg->motion().scroll);
        if (shelfScrollShown_.target() != shelfScroll_) shelfScrollShown_.setTarget(shelfScroll_, sc);
        if (noticeScrollShown_.target() != noticeScroll_) noticeScrollShown_.setTarget(noticeScroll_, sc);
        bool rowMoves = !shelfScrollShown_.resting() || !noticeScrollShown_.resting();
        anim |= shelfScrollShown_.step(dt);
        anim |= noticeScrollShown_.step(dt);
        for (auto& g : tabHot_) anim |= g.step(dt);
        for (auto& it : shelf_) {
            rowMoves |= !it.slot.resting();
            anim |= it.slot.step(dt);
        }
        for (auto& row : history_) {
            rowMoves |= !row.slot.resting();
            anim |= row.slot.step(dt);
            anim |= row.appear.step(dt);
        }
        // Плеер: «пауза ↔ играть» — замена символа, если плеер на виду; на паузе обложка меньше и темнее (artPause_, pauseK_)
        {
            const ULONGLONG now = GetTickCount64();
            const bool shown = view_ == View::Expanded && page_ == Page::Media && !reducedMotion();
            if (!shown) {
                shownPlaying_ = media_.playing;
                glyphPhase_ = 0;
                glyphScale_.snap(1);
                glyphAlpha_.snap(1);
            } else if (glyphPhase_ == 0 && media_.playing != shownPlaying_) {
                // Прежний символ уходит с того размера, какой сейчас на экране (нажатый — меньше)
                glyphNow(glyphOut0_, glyphOutA0_);
                const bool held = pressGlass_.kind == Hit::Button && pressGlass_.index == 1;
                glyphOut0_ *= 1.0f - (1.0f - env_.cfg->theme().island.pressScale) * (held ? std::max(0.0f, (float)btnPress_.value()) : 0.0f);
                glyphPhase_ = 1;
                glyphAt_ = now;
            }
            if (glyphPhase_ == 1) {
                if (media_.playing == shownPlaying_) {
                    // Вернули, пока прежний уходил, — он и вырастает обратно
                    glyphPhase_ = 0;
                    glyphScale_.snap(std::max((double)mo.glyphFrom, std::min(glyphScale_.value(), (double)glyphOut0_)));
                    glyphScale_.setTarget(1, spring(mo.glyphIn));
                    glyphAlpha_.setTarget(1, spring(mo.glyphFade));
                } else if ((double)(now - glyphAt_) >= mo.glyphOut * 1000.0) {
                    shownPlaying_ = media_.playing;
                    glyphPhase_ = 0;
                    glyphScale_.snap(mo.glyphFrom);
                    glyphScale_.setTarget(1, spring(mo.glyphIn));
                    glyphAlpha_.snap(mo.glyphDim);
                    glyphAlpha_.setTarget(1, spring(mo.glyphFade));
                }
                anim = true;
            }
        }
        if (pauseK_.target() != (media_.playing ? 0.0 : 1.0)) {
            pauseK_.setTarget(media_.playing ? 0 : 1, spring(mo.artDim));
            artPause_.setTarget(media_.playing ? 0 : 1, spring(mo.artPause));
        }
        // Таймер: «выбор → идёт» на виду — сменой на месте, иначе сразу
        // [M запись пользователя 04.11: отменили крестиком — уходящая капсула на миг становилась линейкой] Таймер кончился, а его
        // страница ещё уходит, — она так и уходит идущей; выбор — когда страницы не видно
        const double running = timerTotal_ > 0 ? 1.0 : 0.0;
        if (timerMode_.target() != running) {
            const bool onTimer = view_ == View::Expanded && page_ == Page::Timer;
            bool timerShown = false;
            for (const Layer& l : layers_)
                if (l.view == View::Expanded && (Page)l.sub == Page::Timer && l.presence.value() > 0.003) timerShown = true;
            if (onTimer && !reducedMotion()) timerMode_.setTarget(running, spring(mo.contentIn));
            else if (onTimer || !timerShown) timerMode_.snap(running);
        }
        for (Spring* sp : {&glyphScale_, &glyphAlpha_, &pauseK_, &artPause_, &timerMode_, &startHot_, &pick_}) anim |= sp->step(dt);
        // Смена символа у таймера: пауза ↔ идёт (кнопка в карточке и значок в капсуле)
        {
            anim |= glyphSwapTick(runGlyph_, timerPaused_>=0 ? 1 : 0, timerTotal_>0 && view_==View::Expanded && page_==Page::Timer, dt);
            anim |= glyphSwapTick(watchGlyph_, stopwatchRunning_ ? 0 : 1, stopwatchOn_ && view_==View::Expanded && page_==Page::Stopwatch, dt);
            const bool precision=stopwatchOn_ && !stopwatchRunning_;
            const double fine=precision?1.:0.;
            if(reducedMotion() || view_!=View::Expanded || page_!=Page::Stopwatch) watchPrecision_.snap(fine);
            else if(watchPrecision_.target()!=fine) watchPrecision_.setTarget(fine,spring(mo.contentIn));
            anim|=watchPrecision_.step(dt);
            anim |= watchAnimating();
            anim |= glyphSwapTick(compactTimerGlyph_, timerPaused_ >= 0 ? 1 : 0, view_ == View::Compact && primary() == Act::Timer, dt);
            // Подсказки: Caps Lock вкл ↔ выкл, громкость ↔ «без звука», значок сообщения
            const bool hudShown = view_ == View::Hud && hud_.on;
            anim |= glyphSwapTick(capsGlyph_, hud_.level > 0.5f ? 1 : 0, hudShown && hud_.kind == Hud::CapsLock, dt);
            anim |= glyphSwapTick(muteGlyph_, hud_.muted ? 1 : 0, hudShown && hud_.kind == Hud::Volume, dt);
            anim |= glyphSwapTick(infoGlyph_, (int)hud_.icon, hudShown && hud_.kind == Hud::Info, dt);
        }
        anim |= liveTick(dt);
        anim |= tickRulerGlow(dt);
        anim |= tickArtFlip(dt);
        if (GetTickCount64() < rollUntil_) anim = true; // цифры катятся
        // Ряд поехал под неподвижным курсором (колесо, «‹ ›», убрали плитку или уведомление) — подсветка и «×» у того, что теперь
        // под курсором [M живая запись 03.11: оставались у плитки, которая уже уехала]
        if (rowMoves && inside_ && view_ == View::Expanded && pressed_.kind == Hit::None && !seeking_ && !testMode()) {
            POINT c{};
            GetCursorPos(&c);
            if (HWND hit = inputWindow(); hit && ScreenToClient(hit, &c)) {
                c.x -= (LONG)margin();
                c.y -= (LONG)margin();
                onMouse(WM_MOUSEMOVE, c);
            }
        }
        // «‹ ›» полки: курсор над полкой, а с той стороны спрятаны плитки
        const bool on = view_ == View::Expanded && page_ == Page::Shelf && inside_;
        const float most = shelfMaxScroll();
        const double arrow[2] = {on && shelfScroll_ > 0.5f ? 1.0 : 0.0, on && shelfScroll_ < most - 0.5f ? 1.0 : 0.0};
        for (int side = 0; side < 2; ++side) {
            if (shelfArrow_[side].target() != arrow[side]) shelfArrow_[side].setTarget(arrow[side], spring(mo.hover));
            anim |= shelfArrow_[side].step(dt);
        }
    }
    // Счётчик для самопроверки: два слоя заметно видны в одном кадре — хореография нарушена
    {
        float first = 0, second = 0;
        for (const Layer& l : layers_) {
            const float p = (float)l.presence.value();
            if (p > first) {
                second = first;
                first = p;
            } else if (p > second) {
                second = p;
            }
        }
        // Видны — прозрачнее 0.15 размытое содержимое не различить (смена на месте начинается при swapGone)
        if (second > std::max(0.05f, (float)mo.swapGone + 0.03f)) {
            ++overlapFrames_;
            overlapMax_ = std::max(overlapMax_, second);
        }
    }
    if (!shapeReady || std::any_of(layers_.begin(), layers_.end(), [](const Layer& l) { return !l.leaving && l.presence.target() < 0.5; })) anim = true;
    anim |= tickWave(dt);
    // Бегущая строка длинного названия и кольцо загрузки — только пока их видно
    if (view_ == View::Expanded && page_ == Page::Media && media_.has) {
        // Время — по часам, а не по шагу кадра: на паузе кадров нет, шаг первого кадра после простоя ограничен
        const auto now = std::chrono::steady_clock::now();
        marqueeTime_ += marqueeAt_.time_since_epoch().count() ? std::chrono::duration<double>(now - marqueeAt_).count() : dt;
        marqueeAt_ = now;
        // Кадры подряд — только пока бежит длинное название; короткое стоит, время трека обновляют часы (kTimerTick) — в
        // простое раскрытого плеера ноль кадров, а не 240 в секунду. На паузе бегущей строки — тоже ноль: разбудит таймер
        if (marqueeLive_) anim = true;
        else if (marqueeWait_ > 0) SetTimer(inputWindow(), kTimerMarquee, (UINT)std::ceil(marqueeWait_ * 1000) + 5, nullptr);
    } else {
        marqueeTime_ = 0; // плеер снова на виду — название с начала и с паузы, а не с середины пути
        marqueeAt_ = {};
    }
    // Кольцо загрузки видно только в капсуле (и её пузыре) и на плитках полки — кадры только там [аудит 05.11: и в баннере, и в
    // уведомлениях крутило 240 кадров в секунду впустую]
    // Indeterminate downloads use a paced timer. A download alone must not keep
    // the shell rendering at the display's maximum refresh rate.
    if (!w_.resting() || !h_.resting() || !bubbleR_.resting() || !bubbleX_.resting() || !otherX_.resting() || !otherR_.resting() || !outerR_.resting() || !hover_.resting() || !press_.resting() || !swipeX_.resting() ||
        !swipeY_.resting() || !bump_.resting())
        updateHit();
    if (view_ == View::None && isOpen() && h_.resting() && h_.value() < 0.5) {
        artOld_.Reset();
        layers_.clear();
        hide(false);
        return false;
    }
    return anim;
}

// [M 03.12] Волна не держит кадры подряд. Раньше «столбики ещё в пути» означало кадр на каждый кадр монитора: на 240 Гц,
// пока играет музыка, часы тикали 240 раз в секунду без остановки — оболочка полядра, композитор Windows ещё четверть
// ядра, и вместе с тяжёлой программой на экране (Claude с голосовой записью) композитор упирался в ядро, курсор замирал.
// Теперь шаг волны будит сообщение о звуке (spectrumChanged, 60 раз в секунду; не чаще motion.island.waveFps), а
// сглаживание считается по часам, а не по шагу кадра. Кадры подряд — только пока столбики опадают в тишине (полсекунды)
bool Island::tickWave(double dt) {
    if (testWave_) return false;
    const auto& mo = env_.cfg->motion().island;
    const auto now = std::chrono::steady_clock::now();
    if (waveMoving_ && waveAt_.time_since_epoch().count()) dt = std::clamp(std::chrono::duration<double>(now - waveAt_).count(), 0.0, 0.1);
    waveAt_ = now;
    bool moving = false;
    const int n = std::clamp((int)env_.cfg->theme().island.waveBars, 1, kMaxBars);
    const float k[2] = {1.0f - (float)std::exp(-dt / mo.waveAttack), 1.0f - (float)std::exp(-dt / mo.waveRelease)};
    for (int i = 0; i < n; ++i) {
        const float target = waveLive_ && media_.playing ? barTarget_[i] : 0.0f;
        barLevel_[i] += (target - barLevel_[i]) * k[target > barLevel_[i] ? 0 : 1];
        if (std::abs(target - barLevel_[i]) < 0.004f) barLevel_[i] = target;
        else moving = true;
    }
    waveMoving_ = moving;
    if (!moving || mo.waveFps <= 0 || !waveLive_ || !media_.playing) return moving; // опадают в тишине — кадрами подряд
    // Звук идёт: следующий шаг разбудит сообщение о звуке. Не придёт (тишина: подряд тихие разборы не шлются) — будильник
    // через два шага: иначе столбики стояли бы на полпути до waveStale. Каждый шаг будильник заводится заново
    if (HWND hit = inputWindow()) SetTimer(hit, kTimerWaveStep, (UINT)std::max(1.0, std::ceil(2000.0 / mo.waveFps)), nullptr);
    else return true;
    return false;
}

void Island::onTimer(UINT_PTR id) {
    HWND hit = inputWindow();
    if (id != kTimerTick && id != kTimerTransfer && id != kTimerWave && id != kTimerRecord && id != kTimerDragOut && id != kTimerCaret) KillTimer(hit, id);
    switch (id) {
    case 14: // kTimerLiveTip (IslandLive.cpp): курсор задержался на кнопке плашки — кадр для подсказки
    case 15: // kTimerLiveToast: сообщению под плашкой пора гаснуть
        invalidate();
        break;
    case kTimerDragOut: {
        if (!draggingOut_) {
            KillTimer(hit, kTimerDragOut);
            break;
        }
        // Файл с полки вынесли за карточку — остров сворачивается, как стопка в Dock у Mac: видно, куда бросить (раскрытая
        // карточка закрывала верх экрана до самого отпускания [M живая запись 03.11])
        POINT p{};
        GetCursorPos(&p);
        if (expanded_ && !ownsScreenPoint(p)) {
            expanded_ = keyboard_ = false;
            inside_ = false;
            apply();
        }
        if (pumpFrame) pumpFrame();
        break;
    }
    case kTimerHover:
        // Наведение раскрывает, только если есть что показать; нечего — вырез просто чуть раздаётся под курсором
        if (inside_ && !expanded_ && (view_ == View::Idle || view_ == View::Compact) && !pages().empty())
            openExpanded(view_==View::Compact?pageFor(hot_.kind==Hit::Bubble?static_cast<Act>(hot_.index):primary()):pageFor(Act::None));
        // Уведомление под курсором — раскрывается на месте: текст целиком (на iPhone — долгое нажатие), ниже — поле ответа
        // по нажатию. [пользователь 16.11: «навести — станет больше»; раньше — весь список уведомлений]
        if (inside_ && !expanded_ && view_ == View::Banner && !banners_.empty() && banners_.front().kind == BannerKind::Notice) {
            if (noticeStage_ == 0 || noticeStageId_ != banners_.front().id) setNoticeStage(1);
            break;
        }
        // Баннер новой песни — в плеер (сначала вид, потом баннер прочь, как по нажатию)
        if (Page page = Page::Media; inside_ && !expanded_ && view_ == View::Banner && bannerPage(page)) {
            // [M запись 04.11 14:06] навели на одно уведомление — в списке первым было другое: программа уже сняла показанное
            // (Telegram заменяет свои уведомления), а баннер его ещё показывал. Показанное — в списке, по времени
            if (page == Page::Notices && !banners_.empty()) {
                const Notice& n = banners_.front().notice;
                if (std::none_of(history_.begin(), history_.end(), [&](const NoticeRow& r) { return r.n.id == n.id; })) {
                    auto at = std::find_if(history_.begin(), history_.end(), [&](const NoticeRow& r) { return r.n.time < n.time; });
                    history_.insert(at, NoticeRow{n});
                }
            }
            openExpanded(page);
            dismissBanner();
        }
        break;
    case kTimerLeave:
        if (const ULONGLONG now = GetTickCount64(); expanded_ && now < holdOpenUntil_) {
            SetTimer(hit, kTimerLeave, (UINT)std::max<ULONGLONG>(1, holdOpenUntil_ - now), nullptr);
            break;
        }
        if (!inside_ && !seeking_ && !rulerDrag_ && !keyboard_ && expanded_) {
            expanded_ = false;
            apply();
        }
        if (!inside_ && revealed_ && !expanded_) {
            revealed_ = false;
            apply();
        }
        break;
    case kTimerGone: apply(); break;
    case kTimerRecord: invalidate(); break; // время записи
    case kTimerMarquee:
    case kTimerCtlOff: invalidate(); break;
    case kTimerWave:
        KillTimer(hit, kTimerWave);
        waveLive_ = false;
        invalidate();
        break;
    case kTimerWaveStep: invalidate(); break; // одноразовый — снят выше
    case kTimerTransfer:
        if (!spinVisible()) { KillTimer(hit,kTimerTransfer);break; }
        spin_=GetTickCount64()*.001/std::max(.2,env_.cfg->motion().island.spin);
        invalidate(); break;
    case kTimerTick:
        if (pruneDownloads()) apply(); // замершая загрузка уходит (тикает, пока она на виду: она и держит часы)
        invalidate();
        break;
    case kTimerCaret:
        if (replyBlink_.onTimer(id)) invalidate();
        break;
    case kTimerBanner:
        // курсор на баннере или в поле ответа печатают — ждёт
        if (inside_ || noticeStage_ == 2) SetTimer(hit, kTimerBanner, ms(1.0), nullptr);
        else nextBanner();
        break;
    case kTimerHud:
        hud_.on = false;
        apply();
        break;
    case kTimerFinish:
        if (timerTotal_ > 0 && timerPaused_ < 0 && timerRemaining() <= 0.05) finishTimer();
        else if (timerTotal_ > 0 && timerPaused_ < 0) SetTimer(hit, kTimerFinish, ms(timerRemaining()), nullptr);
        break;
    case kTimerLogo: buildLogoTiles(); break;
    case kTimerRaise: keepOnTop("menu bar was over the island"); break;
    case kTimerVerify: verifyReachable(); break;
    default: break;
    }
}

// ───────────────────────── музыка ─────────────────────────

void Island::mediaChanged(bool timelineOnly) {
    if (testMedia_ || !svc_.media) return;
    MediaState m = timelineOnly ? svc_.media->state() : svc_.media->stateWithArt(artSerial_);
    takeTimeline(m);
    if (timelineOnly) {
        media_.position = m.position;
        media_.duration = m.duration;
        media_.positionAt = m.positionAt;
        if (view_ != View::None) invalidate();
        return;
    }
    const auto& t = env_.cfg->theme().island;
    const bool usable = m.has && !m.title.empty();
    const bool newTrack = usable && (m.title != media_.title || m.artist != media_.artist);
    const bool hadTrack = media_.has && !media_.title.empty();
    const ULONGLONG at = GetTickCount64();
    if (newTrack && hadTrack) trackAt_ = at;
    if (m.artworkSerial != artSerial_) {
        artSerial_ = m.artworkSerial;
        artOld_ = art_;
        art_ = m.artPixels.empty() ? nullptr : bitmap(m.artPixels, m.artSide, m.artSide);
        setArtTints(m);
        // [M IMG_3036] плеер на виду и песня сменилась (обложка приходит позже названия) — переворот: «назад» — вправо,
        // остальное (в том числе следующая песня сама) — влево; иначе — растворение
        if (hadTrack && (newTrack || at - trackAt_ < 3000) && view_ == View::Expanded && page_ == Page::Media && !reducedMotion()) {
            startArtFlip(at - skipCmdAt_ < 4000 ? skipDir_ : 1);
        } else {
            flipping_ = false;
            flipFrom_.Reset();
            artFade_.snap(0);
            artFade_.setTarget(1, spring(env_.cfg->motion().island.artFade));
        }
    }
    const bool wasPlaying = media_.has && media_.playing;
    m.artPixels.clear();
    m.has = usable;
    if (newTrack && hadTrack) trackSwap(media_.title, media_.artist);
    media_ = std::move(m);
    const ULONGLONG now = GetTickCount64();
    HWND hit = inputWindow();
    if (media_.has && media_.playing) {
        mediaPausedAt_ = mediaLostAt_ = 0;
        mediaWasActive_ = true;
    } else if (media_.has && wasPlaying) {
        mediaPausedAt_ = now;
        if (hit) SetTimer(hit, kTimerGone, ms(env_.cfg->motion().island.pausedHold) + 50, nullptr);
    } else if (!media_.has && mediaWasActive_ && !mediaLostAt_) {
        mediaLostAt_ = now;
        if (hit) SetTimer(hit, kTimerGone, ms(env_.cfg->motion().island.goneDelay) + 50, nullptr);
    }
    if (newTrack) {
        textCache_.clear();
        widthCache_.clear();
        ++layoutGen_;
        marqueeCache_.clear();
        marqueeTime_ = 0;
        if (hadTrack && media_.playing && t.peekOnTrackChange && t.media && !expanded_) {
            const auto& mq = env_.cfg->motion().island;
            // Очередь ждёт — не дольше bannerHoldQueued, как у любого баннера (pushBanner)
            const double hold = banners_.size() > 1 ? std::min(mq.peekHold, mq.bannerHoldQueued) : mq.peekHold;
            if (!banners_.empty() && banners_.front().kind == BannerKind::Track && banners_.front().visibleSince) {
                // Баннер новой песни уже на экране — меняется на месте (обложка перетекает), время — заново
                Banner& f = banners_.front();
                f.hold = hold + (double)(GetTickCount64() - f.visibleSince) / 1000.0;
                SetTimer(hit, kTimerBanner, ms(hold), nullptr);
            } else {
                // Одна песня — один баннер: прежний, ещё не показанный, заменяется
                for (auto it = banners_.begin(); it != banners_.end();)
                    if (it->kind == BannerKind::Track && !it->shown) it = banners_.erase(it);
                    else ++it;
                Banner b;
                b.kind = BannerKind::Track;
                b.hold = hold;
                pushBanner(std::move(b));
            }
        }
    }
    apply();
}

void Island::takeTimeline(MediaState& m) {
    // Программа (Spotify, браузер) сообщает положение с запозданием и рывками. После своей перемотки полоса не прыгает назад
    // на прежнее место, пока программа не догонит (не дольше seekSettle); расхождение с нашими часами меньше positionSlack —
    // не дрожит. Другой трек — как есть
    if (!media_.has || m.title != media_.title || m.artist != media_.artist) {
        seekAt_ = 0;
        return;
    }
    const auto& mo = env_.cfg->motion().island;
    const ULONGLONG now = GetTickCount64();
    const double mine = media_.positionNow(), theirs = m.positionNow();
    const double off = std::abs(theirs - mine);
    bool keep = false;
    if (seekAt_ && (double)(now - seekAt_) < mo.seekSettle * 1000.0) {
        if (off > mo.positionSlack) keep = true; // ещё старое место — ждём
        else seekAt_ = 0;                        // догнала
    } else {
        seekAt_ = 0;
        keep = m.playing && media_.playing && off < mo.positionSlack;
    }
    if (keep) {
        m.position = mine;
        m.positionAt = now;
    }
}

void Island::testSetMedia(MediaState m) {
    testMedia_ = true;
    const bool newTrack = m.has && media_.has && m.title != media_.title;
    if (!m.artPixels.empty()) {
        testArtPixels_ = m.artPixels;
        testArtSide_ = m.artSide;
    }
    if (m.artworkSerial != artSerial_ || !m.artPixels.empty()) {
        artSerial_ = m.artworkSerial;
        artOld_ = art_;
        art_ = m.artPixels.empty() ? nullptr : bitmap(m.artPixels, m.artSide, m.artSide);
        setArtTints(m);
        if (newTrack && view_ == View::Expanded && page_ == Page::Media && !reducedMotion())
            startArtFlip(GetTickCount64() - skipCmdAt_ < 4000 ? skipDir_ : 1);
        else flipping_ = false;
    }
    m.artPixels.clear();
    if (newTrack) trackSwap(media_.title, media_.artist);
    media_ = std::move(m);
    mediaWasActive_ = media_.has && media_.playing;
    mediaPausedAt_ = mediaLostAt_ = 0;
    textCache_.clear();
    widthCache_.clear();
    ++layoutGen_;
    marqueeCache_.clear();
    if (newTrack && media_.playing && env_.cfg->theme().island.peekOnTrackChange && !expanded_) {
        Banner b;
        b.kind = BannerKind::Track;
        b.hold = env_.cfg->motion().island.peekHold;
        pushBanner(std::move(b));
    }
    apply();
}

void Island::testSetWave(float level) {
    testWave_ = level >= 0;
    const int n = std::clamp((int)env_.cfg->theme().island.waveBars, 1, kMaxBars);
    for (int i = 0; i < n; ++i) barLevel_[i] = barTarget_[i] = std::max(0.0f, level) * (0.45f + 0.55f * (float)((i * 3 + 1) % n) / (float)std::max(1, n - 1));
    waveLive_ = level > 0;
    invalidate();
}

void Island::spectrumChanged() {
    if (!svc_.spectrum) return;
    float db[AudioSpectrum::kBands];
    // Прочитать — и когда острова нет на экране: read() снимает отметку «сообщение уже послано». Без этого сообщение,
    // пришедшее к скрытому острову, оставляло её навсегда — поток спектра молчал, волна стояла до перезапуска оболочки
    if (!svc_.spectrum->read(db) || view_ == View::None) return;
    const auto& t = env_.cfg->theme().island;
    const auto& mo = env_.cfg->motion().island;
    const ULONGLONG now = GetTickCount64();
    const double dt = std::clamp((double)(now - spectrumAt_) / 1000.0, 0.001, 0.25);
    spectrumAt_ = now;
    const int n = std::clamp((int)t.waveBars, 1, kMaxBars);
    const float octaves = 7.91f; // 50 Гц … 12 кГц
    for (int i = 0; i < n; ++i) {
        const int first = i * AudioSpectrum::kBands / n, last = std::max(first + 1, (i + 1) * AudioSpectrum::kBands / n);
        float sum = 0;
        for (int b = first; b < last; ++b) sum += db[b];
        const float level = sum / (float)(last - first) + t.waveTiltDb * octaves * ((float)i + 0.5f) / (float)n;
        const float x = clamp01((level - t.waveFloorDb) / t.waveRangeDb);
        // Музыку сводят громко и ровно: столбик подстраивается под размах своей полосы
        float& top = barCeil_[i];
        float& bottom = barFloor_[i];
        top = std::max(x, x + (top - x) * (float)std::exp(-dt / mo.waveCeilFall));
        bottom = std::min(x, x + (bottom - x) * (float)std::exp(-dt / mo.waveFloorRise));
        const float v = clamp01((x - bottom) / std::max(t.waveMinRange, top - bottom));
        // Басы — посередине, дальше к краям: волна собирается к центру, как у Now Playing
        const int middle = (n - 1) / 2;
        const int slot = i % 2 == 0 ? middle - (i + 1) / 2 : middle + (i + 1) / 2;
        barTarget_[std::clamp(slot, 0, n - 1)] = (float)std::pow(v, t.waveGamma) * std::min(1.0f, x * 3.0f);
    }
    waveLive_ = true;
    if (HWND hit = inputWindow()) SetTimer(hit, kTimerWave, ms(mo.waveStale), nullptr);
    // Шаг волны — по этому сообщению, но не чаще waveFps (0 — каждое); из покоя — сразу (tickWave)
    if (mo.waveFps <= 0 || !waveMoving_ || std::chrono::duration<double>(std::chrono::steady_clock::now() - waveAt_).count() >= 0.8 / mo.waveFps)
        invalidate();
}

bool Island::tickRulerGlow(double dt) {
    // Деление под указателем горит, пока линейку двигают (тянут, колесо, щелчок); остальные гаснут. Пружина — у каждого
    // своя: прошедшие указатель догорают хвостом
    const auto& t = env_.cfg->theme().island;
    const auto& mo = env_.cfg->motion().island;
    const int n = std::max(1, (int)t.rulerMax) + 1;
    if ((int)tickGlow_.size() != n) {
        tickGlow_.assign(n, Spring{0});
        for (Spring& g : tickGlow_) g.setEpsilon(0.003);
    }
    const ULONGLONG now = GetTickCount64();
    if (rulerNudge_ && pick_.resting() && (double)(now - rulerNudgeAt_) >= mo.tickHold * 1000.0) rulerNudge_ = false;
    const bool picker = view_ == View::Expanded && page_ == Page::Timer && timerTotal_ <= 0;
    const bool moving = picker && !reducedMotion() && (rulerDrag_ || rulerNudge_);
    const int cur = moving ? (int)std::lround(std::clamp(pick_.value(), 0.0, (double)(n - 1))) : -1;
    bool anim = rulerNudge_;
    for (int i = 0; i < n; ++i) {
        Spring& g = tickGlow_[i];
        const double want = i == cur ? 1.0 : 0.0;
        if (g.target() != want) g.setTarget(want, spring(want > 0 ? mo.tickLit : mo.tickFade));
        anim |= g.step(dt);
    }
    return anim;
}

void Island::startArtFlip(int dir) {
    // Уже переворачивается — новая смена с того угла и скорости, что на экране: видимая сторона становится прежней (за
    // серединой это обложка, что была новой, — она уже в artOld_)
    double from = 0, vel = 0;
    ComPtr<ID2D1Bitmap1> face = artOld_;
    if (flipping_) {
        const double v = artFlip_.value();
        const bool back = v >= 0.5;
        from = (back ? v - 1.0 : v) * flipDir_ / dir;
        vel = artFlip_.velocity() * flipDir_ / dir;
        if (!back) face = flipFrom_;
    }
    flipFrom_ = face;
    flipDir_ = dir;
    flipping_ = true;
    flipBackAt_ = 0;
    artFlip_.snap(from);
    artFlip_.setTarget(1, spring(env_.cfg->motion().island.artFlip));
    if (vel != 0) artFlip_.setVelocity(vel);
    artFade_.snap(1); // капсула и смена вида — сразу с новой
    invalidate();
}

bool Island::tickArtFlip(double dt) {
    // Переворот обложки; кнопки «назад/вперёд»: треугольники — по времени (skipAt_), потом толчок подпрыгивания
    const auto& mo = env_.cfg->motion().island;
    const ULONGLONG now = GetTickCount64();
    bool anim = false;
    for (int k = 0; k < 2; ++k) {
        const double el = skipAt_[k] ? (double)(now - skipAt_[k]) / 1000.0 : 1e9;
        if (el < mo.skipShift + 5.0 * mo.skipGlow) anim = true; // треугольники и разгорание нового
        if (el >= mo.skipShift && !skipKicked_[k]) {
            skipKicked_[k] = true;
            skipBounce_[k].setTarget(0, spring(mo.skipBounce));
            skipBounce_[k].setVelocity(mo.skipKick);
        }
        anim |= skipBounce_[k].step(dt);
    }
    if (!flipping_) return anim;
    artFlip_.step(dt);
    if (!flipBackAt_ && artFlip_.value() >= 0.5) flipBackAt_ = now;
    const double settle = std::max(mo.flipBlurHold + mo.flipBlurFade, mo.flipWashFade);
    if (artFlip_.resting() && flipBackAt_ && (double)(now - flipBackAt_) >= settle * 1000.0) {
        flipping_ = false;
        flipFrom_.Reset();
    }
    return true;
}

void Island::mediaCommand(int which) {
    const char* name = which == 0 ? "previous" : which == 1 ? "play" : "next";
    if (which != 1 && (testMedia_ || (which == 0 ? media_.canPrevious : media_.canNext))) {
        // [M IMG_3036] треугольники сменяются, когда отпустили; обложка новой песни перевернётся в ту же сторону
        const int k = which == 0 ? 0 : 1;
        skipAt_[k] = GetTickCount64();
        skipKicked_[k] = false;
        skipDir_ = which == 0 ? -1 : 1;
        skipCmdAt_ = skipAt_[k];
        invalidate();
    }
    if (testMedia_) {
        testActions_ += std::string(name) + " ";
        if (which == 1) {
            media_.playing = !media_.playing;
            apply();
        } else if (testDemo_) {
            // Пример (--island-demo): другая песня с другой обложкой (каналы цвета по кругу) — переворот вживую
            MediaState next = media_;
            ++testTrack_;
            next.title = media_.title.substr(0, media_.title.find(L" #")) + L" #" + std::to_wstring(testTrack_);
            next.position = 0;
            next.positionAt = GetTickCount64();
            next.artworkSerial = artSerial_ + 1;
            next.artPixels = testArtPixels_;
            next.artSide = testArtSide_;
            for (size_t p = 0; p + 3 < next.artPixels.size(); p += 4) {
                const uint8_t b = next.artPixels[p], g = next.artPixels[p + 1], r = next.artPixels[p + 2];
                if (testTrack_ % 2) next.artPixels[p] = g, next.artPixels[p + 1] = r, next.artPixels[p + 2] = b;
                else next.artPixels[p] = r, next.artPixels[p + 1] = b, next.artPixels[p + 2] = g;
            }
            testSetMedia(std::move(next));
        }
        return;
    }
    if (!svc_.media) return;
    if (which == 0 && media_.canPrevious) svc_.media->previous();
    if (which == 2 && media_.canNext) svc_.media->next();
    if (which == 1) {
        svc_.media->playPause();
        mediaChanged(false);
    }
}

// ───────────────────────── таймер ─────────────────────────

void Island::startTimer(double seconds) {
    if (testMode()) testActions_ += "timer ";
    timerPicker_ = false; // отменили — остров сворачивается (как у Apple), а не возвращается к выбору
    preferredClock_=Act::Timer;
    timerTotal_ = seconds;
    timerEnd_ = GetTickCount64() + (ULONGLONG)(seconds * 1000.0);
    timerPaused_ = -1;
    if (HWND hit = inputWindow()) SetTimer(hit, kTimerFinish, ms(seconds), nullptr);
    apply();
}

void Island::testTimer(double seconds) { startTimer(seconds); }

void Island::startStopwatch() {
    if (testMode()) testActions_ += "stopwatch ";
    preferredClock_=Act::Stopwatch;
    glyphSwapTick(watchGlyph_,0,false,0);
    watchPrecision_.snap(0);
    stopwatchOn_ = stopwatchRunning_ = true;
    stopwatchAcc_ = 0;
    stopwatchStart_ = std::chrono::steady_clock::now();
}

void Island::stopTimer() {
    timerTotal_ = 0;
    timerPicker_=false;
    timerPaused_ = -1;
    if (auto w=inputWindow()) KillTimer(w,kTimerFinish);
    apply();
}

void Island::finishTimer() {
    if (auto w=inputWindow()) KillTimer(w,kTimerFinish);
    timerPicker_=false;
    timerTotal_ = 0;
    timerPaused_ = -1;
    Banner b;
    b.kind = BannerKind::TimerDone;
    b.title = lang::tr(L"Таймер");
    b.text = lang::tr(L"Время вышло");
    b.hold = env_.cfg->motion().island.timerDoneHold;
    pushBanner(std::move(b));
    playSound(L"Alarm01.wav");
}

void Island::playSound(const wchar_t* name) {
    if (!env_.cfg->theme().island.sounds || testMode()) return;
    wchar_t win[MAX_PATH];
    if (!GetWindowsDirectoryW(win, MAX_PATH)) return;
    const std::wstring path = std::wstring(win) + L"\\Media\\" + name;
    PlaySoundW(path.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
}

// ───────────────────────── баннеры и подсказки ─────────────────────────

void Island::pushBanner(Banner b) {
    const auto& mo = env_.cfg->motion().island;
    if (bannerSerial_ >= kStageStride - 1) bannerSerial_ = 0;
    b.id = ++bannerSerial_;
    if (b.hold <= 0) b.hold = mo.bannerHold;
    // Очередь: за видимым баннером ждут другие — каждый держится короче, видимый тоже не задерживает их дольше этого
    if (!banners_.empty()) {
        b.hold = std::min(b.hold, mo.bannerHoldQueued);
        Banner& front = banners_.front();
        if (front.visibleSince) {
            const double left = front.hold - (double)(GetTickCount64() - front.visibleSince) / 1000.0;
            if (left > mo.bannerHoldQueued) {
                front.hold = mo.bannerHoldQueued + (front.hold - left);
                if (HWND window = inputWindow()) SetTimer(window,kTimerBanner, ms(mo.bannerHoldQueued), nullptr);
            }
        }
    }
    // Полноэкранная игра: не уведомление — не копится до её конца (setSuppressed)
    if (suppressed_ && !overFullscreen(b.kind)) return;
    banners_.push_back(std::move(b));
    while (banners_.size() > 12) banners_.erase(banners_.begin() + 1); // поток событий: старые, ещё не показанные, — прочь
    apply();
}

void Island::bannerVisible(bool visible) {
    if (banners_.empty()) return;
    Banner& b = banners_.front();
    HWND hit = inputWindow();
    const ULONGLONG now = GetTickCount64();
    if (visible && !b.visibleSince) {
        b.visibleSince = now;
        b.shown = true;
        if (hit) SetTimer(hit, kTimerBanner, ms(b.hold), nullptr);
    } else if (!visible && b.visibleSince) {
        b.hold = std::max(env_.cfg->motion().island.bannerHoldMin, b.hold - (double)(now - b.visibleSince) / 1000.0); // заслонили — остаток подождёт
        b.visibleSince = 0;
        if (hit) KillTimer(hit, kTimerBanner);
    }
}

void Island::nextBanner() {
    if (!banners_.empty()) banners_.pop_front();
    if (noticeStage_ == 2) leaveReply();
    noticeStage_ = 0;
    noticeStageId_ = 0;
    swipeYRaw_ = 0;
    apply();
}

void Island::recordStarted() {
    capture_.on = false;
    capture_.recording = true;
    capture_.recordStart = GetTickCount64();
    textCache_.clear();
    widthCache_.clear();
    ++layoutGen_;
    marqueeCache_.clear();
    apply();
    keepOnTop("record");
    // Время записи — раз в секунду (кадр только тогда: цифры не меняются чаще)
    if (HWND hit = inputWindow()) SetTimer(hit, kTimerRecord, 1000, nullptr);
}

void Island::recordEnded() {
    if (!capture_.recording) return;
    capture_.recording = false;
    capture_.recordStart = 0;
    if (HWND hit = inputWindow()) KillTimer(hit, kTimerRecord);
    apply();
}

bool Island::bannerPage(Page& out) const {
    if (banners_.empty()) return false;
    const BannerKind k = banners_.front().kind;
    if (k != BannerKind::Notice && k != BannerKind::Track) return false;
    out = k == BannerKind::Notice ? Page::Notices : Page::Media;
    const auto ps = pages();
    return std::find(ps.begin(), ps.end(), out) != ps.end();
}

void Island::dismissBanner() {
    KillTimer(inputWindow(), kTimerBanner);
    nextBanner();
}

void Island::showHud(Hud kind, float level, bool muted, const std::wstring& text, IslandIcon icon) {
    const auto& t = env_.cfg->theme().island;
    if (!t.enabled || !haveMonitor_) return; // и над полноэкранной программой (wantedView)
    // Частые события (громкость клавишей, раскладка) — тот же вид меняется на месте: полоска едет, вид не перерисовывается
    const bool same = hud_.on && hud_.kind == kind && view_ == View::Hud;
    const auto& mo = env_.cfg->motion().island;
    if (same) hudLevel_.setTarget(muted ? 0 : level, spring(mo.level));
    else hudLevel_.snap(muted ? 0 : level);
    if (same && (kind == Hud::Layout || kind == Hud::Info) && text != hud_.text) {
        // Другой язык на месте: прежняя подпись тает, новая проявляется вслед (не подменяется в том же кадре). Если прежняя
        // ещё и не проявилась толком (языки листают быстро) — уходит та, что видна больше
        if (hudNew_.value() >= hudOld_.value()) {
            hud_.prevText = hud_.text;
            hudOld_.snap(std::max(0.0, hudNew_.value()));
        }
        hudOld_.setTarget(0, spring(mo.contentOut));
        hudNew_.snap(0);
        hudNew_.setTarget(1, spring(mo.contentIn));
    } else if (!same) {
        hud_.prevText.clear();
        hudOld_.snap(0);
        hudNew_.snap(1);
    }
    hud_.on = true;
    hud_.kind = kind;
    hud_.level = level;
    hud_.icon = icon;
    hud_.muted = muted;
    hud_.text = text;
    if (same) {
        retarget(); // ширина — по тексту (shapeFor): другой язык — капсула едет к своей ширине, без нового появления
        invalidate();
    } else {
        apply();
    }
    // Подсказка-сообщение («Скопировано», «Текст скопирован») держится confirmHold — как сообщение под плашкой снимка; долгое
    // дело «…» — до результата (не дольше liveToastBusy), чтобы остров не свернулся и не появился заново. Громкость, язык,
    // Caps Lock — hudHold (читать нечего)
    const auto& mh = env_.cfg->motion().island;
    const double hold = kind != Hud::Info ? mh.hudHold : !text.empty() && text.back() == L'…' ? mh.liveToastBusy : mh.confirmHold;
    if (HWND hit = inputWindow()) SetTimer(hit, kTimerHud, ms(hold), nullptr);
}

void Island::powerChanged(bool baseline) {
    SYSTEM_POWER_STATUS ps{};
    if (!GetSystemPowerStatus(&ps) || ps.BatteryFlag == 128 || ps.BatteryFlag == 255 || ps.BatteryLifePercent > 100) return;
    if(ps.ACLineStatus>1) return;
    batteryChanged(ps.ACLineStatus==1,ps.BatteryLifePercent,baseline);
}

void Island::batteryChanged(bool ac,int level,bool baseline) {
    const auto& t=env_.cfg->theme().island;
    if(level<0 || level>100) return;
    if (t.enabled && t.charging && !baseline && lastBattery_ >= 0) {
        if (ac && !acOnline_ && !focus::active(t.focusUntil)) {
            Banner b;
            b.kind = BannerKind::Charging;
            b.level = level / 100.0f;
            b.hold = env_.cfg->motion().island.chargeHold;
            pushBanner(std::move(b));
        } else if (!ac && ((level <= 20 && lastBattery_ > 20) || (level <= 10 && lastBattery_ > 10))) {
            Banner b;
            b.kind = BannerKind::LowBattery;
            b.level = level / 100.0f;
            b.hold = env_.cfg->motion().island.bannerHold; // предупреждение — как уведомление, дольше «Зарядки»: его надо прочесть
            pushBanner(std::move(b));
        } else if(ac && acOnline_ && level==100 && lastBattery_!=100) {
            systemEvent({EventSource::Power,IslandEvent::Charged,L"100 %"});
        } else if(!ac && acOnline_) {
            systemEvent({EventSource::Power,IslandEvent::Unplugged,std::to_wstring(level)+L" %"});
        }
    }
    acOnline_ = ac;
    lastBattery_ = level;
}

void Island::testCharging(float level) {
    Banner b;
    b.kind = BannerKind::Charging;
    b.level = level;
    b.hold = env_.cfg->motion().island.chargeHold;
    pushBanner(std::move(b));
}

void Island::privacyChanged() {
    const bool oldMic = privacy_.mic, oldCamera = privacy_.camera;
    if (svc_.privacy) privacy_ = svc_.privacy->state();
    if (oldMic == privacy_.mic && oldCamera == privacy_.camera) return;
    apply();
    invalidate(); // камера добавилась к звонку, форма капсулы та же
}

void Island::downloadsChanged() {
    if (!svc_.downloads) return;
    transferBatch(svc_.downloads->take());
}

bool Island::tickDownloadTiles(double dt) {
    // Что на виду сейчас — сравнить с прошлым кадром: новая плитка растёт, пропавшая тает на своём месте (только на открытой
    // полке и без уменьшения движения — иначе сразу)
    const auto& mo = env_.cfg->motion().island;
    const bool shelfShown = view_ == View::Expanded && page_ == Page::Shelf && !reducedMotion();
    if(transferTilesDirty_ || shelfShown!=shelfShownLast_) {
        transferTilesDirty_=false;
        std::vector<DownloadSeen> now;
        int slot = 0;
        if (env_.cfg->theme().island.downloads)
            for (const DownloadItem& d : downloads_)
                if (downloadShown(d)) now.push_back(DownloadSeen{d.key, d.name, d.bytes, slot++});
        for (const DownloadSeen& was : downloadsSeen_) {
            if (std::any_of(now.begin(), now.end(), [&](const DownloadSeen& x) { return x.key == was.key; })) continue;
            downloadAppear_.erase(was.key);
            if (!shelfShown) continue;
            DownloadGhost g{was.name, was.bytes, (float)was.slot};
            g.fade.setEpsilon(0.002);
            g.fade.setTarget(0, spring(mo.tileOut));
            downloadGhosts_.push_back(std::move(g));
        }
        for (const DownloadSeen& d : now) {
            if (downloadAppear_.count(d.key)) continue;
            Spring& s = downloadAppear_[d.key];
            s.setEpsilon(0.002);
            // Растёт — только та, что появилась на уже открытой полке (вместе с карточкой — проявляется с ней)
            const bool fresh = shelfShown && shelfShownLast_;
            s.snap(fresh ? 0.0 : 1.0);
            s.setTarget(1, spring(mo.tile));
        }
        downloadsSeen_ = std::move(now);
        shelfShownLast_ = shelfShown;
        if(downloadGhosts_.size()>12) downloadGhosts_.erase(downloadGhosts_.begin(),downloadGhosts_.end()-12);
    }
    bool anim = false;
    for (auto& [key, s] : downloadAppear_) anim |= s.step(dt);
    for (auto& g : downloadGhosts_) anim |= g.fade.step(dt);
    std::erase_if(downloadGhosts_, [](const DownloadGhost& g) { return g.fade.value() < 0.01; });
    return anim;
}

bool Island::downloadShown(const DownloadItem& d) const {
    if (d.done || d.gone || !d.changedAt || (d.name.empty() && d.bytes == 0)) return false;
    const auto& t=env_.cfg->theme().island;
    if (!t.enabled || !t.downloads || (d.steam && !t.steamDownloads)) return false;
    const auto now=GetTickCount64();
    const double stale=env_.cfg->motion().island.downloadStale*1000.0;
    return now>=d.changedAt && double(now-d.changedAt)<(d.steam?std::max(stale,90000.):stale);
}

int Island::shownDownloads() const {
    if (!env_.cfg->theme().island.downloads) return 0;
    return (int)std::count_if(downloads_.begin(), downloads_.end(), [this](const DownloadItem& d) { return downloadShown(d); });
}

bool Island::pruneDownloads() {
    // Не растёт дольше downloadStale — браузер на паузе или закрыт: плитка уходит (файл снова растёт — вернётся с новым ходом)
    const size_t was = downloads_.size();
    std::erase_if(downloads_,[this](const auto& d){return !downloadShown(d);});
    if (downloads_.size() == was) return false;
    transferTilesDirty_=true;
    transferIndex_=std::clamp(transferIndex_,0,std::max(0,transferCount()-transferRows));
    TLOG("island: %zu stalled download(s) hidden", was - downloads_.size());
    return true;
}

// ───────────────────────── уведомления ─────────────────────────

bool Island::noticeAllowed(const Notice& n) const {
    const auto& t = env_.cfg->theme().island;
    if (!t.enabled || !t.notifications || focus::active(t.focusUntil)) return false;
    for (const auto& a : t.notifyBlocked)
        if (_wcsicmp(a.c_str(), n.aumid.c_str()) == 0) return false;
    // «Не беспокоить» и презентация — без баннера (в истории уведомление будет). Игра или видео во весь экран (QUNS_BUSY,
    // окно без рамки) — баннер поверх, как у iPhone (wantedView). Монопольный режим D3D — отдельно: exclusiveFullscreen
    QUERY_USER_NOTIFICATION_STATE q{};
    if (!testMode() && SUCCEEDED(SHQueryUserNotificationState(&q)) && (q == QUNS_NOT_PRESENT || q == QUNS_QUIET_TIME || q == QUNS_PRESENTATION_MODE)) return false;
    return true;
}

bool Island::exclusiveFullscreen() const {
    // Игра в монопольном полноэкранном режиме выводит кадры мимо DWM: окна «поверх всех» над ней не видны, а окно поверх
    // такой игры — риск выбить её из режима (мигание, сворачивание). Её уведомления — после (flushMissed)
    if (testMode()) return testExclusive_;
    QUERY_USER_NOTIFICATION_STATE q{};
    return SUCCEEDED(SHQueryUserNotificationState(&q)) && q == QUNS_RUNNING_D3D_FULL_SCREEN;
}

void Island::testSetFullscreen(bool fullscreen, bool exclusive) {
    testExclusive_ = exclusive;
    testFullscreen_ = fullscreen;
    setSuppressed(fullscreen);
    if (!exclusive) flushMissed();
}

void Island::testRemoveNotice(uint32_t id) {
    forgetNotice(id);
    apply();
}

void Island::flushMissed() {
    if (missed_.empty() || exclusiveFullscreen()) return;
    // Только то, что ещё в Центре уведомлений Windows (history_ сверяется с ним каждые notifyPoll): прочитанное в программе
    // (Discord, Telegram убирают свои), убранное в Центре уведомлений или в острове — не повторяется. По программе — одно,
    // самое свежее, со счётчиком; программ — не больше missedBanners, свежие первыми (как сводка iPhone после игры)
    struct App {
        const Notice* last = nullptr;
        int count = 0;
    };
    std::vector<App> apps;
    for (uint32_t id : missed_) {
        auto row = std::find_if(history_.begin(), history_.end(), [&](const NoticeRow& r) { return r.n.id == id; });
        if (row == history_.end() || !noticeAllowed(row->n)) continue;
        auto app = std::find_if(apps.begin(), apps.end(), [&](const App& a) { return a.last->aumid == row->n.aumid; });
        if (app == apps.end()) apps.push_back(App{&row->n, 1});
        else {
            ++app->count;
            if (row->n.time > app->last->time) app->last = &row->n;
        }
    }
    const size_t was = missed_.size();
    missed_.clear();
    std::sort(apps.begin(), apps.end(), [](const App& a, const App& b) { return a.last->time > b.last->time; });
    const size_t most = (size_t)std::max(0.0, env_.cfg->motion().island.missedBanners);
    if (apps.size() > most) apps.resize(most);
    TLOG("island: %zu notice(s) missed in exclusive fullscreen, %zu app banner(s) after it", was, apps.size());
    std::vector<Banner> out;
    for (const App& a : apps) {
        Banner b;
        b.kind = BannerKind::Notice;
        b.notice = *a.last;
        b.count = a.count;
        out.push_back(std::move(b));
    }
    for (Banner& b : out) pushBanner(std::move(b));
}

void Island::silenceNotices(bool keepDraft) {
    const bool drafting = keepDraft && replying() && (!reply_.empty() || replyPending_);
    const bool front = !banners_.empty() && banners_.front().kind == BannerKind::Notice;
    if (front && !drafting) {
        if (HWND w = inputWindow()) KillTimer(w,kTimerBanner);
        if (replying()) leaveReply();
        noticeStage_ = noticeStageId_ = 0;
        swipeYRaw_ = 0;
    }
    std::erase_if(banners_,[&](const Banner& b){
        return b.kind == BannerKind::Notice && (!drafting || b.id != noticeStageId_);
    });
    missed_.clear();
    noticePrevTitle_.clear();
    noticePrevBody_.clear();
    noticeSwapId_ = 0;
    noticeSwap_.snap(1);
}

void Island::clearNotifications(bool preserveDraft) {
    silenceNotices(preserveDraft);
    if (preserveDraft && replying() && !banners_.empty()) {
        // The user may still need to copy their text. Never send it after
        // loss of access, even if a different toast reuses the same id.
        replyInvalid_=true;
        replyPending_=0;
        banners_.front().notice={};
        banners_.front().notice.title=lang::tr(L"Сообщение уже закрыто");
    }
    history_.clear();
    knownApps_.clear();
    logoWait_.clear();
    const auto isApp = [](const auto& key) { return key.starts_with(L"app:"); };
    std::erase_if(iconWait_,[&](const auto& p){return isApp(p.second);});
    std::erase_if(iconCache_,[&](const auto& p){return isApp(p.first);});
    std::erase_if(iconUsed_,[&](const auto& p){return isApp(p.first);});
    std::erase_if(iconTile_,[&](const auto& p){return isApp(p.first);});
    if (HWND w=inputWindow()) KillTimer(w,kTimerLogo);
    rowGhosts_.clear();
    noticeScroll_ = 0;
    noticeScrollShown_.snap(0);
    unseen_ &= ~(1 << (int)Page::Notices);
    if (!preserveDraft || !replying()) reply_.reset(L"");
    photoCache_.clear();
    pictureCache_.clear();
    textCache_.clear();
    widthCache_.clear();
    marqueeCache_.clear();
    ++layoutGen_;
    apply();
    invalidate();
}

void Island::forgetNotice(uint32_t id) {
    std::erase_if(history_,[&](const auto& row){return row.n.id == id;});
    std::erase(missed_,id);
    photoCache_.erase(id);
    pictureCache_.erase(id);
    const bool front = !banners_.empty() && banners_.front().kind == BannerKind::Notice && banners_.front().notice.id == id;
    const bool draft = front && replying() && (!reply_.empty() || replyPending_);
    if (draft) {
        replyInvalid_ = true;
        banners_.front().notice.canReply = false;
    } // сохранить набранное для копирования, исключить отправку в другой чат
    if (front && !draft) {
        if (HWND w = inputWindow()) KillTimer(w,kTimerBanner);
        if (replying()) leaveReply();
        noticeStage_ = noticeStageId_ = 0;
        swipeYRaw_ = 0;
    }
    std::erase_if(banners_,[&](const Banner& b){
        return b.kind == BannerKind::Notice && b.notice.id == id && (!draft || b.id != noticeStageId_);
    });
}

void Island::noticesChanged() {
    if (!svc_.notices) return;
    if (auto batch = svc_.notices->take()) updateNotices(std::move(*batch));
}

void Island::updateNotices(NoticeBatch batch) {
    const auto& t = env_.cfg->theme().island;
    if (!t.enabled || !t.notifications) return;
    batchingNotices_ = true;
    if (batch.reset) clearNotifications(true);
    auto live = [&](const Notice& n) {
        return std::any_of(batch.history.begin(),batch.history.end(),[&](const Notice& now){return n.same(now);});
    };
    std::vector<uint32_t> gone;
    for (const auto& r : history_) if (!live(r.n)) gone.push_back(r.n.id);
    for (const auto& b : banners_) if (b.kind == BannerKind::Notice && !live(b.notice)) gone.push_back(b.notice.id);
    for (auto id : gone) forgetNotice(id);
    for (auto it = batch.history.rbegin(); it != batch.history.rend(); ++it) {
        if (batch.isNew(*it)) testNotice(*it);
        else if (std::none_of(history_.begin(),history_.end(),[&](const NoticeRow& row){return it->same(row.n);})) {
            rememberApp(*it);
            history_.push_back(NoticeRow{*it});
        }
    }
    std::sort(history_.begin(),history_.end(),[](const NoticeRow& a,const NoticeRow& b){
        return a.n.time != b.n.time ? a.n.time > b.n.time : a.n.id > b.n.id;
    });
    if (history_.size() > kNoticeCount) history_.resize(kNoticeCount);
    flushMissed();
    batchingNotices_ = false;
    saveAppNames();
    apply();
    invalidate();
}

void Island::testNotice(const Notice& in) {
    Notice n = in;
    if (n.time <= 0) // время не сообщили — пришло сейчас
        n.time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    rememberApp(n);
    history_.erase(std::remove_if(history_.begin(), history_.end(), [&](const NoticeRow& r) { return r.n.id == n.id; }), history_.end());
    history_.insert(history_.begin(), NoticeRow{n});
    if (history_.size() > kNoticeCount) history_.resize(kNoticeCount);
    // Пришло, пока раскрыта другая страница, — синяя точка на значке уведомлений в переключателе
    if (view_ == View::Expanded && page_ != Page::Notices) unseen_ |= 1 << (int)Page::Notices;
    // Список уведомлений открыт — новое появляется в нём, баннер не нужен
    if (!noticeAllowed(n) || (expanded_ && page_ == Page::Notices && view_ == View::Expanded)) {
        apply();
        return;
    }
    if (exclusiveFullscreen()) {
        if (std::find(missed_.begin(), missed_.end(), n.id) == missed_.end()) missed_.push_back(n.id);
        if (missed_.size() > 64) missed_.erase(missed_.begin());
        apply();
        return;
    }
    // Поток уведомлений одной программы — одним баннером: свежее заменяет прежнее, на значке — счётчик, вырез «толкается»
    for (Banner& b : banners_)
        if (b.kind == BannerKind::Notice && !n.aumid.empty() && b.notice.aumid == n.aumid &&
            !(noticeStage_ > 0 && noticeStageId_ == b.id)) {
            if (b.visibleSince && moveNotices()) {
                // Смена на месте: уходит то, что на виду (листают подряд, а новое ещё не проявилось, — прежнее, своим ходом)
                const auto& t = env_.cfg->theme().island;
                const bool mid = noticeSwapId_ == b.id && !noticeSwap_.resting() && noticeSwap_.value() < t.titleSwapIn;
                if (!mid) {
                    noticePrevTitle_ = !t.notifyPreview || b.notice.title.empty() ? b.notice.app : b.notice.title;
                    noticePrevBody_ = !t.notifyPreview ? lang::tr(L"Новое уведомление") : b.notice.body.empty() ? b.notice.app : noticeOneLine(b.notice.body);
                    noticeSwap_.setEpsilon(0.002);
                    noticeSwap_.snap(0);
                }
                noticeSwap_.setTarget(1, spring(env_.cfg->motion().island.artFade));
                noticeSwapId_ = b.id;
            }
            b.notice = n;
            ++b.count;
            textCache_.clear();
            widthCache_.clear();
            ++layoutGen_;
            marqueeCache_.clear();
            if (b.visibleSince) {
                const auto& mq = env_.cfg->motion().island;
                const double hold = banners_.size() > 1 ? std::min(mq.bannerHold, mq.bannerHoldQueued) : mq.bannerHold;
                b.hold = hold + (double)(GetTickCount64() - b.visibleSince) / 1000.0;
                if (HWND window = inputWindow()) SetTimer(window,kTimerBanner, ms(hold), nullptr);
                bump();
            }
            invalidate();
            return;
        }
    Banner b;
    b.kind = BannerKind::Notice;
    b.notice = n;
    pushBanner(std::move(b));
}

void Island::rememberApp(const Notice& n) {
    if (n.aumid.empty() || std::find(knownApps_.begin(), knownApps_.end(), n.aumid) != knownApps_.end()) return;
    if (knownApps_.size() >= 512) knownApps_.erase(knownApps_.begin());
    knownApps_.push_back(n.aumid);
    if (testMode() || testMedia_) return;
    if (onNoticeApp) onNoticeApp(n.aumid);
    // Список программ для «Системных настроек» → «Остров» → «Уведомления»
    if (n.aumid.size()>1024 || std::any_of(appNames_.begin(),appNames_.end(),[&](auto& a){return a.first==n.aumid;})) return;
    if (appNames_.size()>=512) appNames_.erase(appNames_.begin());
    appNames_.emplace_back(n.aumid,n.app.empty()?n.aumid:n.app.substr(0,512));
    appNamesDirty_=true;
    if (!batchingNotices_) saveAppNames();
}

void Island::saveAppNames() {
    if (!appNamesDirty_ || appNames_.empty()) return;
    // One merged write per batch. Keep only identifiers/display names.
    appNamesDirty_=!appNameWriter_.submit([apps=appNames_,path=appDataDir()+L"\\island-apps.json"] {
        const auto contents=readFileUtf8(path);
        Json root=Json::parse(contents);
        if (!root.isArray()) {
            if (!contents.empty()) return;
            root=Json::array();
        }
        std::unordered_map<std::string,bool> known;
        for (const auto& a:root.items()) known[a["aumid"].str("")]=true;
        bool changed=false;
        for (const auto& [id,name]:apps) {
            if (root.size()>=1024) break;
            auto key=narrow(id);
            if (!known.emplace(key,true).second) continue;
            Json item=Json::object();
            item.set("aumid",Json(key));
            item.set("name",Json(narrow(name)));
            root.push(std::move(item));
            changed=true;
        }
        if (changed) writeFileUtf8(path,root.dump());
    });
}

void Island::openNotice(const Notice& n) {
    if (testMedia_ || testMode()) {
        testActions_ += "notice ";
        return;
    }
    if (onOpenNotice) onOpenNotice(n); // чат, письмо — как нажатие на баннер Windows
    else if (onOpenApp) onOpenApp(n.aumid);
}

void Island::removeNotice(uint32_t id) {
    if (view_ == View::Expanded && page_ == Page::Notices && moveNotices())
        for (const NoticeRow& r : history_)
            if (r.n.id == id) {
                RowGhost g{r, r.placed ? (float)r.slot.value() : (float)(&r - history_.data())};
                g.row.hover.snap(0);
                g.fade.setTarget(0, spring(env_.cfg->motion().island.tileOut));
                rowGhosts_.push_back(std::move(g));
            }
    if (svc_.notices && !testMode() && !testMedia_)
        for (const auto& row : history_) if (row.n.id == id) svc_.notices->remove(row.n);
    forgetNotice(id);
    apply();
}

// ───────────────────────── ввод ─────────────────────────

void Island::onMouse(UINT msg, POINT p) {
    const auto& mo = env_.cfg->motion().island;
    const auto& t = env_.cfg->theme().island;
    HWND hit = inputWindow();
    // Раскладка — от верха экрана без зазора «Острова 2.0» (topGap): точку окна — туда же. У колеса в p — дельта, не точка
    if (msg != WM_MOUSEWHEEL && msg != WM_MOUSEHWHEEL && msg != WM_MOUSELEAVE) p.y -= (LONG)topGap();
    switch (msg) {
    case WM_MOUSEMOVE: {
        if (!inside_) {
            inside_ = true;
            hover_.setTarget(1, spring(mo.hover));
            KillTimer(hit, kTimerLeave);
            // Баннер уведомления и новой песни — как капсула с музыкой: подрастает, задержался курсор — раскрывается целиком
            Page page = Page::Media;
            if (!expanded_ && t.openOn == "hover" && (view_ == View::Idle || view_ == View::Compact || (view_ == View::Banner && bannerPage(page))))
                SetTimer(hit, kTimerHover, ms(mo.hoverDelay), nullptr);
            invalidate();
        }
        if (seeking_) {
            const RectF r = layers_.empty() ? shapeRect() : designRect(layers_.back());
            const MediaGeom g = mediaGeom(r);
            seekFraction_ = g.trackX1 > g.trackX0 ? clamp01(((float)p.x - g.trackX0) / (g.trackX1 - g.trackX0)) : 0;
            invalidate();
            break;
        }
        if (rulerDrag_) {
            // Линейка едет за курсором (тянут влево — время больше), за краями — с сопротивлением
            const float dx = (float)p.x - rulerX0_;
            if (std::abs(dx) > 3) rulerMoved_ = true;
            if (rulerMoved_) {
                double v = rulerV0_ - dx / std::max(1.0f, px(t.rulerPitch));
                const double hi = std::max(1.0f, t.rulerMax);
                if (v < 1) v = 1 - (1 - v) * 0.3;
                if (v > hi) v = hi + (v - hi) * 0.3;
                pick_.snap(v);
                invalidate();
            }
            break;
        }
        if (pressed_.kind != Hit::None && ((GetKeyState(VK_LBUTTON) & 0x8000) || testEvent())) {
            const int dx = p.x - pressAt_.x, dy = p.y - pressAt_.y;
            const int slop = GetSystemMetrics(SM_CXDRAG);
            if ((pressed_.kind == Hit::Tile || pressed_.kind == Hit::Thumb) && (std::abs(dx) > slop || std::abs(dy) > slop)) {
                const Hit was = pressed_;
                pressed_ = Hit{};
                press_.setTarget(0, spring(mo.pressUp));
                btnPress_.setTarget(0, spring(mo.buttonUp));
                if (was.kind == Hit::Tile) shelfDragOut(was.index);
                else if (!banners_.empty() && !banners_.front().path.empty()) dragOutPath(banners_.front().path); // файл из баннера — куда угодно
                break;
            }
            if (pressed_.kind == Hit::Banner && (std::abs(dx) > slop || dy < -slop)) {
                // Скорость руки — по двум последним положениям, сглаженная (Windows шлёт движения неровно)
                const auto now = std::chrono::steady_clock::now();
                const double gap = swipeAt_.time_since_epoch().count() ? std::chrono::duration<double>(now - swipeAt_).count() : 0.0;
                const float wasX = swipe_, wasY = swipeYRaw_;
                swipeAt_ = now;
                // Баннер тянут: вбок — уходит в сторону, вверх — «втягивается» обратно в вырез
                if (std::abs(dx) >= -dy) {
                    swipe_ = (float)dx;
                    swipeX_.snap(swipe_);
                    swipeYRaw_ = 0;
                } else {
                    swipeYRaw_ = (float)std::min(0, dy);
                    swipeY_.snap(swipeYRaw_ * 0.6f); // с сопротивлением, как резинка
                    swipe_ = 0;
                }
                if (gap > 0.001 && gap < 0.1) {
                    swipeVelX_ = 0.6f * (float)((swipe_ - wasX) / gap) + 0.4f * swipeVelX_;
                    swipeVelY_ = 0.6f * (float)((swipeYRaw_ - wasY) / gap) + 0.4f * swipeVelY_;
                } else if (gap >= 0.1) {
                    swipeVelX_ = swipeVelY_ = 0; // рука стояла — броска нет
                }
                updateHit();
                invalidate();
                break;
            }
        }
        const Hit now = hitAt(p);
        if (transferFocus_ && (now.kind==Hit::Transfer || now.kind==Hit::SaveTransfer)) {transferFocus_=0;invalidate();}
        if (!(now == hot_)) {
            hot_ = now;
            for (int i = 0; i < 10; ++i) hotGlow_[i].setTarget(hot_.kind == Hit::Button && hot_.index == i ? 1 : 0, spring(mo.hover));
            for (int i=0;i<int(std::size(tabHot_));++i) tabHot_[i].setTarget(hot_.kind == Hit::Tab && hot_.index == i ? 1 : 0, spring(mo.hover));
            clearHot_.setTarget(hot_.kind == Hit::Clear ? 1 : 0, spring(mo.hover));
            startHot_.setTarget(hot_.kind == Hit::Preset ? 1 : 0, spring(mo.hover));
            seekGrow_.setTarget(hot_.kind == Hit::Seek ? 1 : 0, spring(mo.hover));
            invalidate();
        }
        break;
    }
    case WM_MOUSELEAVE:
        inside_ = false;
        hot_ = Hit{};
        btnPress_.setTarget(0, spring(mo.buttonUp));
        hover_.setTarget(0, spring(mo.hover));
        seekGrow_.setTarget(0, spring(mo.hover));
        for (auto& g : hotGlow_) g.setTarget(0, spring(mo.hover));
        for (auto& g : tabHot_) g.setTarget(0, spring(mo.hover));
        clearHot_.setTarget(0, spring(mo.hover));
        startHot_.setTarget(0, spring(mo.hover));
        KillTimer(hit, kTimerHover);
        if ((expanded_ && !keyboard_) || revealed_) SetTimer(hit, kTimerLeave, ms(mo.leaveDelay), nullptr);
        if (noticeStage_ == 1) setNoticeStage(0); // поле ответа остаётся: в нём печатают
        invalidate();
        break;
    case WM_LBUTTONDOWN:
        pressed_ = hitAt(p);
        pressAt_ = p;
        // Нажали по виду, который уже проявился целиком (а не по капсуле, которая как раз раскрывается от наведения)
        pressSettled_ = !layers_.empty() && !layers_.back().leaving && layers_.back().view == view_ && layers_.back().presence.value() > 0.95;
        swipe_ = 0;
        swipeYRaw_ = 0;
        if (pressed_.kind == Hit::Body || pressed_.kind == Hit::Banner || pressed_.kind == Hit::Bubble) press_.setTarget(1, spring(mo.press));
        if (pressed_.kind == Hit::Field && reply_.mouseDown((float)p.x, GetKeyState(VK_SHIFT) < 0) != TextEdit::Result::Ignored) {
            replyBlink_.restart(); // курсор ответа — по месту щелчка
            invalidate();
        }
        // Плитка, строка и обложка — тоже отзываются нажатием (чуть сжимаются) [аудит 05.11: самые нажимаемые — «мёртвые»]
        if (pressed_.kind == Hit::Button || pressed_.kind == Hit::Preset || pressed_.kind == Hit::Clear || pressed_.kind == Hit::Tab ||
            pressed_.kind == Hit::TileClose || pressed_.kind == Hit::RowClose || pressed_.kind == Hit::ShelfArrow || pressed_.kind == Hit::Tile ||
            pressed_.kind == Hit::Row || pressed_.kind == Hit::Art) {
            pressGlass_ = pressed_;
            btnPress_.setTarget(1, spring(mo.buttonDown));
        }
        if (pressed_.kind == Hit::Seek) {
            seeking_ = true;
            seekGrow_.setTarget(1, spring(mo.hover));
            onMouse(WM_MOUSEMOVE, p);
        }
        if (pressed_.kind == Hit::Ruler) {
            rulerDrag_ = true;
            rulerMoved_ = false;
            rulerX0_ = (float)p.x;
            rulerV0_ = pick_.value();
            pick_.snap(rulerV0_);
        }
        invalidate();
        break;
    case WM_LBUTTONUP: {
        // Отпустили — своей, мягче нажатия, пружиной [аудит 05.11: одна пружина туда и обратно — механично рядом с кнопками]
        press_.setTarget(0, spring(mo.pressUp));
        btnPress_.setTarget(0, spring(mo.buttonUp));
        const Hit was = pressed_;
        pressed_ = Hit{};
        if (rulerDrag_) {
            // Отпустили — к ближайшей минуте пружиной; просто щелчок — к делению под курсором
            rulerDrag_ = false;
            double v = pick_.value();
            if (!rulerMoved_) {
                const RectF r = layers_.empty() ? shapeRect() : designRect(layers_.back());
                v += ((float)p.x - r.cx()) / std::max(1.0f, px(t.rulerPitch));
                nudgeRuler(); // линейка едет к делению — деления под указателем вспыхивают по пути
            }
            pick_.setTarget(std::clamp(std::round(v), 1.0, (double)std::max(1.0f, t.rulerMax)), spring(mo.tab));
            if (testMode()) testActions_ += "ruler ";
            invalidate();
            break;
        }
        if (seeking_) {
            seeking_ = false;
            const double to = seekFraction_ * media_.duration;
            if (testMedia_) testActions_ += "seek ";
            else if (svc_.media) svc_.media->seek(to);
            media_.position = to;
            media_.positionAt = GetTickCount64();
            seekAt_ = media_.positionAt; // пока программа не догонит — полоса стоит на новом месте (takeTimeline)
            seekGrow_.setTarget(hot_.kind == Hit::Seek ? 1 : 0, spring(mo.hover));
        } else if (was.kind == Hit::Banner &&
                   (std::abs(swipe_) > px(48) || swipeYRaw_ < -px(20) ||
                    (std::abs(swipe_) > px(8) && std::abs(swipeVelX_) > px((float)mo.swipeFlick) && swipeVelX_ * swipe_ > 0) ||
                    (swipeYRaw_ < -px(8) && swipeVelY_ < -px((float)mo.swipeFlick)))) {
            // Смахнули (или бросили — короче порога, но быстро): остров — вырез, улететь ему некуда — форма уходит дальше с
            // той скоростью, с какой её бросили, и пружиной возвращается, сжимаясь, к середине. Следующий баннер очереди — с
            // середины [аудит 05.11: цель «на 160 вбок» сразу перебивалась, а при очереди так и оставалась — следующий баннер
            // вставал сдвинутым]
            swipeX_.setVelocity(swipeVelX_);
            swipeY_.setVelocity(swipeVelY_ * 0.6f);
            if (testMode()) testActions_ += "swipe ";
            dismissBanner();
            swipeX_.setTarget(0, spring(mo.close));
            swipeY_.setTarget(0, spring(mo.close));
        } else if (was.kind != Hit::None && hitAt(p) == was) {
            swipeX_.setTarget(0, spring(mo.close));
            swipeY_.setTarget(0, spring(mo.close));
            act(was, p);
        } else {
            // Отпустили, не смахнув, — назад с той скоростью, с какой отпустили
            swipeX_.setVelocity(swipeVelX_);
            swipeY_.setVelocity(swipeVelY_ * 0.6f);
            swipeX_.setTarget(0, spring(mo.close));
            swipeY_.setTarget(0, spring(mo.close));
        }
        swipe_ = 0;
        swipeYRaw_ = 0;
        swipeVelX_ = swipeVelY_ = 0;
        swipeAt_ = {};
        invalidate();
        break;
    }
    case WM_RBUTTONUP: {
        const Hit h = hitAt(p);
        const POINT screen = toScreen((float)p.x, (float)p.y);
        if (h.kind == Hit::Transfer || h.kind == Hit::SaveTransfer) {
            transferMenu(h.index,screen);
            break;
        }
        if (h.kind == Hit::Tile) {
            shelfMenu(h.index, screen);
            break;
        }
        if (!onMenu) break;
        // Меню острова: то, чего не видно без событий (таймер, полка, уведомления), и настройки
        auto item = [](const wchar_t* title, const char* icon, std::function<void()> fn) {
            MenuItem m;
            m.title = lang::tr(title);
            m.icon = icon;
            m.raw = true;
            m.action = std::move(fn);
            return m;
        };
        std::vector<MenuItem> items;
        if (t.timer) items.push_back(item(L"Таймер", "timer", [this] { openPage(Page::Timer); }));
        if (t.timer) items.push_back(item(L"Секундомер", "stopwatch", [this] { openStopwatch(); }));
        if (hasPage(Page::Downloads)) items.push_back(item(L"Загрузки","arrow.down.circle",[this] {openPage(Page::Downloads);}));
        if (t.shelf && shelfAvailable()) items.push_back(item(L"Полка", "tray.and.arrow.down", [this] { openExpanded(Page::Shelf); }));
        if (t.notifications && !history_.empty()) items.push_back(item(L"Уведомления", "bell", [this] { openExpanded(Page::Notices); }));
        if (!items.empty()) items.push_back(MenuItem::sep());
        items.push_back(item(L"Настройки острова…", "gearshape", [this] {
            if (onOpenSettings) onOpenSettings();
        }));
        // Меню, а не раскрытие: наведение успело взвести раскрытие — карточка вылезала из-под меню [M живая запись 03.11].
        // Свёрнутый — меню под вырезом, как у значков строки меню Mac (было поверх капсулы, у курсора); раскрытый — у курсора
        KillTimer(hit, kTimerHover);
        POINT at = screen;
        if (view_ != View::Expanded) at = toScreen((float)p.x, shapeRect().h + px(5));
        onMenu(std::move(items), at);
        break;
    }
    case WM_MOUSEWHEEL: {
        const float delta = (float)p.x / WHEEL_DELTA;
        POINT c{};
        GetCursorPos(&c);
        // Над шапкой (переключатель страниц) — листает страницы
        const bool inBand = (float)(c.y - contentRect().top) - topGap() < pageTop();
        if (view_ == View::Expanded && page_ == Page::Timer && timerTotal_ <= 0 && !inBand) {
            // Выбор времени: колесо крутит линейку — по минуте за щелчок (вниз — больше)
            wheelPick_ += delta;
            const double step = std::trunc(wheelPick_);
            if (step != 0) {
                wheelPick_ -= (float)step;
                pick_.setTarget(std::clamp(std::round(pick_.target()) - step, 1.0, (double)std::max(1.0f, t.rulerMax)), spring(mo.tab));
                nudgeRuler();
                invalidate();
            }
        } else if (view_ == View::Expanded && (inBand || page_ == Page::Media || page_ == Page::Timer || page_==Page::Stopwatch)) {
            // Над шапкой (и на страницах без прокрутки) колесо листает страницы — по целому щелчку
            wheelAcc_ += delta;
            if (std::abs(wheelAcc_) >= 1) {
                flipPage(wheelAcc_ > 0 ? -1 : 1);
                wheelAcc_ = 0;
            }
        } else if (view_ == View::Expanded && page_ == Page::Shelf) {
            // Ряд шире полки — прокрутка (по нынешней ширине формы: с переключателем страниц она общая на все)
            shelfScroll_ = std::clamp(shelfScroll_ - delta * px(t.tile + t.tileGap), 0.0f, shelfMaxScroll());
            invalidate();
        } else if (view_ == View::Expanded && page_ == Page::Downloads) {
            transferWheel_-=delta;
            if(const int steps=int(transferWheel_)) { transferWheel_-=steps;scrollTransfers(steps); }
        } else if (view_ == View::Expanded && page_ == Page::Notices) {
            const float maxScroll = std::max(0.0f, (float)history_.size() - t.notesRows) * px(t.notesRow);
            noticeScroll_ = std::clamp(noticeScroll_ - delta * px(t.notesRow), 0.0f, maxScroll);
            invalidate();
        }
        break;
    }
    case WM_MOUSEHWHEEL: {
        // Горизонтальная прокрутка (тачпад двумя пальцами, наклон колеса) — листает страницы. Над рядом полки, который длиннее
        // её, — прокручивает ряд, как любой горизонтальный ряд у Apple [M 03.11: свайп по полке перелистывал на уведомления]
        if (view_ != View::Expanded) break;
        {
            POINT c{};
            GetCursorPos(&c);
            const bool inBand = (float)(c.y - contentRect().top) - topGap() < pageTop();
            if (page_ == Page::Timer && timerTotal_ <= 0 && !inBand) {
                wheelPick_ += (float)p.x / WHEEL_DELTA;
                const double step = std::trunc(wheelPick_);
                if (step != 0) {
                    wheelPick_ -= (float)step;
                    pick_.setTarget(std::clamp(std::round(pick_.target()) + step, 1.0, (double)std::max(1.0f, t.rulerMax)), spring(mo.tab));
                    nudgeRuler();
                    invalidate();
                }
                break;
            }
            if (page_ == Page::Shelf && !inBand && shelfMaxScroll() > 0.5f) {
                shelfScroll_ = std::clamp(shelfScroll_ + (float)p.x / WHEEL_DELTA * px(t.tile + t.tileGap), 0.0f, shelfMaxScroll());
                invalidate();
                break;
            }
        }
        wheelAcc_ += (float)p.x / WHEEL_DELTA;
        if (std::abs(wheelAcc_) >= 1) {
            flipPage(wheelAcc_ > 0 ? 1 : -1);
            wheelAcc_ = 0;
        }
        break;
    }
    default: break;
    }
}

void Island::act(const Hit& h, POINT p) {
    // Нажатие — только по виду, который уже проявился: во время смены вида кнопки прежнего не срабатывают
    // (Переключатель страниц — в шапке, она не уходит при смене страницы: его нажатия работают и тогда)
    const bool tabLive = h.kind == Hit::Tab && headerShow_.value() > 0.5;
    if (h.kind != Hit::Body && h.kind != Hit::Bubble && !tabLive && !layers_.empty() && layers_.back().presence.value() < 0.5) return;
    switch (h.kind) {
    case Hit::Body:
        if (view_ == View::Capture && capture_.live) {
            closeLivePopover(); // [≈ Kadr] мимо окошка — закрыть его
        } else if (view_ == View::Idle || view_ == View::Compact || view_ == View::Hud) {
            openExpanded(view_ == View::Compact ? pageFor(primary()) : pageFor(Act::None));
        } else if (view_ == View::Expanded && page_ == Page::Media && media_.has && pressSettled_) {
            // Программа музыки — только по карточке, нажатой уже раскрытой: навели и сразу щёлкнули, чтобы раскрыть, а
            // наведение раскрыло раньше — такой щелчок окно музыки не открывает [M 03.11]
            if (testMedia_) testActions_ += "open ";
            else if (onOpenApp) onOpenApp(media_.appId);
        }
        break;
    case Hit::Art:
        if (!pressSettled_) break;
        if (testMedia_ || testMode()) testActions_ += "open ";
        else if (onOpenApp) onOpenApp(media_.appId);
        break;
    case Hit::Bubble: openExpanded(pageFor(static_cast<Act>(h.index)));break;
    case Hit::Transfer: case Hit::SaveTransfer: useTransfer(h.index,h.kind==Hit::SaveTransfer);break;
    case Hit::Tab: {
        const auto ps = pages();
        if (h.index >= 0 && h.index < (int)ps.size()) showPage(ps[h.index]);
        break;
    }
    case Hit::ShelfArrow: {
        // На страницу ряда дальше: сколько плиток видно целиком, без одной — она остаётся на виду (видно, откуда пришли)
        const auto& t = env_.cfg->theme().island;
        const float step = px(t.tile + t.tileGap), room = (float)w_.target() - 2 * px(t.margin);
        const float n = std::max(1.0f, std::floor((room + px(t.tileGap)) / step) - 1);
        shelfScroll_ = std::clamp(shelfScroll_ + (h.index == 0 ? -n : n) * step, 0.0f, shelfMaxScroll());
        if (testMode() || testMedia_) testActions_ += "shelf-scroll ";
        invalidate();
        break;
    }
    case Hit::Board: switchBoard(unsigned(h.index));break;
    case Hit::ShelfMore: shelfMore(toScreen(float(p.x),float(p.y))); break;
    case Hit::TileClose:
        if (h.index >= 0 && h.index < (int)shelf_.size()) {
            if (testMode() || testMedia_) testActions_ += "untile ";
            shelfRemove({h.index});
        }
        break;
    case Hit::Clear:
        if(page_==Page::Downloads) {
            finished_.clear();
            unseen_&=~(1<<int(Page::Downloads));
            transferFocus_=transferIndex_=0;transferWheel_=0;
            textCache_.clear();widthCache_.clear();
            apply();
        } else if (page_ == Page::Shelf) {
            if (testMode() || testMedia_) testActions_ += "clear ";
            shelfAction(5);
        } else if (page_ == Page::Notices) {
            for (const NoticeRow& r : history_)
                if (svc_.notices && !testMode() && !testMedia_) svc_.notices->remove(r.n);
            clearNotifications();
            if (testMode() || testMedia_) testActions_ += "clear ";
            apply();
        }
        break;
    case Hit::Banner: {
        if (banners_.empty()) break;
        const Banner b = banners_.front();
        switch (b.kind) {
        case BannerKind::Notice:
            // [пользователь 16.11, как на iPhone] первое нажатие — поле ответа (если программа его даёт), второе — чат
            if (noticeStage_ != 2 && env_.cfg->theme().island.notifyReply && b.notice.canReply) {
                if (testMode() || testMedia_) testActions_ += "reply-field ";
                setNoticeStage(2);
                return;
            }
            if (noticeStage_ == 2 && replyInvalid_) { dismissBanner(); return; }
            if (noticeStage_ == 2) leaveReply();
            openNotice(b.notice);
            break;
        case BannerKind::Track:
            // Сначала плеер, потом баннер прочь: иначе на миг цель формы — капсула, и обложка ехала не из баннера, а из неё
            openExpanded(Page::Media);
            dismissBanner();
            return;
        case BannerKind::Screenshot: // снимок и запись — открыть (правят — до снимка, «вживую»)
        case BannerKind::Download:
            if (testMode()) testActions_ += "open ";
            else if (!b.path.empty()) openShellPath(b.path);
            break;
        case BannerKind::Device:
            if(testMode()) testActions_+="device ";
            else openShellPath(b.source==EventSource::Audio?L"ms-settings:sound":
                               b.source==EventSource::Network?L"ms-settings:network":
                               b.source==EventSource::Power?L"ms-settings:powersleep":
                               b.source==EventSource::Usb?L"ms-settings:usb":L"ms-settings:bluetooth");
            break;
        case BannerKind::TimerDone:
            dismissBanner();
            openPage(Page::Timer); // ещё раз — выбрать время
            return;
        default: break;
        }
        dismissBanner();
        break;
    }
    case Hit::Field:
        // Поле ответа: курсор — по месту щелчка, фокус — снова острову (могли щёлкнуть в другую программу и вернуться)
        if (HWND w = inputWindow(); w && !testMode()) {
            SetForegroundWindow(w);
            SetFocus(w);
        }
        replyBlink_.restart();
        invalidate();
        break;
    case Hit::Thumb:
        if (!banners_.empty() && !banners_.front().path.empty()) {
            const Banner& b = banners_.front();
            if (testMode()) {
                testActions_ += "open ";
            } else {
                openShellPath(b.path);
            }
        }
        dismissBanner();
        break;
    case Hit::Button: {
        const int i = h.index;
        if (view_ == View::Capture && capture_.live) {
            // Плашка «вживую» (IslandLive.cpp): инструменты, окошки, действия
            if (testMode() || testMedia_) testActions_ += "live" + std::to_string(i) + " ";
            liveClick(i);
            break;
        }
        if (view_ == View::Capture) {
            // Идёт запись: единственная кнопка — «стоп»
            if (testMode() || testMedia_) testActions_ += "capture" + std::to_string(i) + " ";
            if (capture_.recording && i == 0 && onRecordStop) onRecordStop();
            break;
        }
        if (view_ == View::Banner && !banners_.empty()) {
            const Banner b = banners_.front();
            if (b.kind == BannerKind::Screenshot && !shotIsVideo(b) && !b.path.empty()) {
                // Снимок: «Скопировать текст» (Live Text) и «⋯»; меню держит баннер, пока открыто
                if (i == 0) {
                    if (testMode() || testMedia_) testActions_ += "text ";
                    if (onShotText) onShotText(b.path);
                } else {
                    if (testMode() || testMedia_) testActions_ += "shotmenu ";
                    const auto buttons = bannerButtons(designRect(layers_.back()), b);
                    if (buttons.size() > 1) shotMenu(b.path, toScreen(buttons[1].x, buttons[1].bottom() + px(6)));
                    break;
                }
                dismissBanner();
                break;
            }
            if ((b.kind == BannerKind::Download || b.kind == BannerKind::Screenshot) && !b.path.empty()) {
                if (i == 0) {
                    if (testMode()) testActions_ += "reveal ";
                    else revealInExplorer(b.path);
                } else if (i == 1) {
                    shelfAdd({b.path});
                }
            }
            dismissBanner();
            break;
        }
        if (view_ != View::Expanded) break;
        switch (page_) {
        case Page::Media:
            if (i == 3) {
                // Вывод звука — меню «Звук» под кнопкой (устройства и громкость), как AirPlay у Apple
                if (testMode() || testMedia_) testActions_ += "output ";
                if (onAudioOutput && !testMode() && !layers_.empty()) {
                    const RectF o = outputRect(designRect(layers_.back()));
                    onAudioOutput(toScreen(o.cx(), o.bottom() + px(6)));
                }
            } else {
                mediaCommand(i);
            }
            break;
        case Page::Timer:
            if (timerTotal_ > 0) {
                if (i == 0) { // пауза / продолжить
                    if (timerPaused_ >= 0) {
                        timerEnd_ = GetTickCount64() + (ULONGLONG)(timerPaused_ * 1000.0);
                        SetTimer(inputWindow(), kTimerFinish, ms(timerPaused_), nullptr);
                        timerPaused_ = -1;
                    } else {
                        timerPaused_ = timerRemaining();
                        if (auto w=inputWindow()) KillTimer(w,kTimerFinish);
                    }
                    apply();
                } else {
                    stopTimer();
                }
            }
            break;
        case Page::Stopwatch:
            if (stopwatchOn_) {
                if (i == 0) {
                    if (stopwatchRunning_) {
                        stopwatchAcc_ = stopwatchElapsed();
                        stopwatchRunning_ = false;
                    } else {
                        stopwatchStart_ = std::chrono::steady_clock::now();
                        stopwatchRunning_ = true;
                    }
                } else {
                    stopwatchOn_ = stopwatchRunning_ = false;
                    stopwatchAcc_ = 0;
                }
                apply();
            }
            break;
        default: break;
        }
        break;
    }
    case Hit::Preset: {
        // «Запустить таймер» — на время с линейки (целые минуты)
        startTimer(std::clamp(std::round(pick_.target()), 1.0, (double)std::max(1.0f, env_.cfg->theme().island.rulerMax)) * 60.0);
        // [M IMG_3027] у Apple идущий таймер после запуска держится раскрытым ≈ 2.7 с; капсула меньше выбора — курсор часто
        // уже за ней, и без этого карточка сворачивалась сразу
        holdOpenUntil_ = GetTickCount64() + (ULONGLONG)(env_.cfg->motion().island.startHold * 1000.0);
        armLeave(env_.cfg->motion().island.startHold);
        break;
    }
    case Hit::Tile: {
        if (h.index < 0 || h.index >= (int)shelf_.size()) break;
        // Двойное нажатие — открыть; Ctrl — добавить к выбору; просто нажатие — выбрать только эту
        const ULONGLONG now = GetTickCount64();
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool shift=(GetKeyState(VK_SHIFT)&0x8000)!=0;
        if (!ctrl && !shift && lastShelfPath_ == shelf_[h.index].path && now - lastShelfClick_ < GetDoubleClickTime()) {
            if (testMode()) testActions_ += "open ";
            shelfLaunch(h.index);
            lastShelfPath_.clear();
            break;
        }
        lastShelfClick_ = now;
        lastShelfPath_ = ctrl || shift ? L"" : shelf_[h.index].path;
        selectTile(h.index,ctrl,shift);
        if(!testMode() && inputWindow()) {
            SetForegroundWindow(inputWindow());SetFocus(inputWindow());
            keyboard_=GetFocus()==inputWindow();
        }
        break;
    }
    case Hit::Row:
        if (h.index >= 0 && h.index < (int)history_.size()) openNotice(history_[h.index].n);
        break;
    case Hit::RowClose:
        if (h.index >= 0 && h.index < (int)history_.size()) removeNotice(history_[h.index].n.id);
        break;
    default: break;
    }
}

bool Island::onKeyMsg(UINT msg, WPARAM wp) {
    if (noticeStage_ == 2 && view_ == View::Banner) {
        if (msg == WM_KEYDOWN) replyKey((UINT)wp);
        else if (msg == WM_CHAR) replyChar((wchar_t)wp);
        return msg == WM_KEYDOWN || msg == WM_CHAR;
    }
    if (msg != WM_KEYDOWN || !expanded_) return false;
    if(page_==Page::Shelf && shelfKey(UINT(wp))) return true;
    switch (wp) {
    case VK_ESCAPE:
        expanded_ = keyboard_ = false;
        apply();
        return true;
    case VK_LEFT:
    case VK_RIGHT:
        flipPage(wp == VK_RIGHT ? 1 : -1);
        return true;
    case VK_UP:
    case VK_DOWN:
    case VK_RETURN:
        return transferKey(UINT(wp));
    case VK_SPACE:
        if (page_ == Page::Media) mediaCommand(1);
        else if ((page_==Page::Timer && timerTotal_>0) || page_==Page::Stopwatch) act({Hit::Button,0},{});
        return true;
    case VK_DELETE:
        if (page_ == Page::Shelf && !shelfSelection().empty()) shelfAction(4);
        return true;
    default: return false;
    }
}

void Island::replyKey(UINT vk) {
    if (noticeStage_ != 2) return;
    if (vk == VK_ESCAPE) {
        setNoticeStage(0);
        return;
    }
    if (vk == VK_RETURN) {
        sendReply();
        return;
    }
    if (replyPending_) return;
    if (reply_.keyDown(vk, testMode() ? 0 : -1) != TextEdit::Result::Ignored) {
        replyBlink_.restart();
        invalidate();
    }
}

void Island::replyChar(wchar_t c) {
    if (noticeStage_ != 2 || replyPending_ || c == L'\r' || c == L'\n' || c == 27) return; // Enter и Esc — в replyKey
    if (reply_.character(c) != TextEdit::Result::Ignored) {
        replyBlink_.restart();
        invalidate();
    }
}

void Island::setNoticeStage(int stage) {
    if (banners_.empty() || banners_.front().kind != BannerKind::Notice) stage = 0;
    const bool wasReply = noticeStage_ == 2;
    if (wasReply && replyInvalid_ && stage != 2) {
        dismissBanner(); // закрытый источник больше нельзя открыть по старому ID
        return;
    }
    noticeStage_ = stage;
    noticeStageId_ = stage ? banners_.front().id : 0;
    if (stage == 2 && !wasReply) {
        replyInvalid_ = false;
        reply_.reset(L"");
        if (HWND w = inputWindow()) replyBlink_.start(w,kTimerCaret,env_.cfg->motion().caretBlink);
        // Печатать — в остров: фокус ему (нажали сами — Windows даёт), потом — обратно тому, кто был впереди
        if (HWND w = inputWindow(); w && !testMode()) {
            replyPrevForeground_ = GetForegroundWindow();
            SetForegroundWindow(w);
            SetFocus(w);
        }
        TLOG("island: reply field opened");
    } else if (stage != 2 && wasReply) {
        leaveReply();
    }
    apply();
}

void Island::leaveReply() {
    replyPending_ = 0;
    replyInvalid_ = false;
    reply_.reset(L"");
    replyBlink_.stop();
    HWND prev = replyPrevForeground_;
    replyPrevForeground_ = nullptr;
    if (prev && IsWindow(prev) && !testMode() && GetForegroundWindow() == inputWindow()) SetForegroundWindow(prev);
}

void Island::sendReply() {
    if (!replying() || replyPending_ || banners_.empty()) return;
    const auto& front = banners_.front();
    if (front.kind != BannerKind::Notice || front.id != noticeStageId_ || replyInvalid_) {
        showHud(Hud::Info,0,false,lang::tr(L"Сообщение уже закрыто"),IslandIcon::Bell);
        return;
    }
    auto text = reply_.text();
    while (!text.empty() && iswspace(text.back())) text.pop_back();
    const auto first = std::find_if_not(text.begin(),text.end(),[](wchar_t ch){return iswspace(ch) != 0;});
    text.erase(text.begin(),first);
    if (text.empty()) return;
    if (++replyRequest_ == 0) ++replyRequest_;
    replyPending_ = replyRequest_;
    if (testMode() || testMedia_) {
        testActions_ += "reply ";
        replyResult(replyPending_,true);
    } else if (!onReplyNotice || !onReplyNotice(front.notice,text,replyPending_)) replyResult(replyPending_,false);
    invalidate();
}

void Island::replyResult(uint32_t request, bool ok) {
    if (!request || request != replyPending_) return;
    replyPending_ = 0;
    if (ok) {
        if (replying() && !banners_.empty() && banners_.front().id == noticeStageId_) dismissBanner();
    } else {
        showHud(Hud::Info,0,false,lang::tr(L"Не удалось ответить"),IslandIcon::Bell);
        invalidate(); // черновик остаётся доступным
    }
}

void Island::onActivated(bool active) {
    // Поле ответа: фокус ушёл в другую программу — пустое закрывается, набранное ждёт (вернуться — щелчком по полю)
    if (!active && noticeStage_ == 2 && reply_.empty() && !testMode()) {
        replyPrevForeground_ = nullptr;
        setNoticeStage(inside_ ? 1 : 0);
    }
    if (!active && keyboard_) {
        keyboard_ = false;
        if (!inside_) {
            expanded_ = false;
            apply();
        }
    }
}

void Island::toggleFromKeyboard() {
    if (expanded_) {
        expanded_ = keyboard_ = false;
        apply();
        return;
    }
    if (pages().empty()) timerPicker_ = env_.cfg->theme().island.timer; // пусто — хотя бы таймер
    keyboard_ = true;
    openExpanded(pageFor(primary()));
    if (!expanded_) {
        keyboard_ = false;
        return;
    }
    if (HWND hit = inputWindow()) {
        SetForegroundWindow(hit);
        SetFocus(hit);
    }
}

void Island::openStopwatch() {
    if (!env_.cfg->theme().island.timer) return;
    if (!stopwatchOn_) startStopwatch();
    keyboard_=false;
    if (suppressed_) apply();
    else openExpanded(Page::Stopwatch);
}

void Island::openPage(Page page, bool focus) {
    if (page==Page::Stopwatch && !stopwatchOn_) {openStopwatch();return;}
    if (page == Page::Timer && timerTotal_ <= 0) {
        timerPicker_ = true;
        timerMode_.snap(0);
        if (!pickInit_) {
            pickInit_ = true;
            pick_.snap(std::clamp(std::round((double)env_.cfg->theme().island.rulerDefault), 1.0, (double)std::max(1.0f, env_.cfg->theme().island.rulerMax)));
        }
    }
    keyboard_ = focus;
    openExpanded(page);
    if (focus && expanded_)
        if (HWND hit = inputWindow()) SetForegroundWindow(hit);
}

void Island::testOpen(View view, Page page) {
    switch (view) {
    case View::Expanded:
        if (page == Page::Timer && timerTotal_<=0) timerPicker_ = true;
        expanded_ = true;
        dropping_ = false;
        page_ = page;
        break;
    case View::Drop:
        expanded_ = false;
        dropping_ = true;
        break;
    default:
        expanded_ = false;
        dropping_ = false;
        break;
    }
    apply();
}

void Island::onHide() {
    view_ = View::None;
    inside_ = false;
    hot_ = pressed_ = Hit{};
    seeking_ = false;
    rulerDrag_ = false; // иначе линейка, которую тянули при уходе острова, при следующем раскрытии ехала бы за курсором
    hover_.snap(0);
    press_.snap(0);
    layers_.clear();
    if (HWND hit = inputWindow())
        for (UINT_PTR id : {kTimerHover, kTimerLeave, kTimerWave, kTimerWaveStep, kTimerTick, kTimerTransfer, kTimerHud}) KillTimer(hit, id);
    if (svc_.spectrum) svc_.spectrum->setActive(false);
    gap_ = -1;
    updateGap();
    updateEdge();
}

void Island::onCaptureLost() {
    // Мышь отняли посреди нажатия (Win, Alt+Tab, окно UAC): WM_LBUTTONUP не придёт. Прежде линейка таймера и полоса перемотки
    // так и ехали за курсором без нажатой кнопки, баннер оставался сдвинутым [аудит 09.11]. Заканчиваем как при отпускании, но
    // без щелчка: деление под курсором не выбирается, перемотка не применяется. Зовётся и после обычного отпускания (и перед
    // выносом файла с полки — ReleaseCapture) — тогда всё уже сброшено, и здесь ничего не меняется
    const auto& mo = env_.cfg->motion().island;
    const auto& t = env_.cfg->theme().island;
    bool held = false;
    if (rulerDrag_) {
        rulerDrag_ = false;
        pick_.setTarget(std::clamp(std::round(pick_.value()), 1.0, (double)std::max(1.0f, t.rulerMax)), spring(mo.tab)); // к ближайшей минуте
        held = true;
    }
    if (seeking_) {
        seeking_ = false;
        seekGrow_.setTarget(hot_.kind == Hit::Seek ? 1 : 0, spring(mo.hover));
        held = true;
    }
    if (pressed_.kind != Hit::None) {
        pressed_ = Hit{};
        held = true;
    }
    if (!held) return;
    press_.setTarget(0, spring(mo.pressUp));
    btnPress_.setTarget(0, spring(mo.buttonUp));
    swipeX_.setTarget(0, spring(mo.close));
    swipeY_.setTarget(0, spring(mo.close));
    swipe_ = swipeYRaw_ = 0;
    swipeVelX_ = swipeVelY_ = 0;
    swipeAt_ = {};
    // Уход курсора, пока мышь была захвачена, окно пропустило (GlassPopup) — курсор уже не над островом: как уход
    POINT c{};
    if (inside_ && GetCursorPos(&c) && WindowFromPoint(c) != inputWindow()) onMouse(WM_MOUSELEAVE, POINT{-1, -1});
    updateHit();
    invalidate();
}

void Island::setTitleForAccessibility() {
    // Экранный диктор читает имя окна ввода: что сейчас на острове
    std::wstring name = lang::tr(L"Остров");
    switch (view_) {
    case View::Compact:
        if (primary() == Act::Media && media_.has) name += L": " + media_.title + (media_.artist.empty() ? L"" : L" — " + media_.artist);
        else if (primary() == Act::Timer) name += L": " + lang::tr(L"Таймер");
        else if (primary() == Act::Stopwatch) name += L": " + lang::tr(L"Секундомер");
        else if (primary() == Act::Download) name += L": " + lang::tr(L"Загрузка");
        break;
    case View::Banner:
        if (!banners_.empty() && banners_.front().kind == BannerKind::Notice)
            name += L": " + banners_.front().notice.app + L" — " + banners_.front().notice.title;
        break;
    case View::Capture: name += L": " + lang::tr(L"Снимок экрана"); break;
    default: break;
    }
    if (name == accessibleName_) return;
    accessibleName_ = name;
    if (HWND hit = inputWindow()) {
        SetWindowTextW(hit, name.c_str());
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, hit, OBJID_WINDOW, CHILDID_SELF);
    }
}

} // namespace tahoe
