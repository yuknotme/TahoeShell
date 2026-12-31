#include "ui/Spotlight.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/AppCategories.h"
#include "platform/AppleIcons.h"
#include "platform/InputHooks.h"
#include "platform/Launcher.h"
#include "finder/FinderLink.h"
#include "platform/ShellOps.h"
#include "platform/SystemSearch.h"
#include "render/Draw2D.h"
#include "render/IconTile.h"

namespace tahoe {

namespace {
D2D1_COLOR_F col(Color c, float a) { return D2D1::ColorF(c.r, c.g, c.b, c.a * a); }
float smoothstep(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}
// Ключ кэша значков: источник и размер (один значок нужен и строке списка, и сетке)
std::wstring iconKey(const std::wstring& src, int px) { return src + L"@" + std::to_wstring(px); }
} // namespace

void Spotlight::toggle(const MonitorInfo& monitor, Backdrop* backdrop) {
    if (isOpen()) {
        hide(true);
        return;
    }
    const auto& t = env_.cfg->theme().spotlight;
    const auto& mo = env_.cfg->motion().spotlight;
    openSpring = &mo.show;
    closeSpring = &mo.hide;
    collapseClose_ = false;
    const float s = env_.cfg->scaleFor(monitor.scale);
    // Окно — под самую большую панель (результаты, панель «Приложений», строка в начале появления — она шире); форма
    // стекла внутри него растёт и сжимается
    maxW_ = std::max({t.width * (float)std::max(mo.expandWidth, mo.openWidthFrom), t.appsWidth});
    // Results scroll within resultsMaxHeight. Allocating maxRows here also made the
    // backing surface spill onto another monitor and waste up to three panels.
    maxH_ = std::max({t.resultsMaxHeight,t.browseHeight,t.appsHeight})+24.f;
    const auto [content,actual] = fitPanel(monitor,s,maxW_,maxH_,t.top);
    auto fitted=monitor;
    fitted.scale*=actual/std::max(.01f,s);
    abortLocal(); selectingText_=historyKey_=false;
    // Как у Mac: Spotlight открывается с прошлым запросом, выделенным целиком, — набор заменяет его, ↵ ищет снова.
    // Режимы — нет: открывается всегда строка поиска
    const std::wstring last = mode_ == Mode::Search ? query_ : std::wstring();
    // Кнопки режимов при открытии — всегда спрятаны [M] (Mac пользователя): закрыли с кнопками — при новом открытии их
    // нет, как в первый раз, пока мышью не поведут
    pointer_ = false;
    mode_ = Mode::Search;
    quickEditCell_ = quickHover_ = -1;
    filter_.clear();
    query_.clear();
    quick_.clear();
    files_.clear();
    results_.clear();
    cells_.clear();
    sections_.clear();
    modeFiles_.clear();
    chip_ = bsel_ = category_ = -1;
    chips_.clear();
    allResults_.clear();
    sel_ = 0;
    resultsWait_ = false;
    liquid_ = Liquid::In;
    emergeT_ = 1e9;
    barShrink_.snap(0);
    for (int i = 0; i < 4; ++i) {
        circle_[i].snap(0);
        circle_[i].setEpsilon(0.002);
        circleStarted_[i] = false;
    }
    openWidth_.snap(mo.openWidthFrom - 1);
    openWidth_.setTarget(0, mo.openWidth);
    openWidth_.setEpsilon(0.0005);
    hoverButton_ = pressButton_ = labelButton_ = -1;
    appsList_ = t.appsList;
    filesList_ = t.filesList;
    discardClips();
    clipStatus_ = ClipboardHistory::Status::Unknown;
    clipGen_ = 0;
    clipTest_ = false;
    scroll_.jumpTo(0);
    height_.snap(t.barHeight);
    width_.snap(t.width);
    height_.setEpsilon(0.05);
    width_.setEpsilon(0.05);
    barShrink_.setEpsilon(0.002);
    if (search_) search_->refreshApps();
    show(content, fitted, backdrop);
    monitor_=monitor; // menus still use the native scale
    if (!testMode()) InputHooks::get().setMoveWatch(true); // повели мышью где угодно — выплывают кнопки режимов
    holdHover();
    // Недавние программы и документы — для «Программ» и «Файлов», пока пользователь думает
    if (!testMode() && (!recent_ || GetTickCount64() - recentAt_ > 15000)) startRecent();
    blink_.start(inputWindow(), kCaretTimer, env_.cfg->motion().caretBlink);
    edit_.set(L"");
    if (!last.empty()) {
        setQuery(last);
        edit_.selectAll();
    } else if(context && context().powerLeft) setQuery({});
    backTimer_ = false;
    updateButtons();
}

void Spotlight::onHide() {
    abortLocal();
    ++menuToken_; tagMenu_={};
    if(search_) search_->requestFiles({});
    fileGen_=modeFileGen_=0;
    selectingText_=historyKey_=false;
    if (!testMode()) InputHooks::get().setMoveWatch(false);
    if (mode_ == Mode::Clipboard) discardClips();
    trimIcons(72, 6u<<20);
    textCache_.clear(); // разметка подписей — на следующее открытие заново (язык, шрифты могли смениться)
    if (inputWindow()) {
        if (buttonsTimer_) KillTimer(inputWindow(), kButtonsTimer);
        if (backTimer_) KillTimer(inputWindow(), kBackTimer);
    }
    buttonsTimer_ = backTimer_ = false;
    hoverButton_ = labelButton_ = pressButton_ = -1;
}

void Spotlight::testType(const std::wstring& text) {
    for (wchar_t c : text) onKeyMsg(WM_CHAR, c);
}

bool Spotlight::wanted(const SearchItem& it) const {
    // «Системные результаты» из настроек Spotlight
    const auto& r = env_.cfg->theme().spotlightResults;
    switch (it.kind) {
    case SearchItem::Kind::App: return r.apps;
    case SearchItem::Kind::Setting: return r.settings;
    case SearchItem::Kind::Action: return r.actions;
    case SearchItem::Kind::Folder: return r.folders;
    case SearchItem::Kind::File: return r.files;
    case SearchItem::Kind::Calc: return r.calc;
    }
    return true;
}

void Spotlight::setQuery(std::wstring q) {
    query_ = std::move(q);
    if (edit_.text() != query_) edit_.set(query_);
    blink_.restart();
    sel_=chip_=-1;
    if(localQuery()) {
        fileGen_=0;
        if(search_) search_->requestFiles({});
        rebuild();
        return;
    }
    quick_ = search_ ? search_->quick(query_) : std::vector<SearchItem>{};
    std::erase_if(quick_, [this](const SearchItem& it) { return !wanted(it); });
    files_.clear();
    if (search_) fileGen_ = search_->requestFiles(query_);
    rebuild();
}

void Spotlight::edited(TextEdit::Result r) {
    if (r == TextEdit::Result::Ignored) return;
    blink_.restart(); // пока печатают и водят курсор, он не мигает
    if (r == TextEdit::Result::Changed) typed();
    if (mode_ != Mode::Search) {
        // В режиме набранное — фильтр его панели
        if (edit_.text() != filter_) {
            filter_ = edit_.text();
            bsel_ = -1;
            if (mode_ == Mode::Files && search_) {
                modeFiles_.clear();
                modeFilesDone_ = false;
                modeFileGen_ = filter_.empty() ? 0 : search_->requestFiles(filter_);
            }
            rebuildBrowse();
        } else {
            invalidate();
        }
        return;
    }
    if (edit_.text() != query_) setQuery(edit_.text());
    else invalidate();
}

void Spotlight::typed() {
    // Напечатали (или стёрли) — через buttonsBackDelay кнопки режимов уходят в строку и не вернутся, пока снова не
    // поведут мышью [M]: у Mac стёртый запрос оставляет строку без кнопок, курсор мыши тоже прячется до движения
    pointer_ = false;
    if (buttonsTimer_ && inputWindow()) KillTimer(inputWindow(), kButtonsTimer);
    buttonsTimer_ = false;
    labelButton_ = -1;
    if (liquid_ == Liquid::Out) scheduleBack();
    updateButtons();
}

void Spotlight::scheduleBack() {
    const double delay = env_.cfg->motion().spotlight.buttonsBackDelay;
    if (backTimer_ || !inputWindow()) return;
    if (delay <= 0.001) return; // без задержки — updateButtons уберёт сразу
    backTimer_ = SetTimer(inputWindow(), kBackTimer, (UINT)std::lround(delay * 1000), nullptr) != 0;
}

void Spotlight::filesReady(uint64_t generation) {
    if (!generation || !search_ || !isOpen()) return;
    if (mode_ == Mode::Files && generation == modeFileGen_) {
        modeFiles_ = search_->takeFiles(generation);
        modeFilesDone_ = true;
        rebuildBrowse(true);
        return;
    }
    if (generation != fileGen_ || mode_!=Mode::Search) return;
    files_ = search_->takeFiles(generation);
    std::erase_if(files_, [this](const SearchItem& it) { return !wanted(it); });
    rebuild();
}

void Spotlight::rebuild() {
    if (mode_ != Mode::Search) return;
    const auto& t = env_.cfg->theme().spotlight;
    const auto& mo = env_.cfg->motion().spotlight;
    // Все виды результатов вместе, по релевантности (как в Tahoe); файлы — с небольшой поправкой вниз
    std::vector<SearchItem> all = quick_;
    for (auto f : files_) {
        f.score -= 8;
        all.push_back(f);
    }
    std::stable_sort(all.begin(), all.end(), [](const SearchItem& a, const SearchItem& b) { return a.score > b.score; });
    if ((int)all.size() > t.maxRows) all.resize(t.maxRows);
    // Выделение остаётся на том же пункте, если он ещё в списке
    std::wstring selTarget = sel_ >= 0 && sel_ < (int)results_.size() ? results_[sel_].target : L"";
    const std::wstring chipWas = chip_ >= 0 && chip_ < (int)chips_.size() ? chips_[chip_].title : std::wstring();
    allResults_ = std::move(all);
    // [M] Плашки-источники над списком (у Mac — программы, чьи это результаты: «Словарь», «Системные настройки»…):
    // приложения, разделы настроек, действия, программы файлов. Щелчок — только их результаты
    chips_.clear();
    chip_ = -1;
    {
        std::vector<std::wstring> sources;
        for (const SearchItem& it : allResults_) {
            const std::wstring src = sourceOf(it);
            if (!src.empty() && std::find(sources.begin(), sources.end(), src) == sources.end()) sources.push_back(src);
        }
        if (sources.size() >= 2 && offers_.empty()) {
            Font f = design().font(t.chipSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
            float x = pt(t.browseInset);
            const float right = pt(t.width - t.chipEdge);
            for (const std::wstring& src : sources) {
                const float w = std::max(pt(t.chipMinWidth), design().measure(f, src) + pt(t.chipPadH) * 2);
                if (x + w > right) break;
                if (src == chipWas) chip_ = (int)chips_.size();
                chips_.push_back(Chip{src, RectF{x, pt(t.barHeight + t.chipTop), w, pt(t.chipHeight)}});
                x += w + pt(t.chipGap);
            }
            if (chips_.size() < 2) chips_.clear();
        }
    }
    applyResultChip();
    sel_ = 0;
    for (size_t i = 0; i < results_.size(); ++i)
        if (!selTarget.empty() && results_[i].target == selTarget) sel_ = (int)i;
    ensureResultVisible(sel_);
    holdHover();
    const bool expanded = !results_.empty();
    // Набрали при выдвинутых кнопках — панель раскроется, когда они уйдут в строку (tickContent); строка до тех пор
    // показывает только набранное
    resultsWait_ = expanded && resultsHeld();
    const float target = resultsWait_ ? t.barHeight : targetHeightPt();
    height_.setTarget(target, target > height_.value() ? mo.expand : mo.collapse);
    width_.setTarget(expanded ? t.width * (float)mo.expandWidth : t.width, expanded ? mo.expand : mo.collapse);
    invalidate();
}

std::wstring Spotlight::sourceOf(const SearchItem& it) {
    switch (it.kind) {
    case SearchItem::Kind::App: return L"Приложения";
    case SearchItem::Kind::Setting: return L"Системные настройки";
    case SearchItem::Kind::Action: return L"Действия";
    case SearchItem::Kind::Calc: return L"Калькулятор";
    case SearchItem::Kind::Folder: return L"Папки";
    case SearchItem::Kind::File: {
        // Файл — программой, которая его открывает (как плашки «Файлов»), иначе — «Документы»
        const std::wstring app = it.target.empty() ? std::wstring() : appForFile(it.target);
        return app.empty() ? std::wstring(L"Документы") : app;
    }
    }
    return {};
}

void Spotlight::applyResultChip() {
    confirm_.clear();pressedResult_.clear();contextPressed_.clear();
    confirmButton_=previewPressed_=false;
    const std::wstring want = chip_ >= 0 && chip_ < (int)chips_.size() ? chips_[chip_].title : std::wstring();
    results_.clear();
    for (const SearchItem& it : allResults_)
        if (want.empty() || sourceOf(it) == want) results_.push_back(it);
    if (sel_ >= (int)results_.size()) sel_ = 0;
    scroll_.jumpTo(0);
    scroll_.setMax(std::max(0.0f, pt(t_resultsContent()) - resultsVisible()));
}

float Spotlight::resultsTop() const {
    const auto& t = env_.cfg->theme().spotlight;
    return pt(t.barHeight) + (chips_.empty() ? pt(t.listPad) : pt(t.chipTop + t.chipHeight + t.resultsGap));
}

float Spotlight::resultsVisible() const {
    return pt(targetHeightPt()) - resultsTop();
}

void Spotlight::ensureResultVisible(int index) {
    const auto& t = env_.cfg->theme().spotlight;
    if (index < 0 || index >= (int)results_.size()) return;
    const float visible = resultsVisible(), row = pt(t.rowHeight);
    scroll_.setMax(std::max(0.0f, pt(t_resultsContent()) - visible));
    const float top = (float)index * row, bottom = top + row;
    float target = scroll_.target();
    if (top < target) target = top;
    else if (bottom > target + visible) target = bottom - visible;
    if (target != scroll_.target()) scroll_.scrollBy(target - scroll_.target(), env_.cfg->motion().scroll);
}

float Spotlight::panelWidthPt() const {
    const auto& t = env_.cfg->theme().spotlight;
    if (mode_ == Mode::Apps) return t.appsWidth;
    if (mode_ == Mode::Search && !results_.empty()) return t.width * (float)env_.cfg->motion().spotlight.expandWidth;
    return t.width;
}

float Spotlight::browseHeightPt() const {
    const auto& t = env_.cfg->theme().spotlight;
    return mode_ == Mode::Apps ? t.appsHeight : t.browseHeight;
}

float Spotlight::targetHeightPt() const {
    const auto& t = env_.cfg->theme().spotlight;
    if (mode_ != Mode::Search) return browseHeightPt();
    if (results_.empty()) return t.barHeight;
    // [M] Список — под плашками, строки по rowHeight; панель не выше resultsMaxHeight, дальше список прокручивается
    const float top = t.barHeight + (chips_.empty() ? t.listPad : t.chipTop + t.chipHeight + t.resultsGap);
    return std::min(t.resultsMaxHeight, top + (float)results_.size() * t.rowHeight + t.listPad);
}

float Spotlight::t_resultsContent() const {
    const auto& t = env_.cfg->theme().spotlight;
    return (float)results_.size() * t.rowHeight + t.listPad;
}

RectF Spotlight::panelRect(float appear) const {
    const auto& t = env_.cfg->theme().spotlight;
    const auto& mo = env_.cfg->motion().spotlight;
    float W = pt((float)width_.value()), H = pt((float)height_.value());
    const float barH = pt(t.barHeight);
    const float cx = pt(maxW_) * 0.5f;
    float x = cx - W * 0.5f, y = 0, k = 1;
    if (appear < 0.999f) {
        if (isOpen()) {
            // Появление — ниже (openWidth_)
        } else if (collapseClose_) {
            // Закрыли из режима (Esc) [M]: панель сворачивается к строке, верх на месте
            H = barH + (H - barH) * appear;
        } else {
            // Исчезновение [M]: уменьшается к середине
            k = (float)mo.closeScale + (1 - (float)mo.closeScale) * appear;
            x = cx - W * k * 0.5f;
            y = H * (1 - k) * 0.5f;
            W *= k;
            H *= k;
        }
    }
    // Появление [M]: строка шире на openWidthFrom и сужается к своей ширине (с лёгким перелётом), высота та же
    if (isOpen() && openWidth_.value() != 0) {
        const float wk = 1 + (float)openWidth_.value();
        x = cx - W * wk * 0.5f;
        W *= wk;
    }
    // Кнопки режимов: строка уступает им место справа, левый край на месте — строка с кнопками той же ширины
    const float q = std::clamp((float)barShrink_.value(), 0.0f, 1.3f);
    const float capW = std::max(barH * k, W - pt(q * 4 * (t.buttonSize + t.buttonGap)) * k);
    return RectF{x, y, capW, std::max(barH * k, H)};
}

float Spotlight::buttonsTarget() const { return mode_ == Mode::Search && edit_.empty() && results_.empty() && pointer_ ? 1.0f : 0.0f; }

bool Spotlight::resultsHeld() const {
    // [M] У Mac уход кнопок в строку и раскрытие результатов не накладываются: пока кнопки снаружи или строка ещё
    // заметно короче своей ширины (resultsAfterBar), результаты ждут
    return mode_ == Mode::Search && (liquid_ == Liquid::Out || barShrink_.value() > env_.cfg->motion().spotlight.resultsAfterBar);
}

void Spotlight::updateButtons() {
    if (liquid_ == Liquid::Absorb) return; // кнопки уходят в панель режима — их ведёт она (tickContent)
    const bool out = buttonsTarget() > 0.5f;
    if (out && liquid_ != Liquid::Out) emerge();
    else if (!out && liquid_ == Liquid::Out && !backTimer_) retract(env_.cfg->motion().spotlight.buttonsBack, Liquid::In);
    if (!out && liquid_ != Liquid::Out) hoverButton_ = labelButton_ = -1;
    updateHitRegion(); // место кнопок — сразу часть окна: курсор, уходящий к ним, не «выходит» из Spotlight
    invalidate();
}

void Spotlight::emerge() {
    // [M] видео с Mac пользователя: строка укорачивается пружиной с перелётом ~8 %, через buttonsCircles из-под её края
    // выходят круги — сжатой цепочкой, каждый своей пружиной (ближний быстрее), растут, и перемычки между ними тают по
    // одной слева направо (tickContent, liquidCircles)
    const auto& mo = env_.cfg->motion().spotlight;
    liquid_ = Liquid::Out;
    emergeT_ = 0;
    barShrink_.setTarget(1, mo.buttonsBar);
    for (bool& started : circleStarted_) started = false;
}

void Spotlight::retract(const SpringParams& circles, Liquid to) {
    // Круги снова сливаются (перемычки — сразу) и уходят к краю строки, строка удлиняется (в панель режима её ведёт
    // раскрытие панели — setMode)
    liquid_ = to;
    emergeT_ = 0;
    for (int i = 0; i < 4; ++i) {
        circle_[i].setTarget(0, circles);
        circleStarted_[i] = true;
    }
    if (to == Liquid::In) barShrink_.setTarget(0, env_.cfg->motion().spotlight.buttonsBarBack);
    hoverButton_ = labelButton_ = pressButton_ = -1;
}

void Spotlight::pointerActivity(bool test) {
    // Повели мышью — где угодно, курсору не нужно быть над строкой [M]: кнопки трогаются через buttonsDelay.
    // В самопроверке настоящая мышь не в счёт (курсор пользователя может двигаться)
    if (!isOpen() || buttonsTimer_) return;
    if (testMode() && !test) return;
    if (pointer_) {
        // Кнопки уже нужны; пока они не ушли после набора — остаются
        if (backTimer_ && inputWindow()) KillTimer(inputWindow(), kBackTimer);
        backTimer_ = false;
        return;
    }
    if (backTimer_ && inputWindow()) KillTimer(inputWindow(), kBackTimer);
    backTimer_ = false;
    const double delay = env_.cfg->motion().spotlight.buttonsDelay;
    if (delay <= 0.001 || !inputWindow()) {
        pointer_ = true;
        updateButtons();
        return;
    }
    buttonsTimer_ = SetTimer(inputWindow(), kButtonsTimer, (UINT)std::lround(delay * 1000), nullptr) != 0;
}

float Spotlight::groupLeft() const {
    const auto& t = env_.cfg->theme().spotlight;
    return pt(maxW_) * 0.5f + pt(t.width) * 0.5f - pt(4 * (t.buttonSize + t.buttonGap));
}

RectF Spotlight::buttonRect(int i) const {
    const auto& t = env_.cfg->theme().spotlight;
    const float size = pt(t.buttonSize);
    const float x = groupLeft() + pt(t.buttonGap) + (float)i * pt(t.buttonSize + t.buttonGap);
    return RectF{x, (pt(t.barHeight) - size) * 0.5f, size, size};
}

int Spotlight::liquidCircles(GlassShape::Blob out[4], float appear, float* glyph) const {
    bool any = liquid_ != Liquid::In || barShrink_.value() > 0.002;
    for (const Spring& c : circle_) any |= c.value() > 0.002;
    if (!any || (mode_ != Mode::Search && liquid_ != Liquid::Absorb)) return 0;
    const auto& t = env_.cfg->theme().spotlight;
    const auto& mo = env_.cfg->motion().spotlight;
    // [M] Кружки выходят из-под края строки: первый — из точки на liquidOffset левее своего места, остальные — сжатой
    // цепочкой (шаг кнопок × liquidCompress); радиус растёт от liquidStart своего; перемычки (сглаженный минимум
    // шириной liquidSmooth) тают у круга, когда его «возраст» (секунды от старта / его response) проходит liquidFrom…
    // liquidTo — первым отрывается ближний. Уходя — сливаются сразу
    const float R = pt(t.buttonSize) * 0.5f;
    const float cy = pt(t.barHeight) * 0.5f;
    const float home0 = buttonRect(0).cx();
    const float barEnd = panelRect(1.0f).right();
    for (int i = 0; i < 4; ++i) {
        const float home = buttonRect(i).cx();
        const float start = home0 - pt(t.liquidOffset) + (home - home0) * t.liquidCompress;
        const float p = (float)circle_[i].value();
        const float grow = smoothstep(0.0f, 1.0f, std::clamp(p, 0.0f, 1.0f));
        const float c = start + (home - start) * p, rad = R * (t.liquidStart + (1 - t.liquidStart) * grow);
        float k = pt(liquid_ == Liquid::Out ? t.liquidSmooth : t.liquidSmoothBack);
        float g = smoothstep(0.85f, 1.0f, p); // значок — у круга почти на месте
        // Уходя, круги сливаются не в один кадр: перемычки нарастают за liquidMerge (у Mac к следующему кадру записи
        // круги уже одной каплей) — и шире, чем при выходе: цепочка до конца одна капля, последний круг не отрывается
        if (liquid_ != Liquid::Out && emergeT_ < 1e8)
            k *= smoothstep(0.0f, 1.0f, (float)(emergeT_ / std::max(1e-3, mo.liquidMerge)));
        if (liquid_ == Liquid::Out) {
            // Перемычка круга i тает с liquidFrom + i·liquidStep за liquidTime с начала выхода — по одной слева направо
            k *= 1 - smoothstep(0.0f, 1.0f, (float)((emergeT_ - mo.liquidFrom - mo.liquidStep * i) / mo.liquidTime));
            g = smoothstep(0.0f, 1.0f, (float)((emergeT_ - mo.glyphFrom - 0.02 * i) / mo.glyphTime)) * smoothstep(0.5f, 0.9f, p);
        }
        // Глубоко под строкой (или панелью режима) круг с ней не сливается — край строки не вспухает над ним
        k *= smoothstep(0.0f, 1.0f, (c + rad - (barEnd - pt(t.liquidDepth))) / std::max(1.0f, pt(t.liquidRamp)));
        out[i] = GlassShape::Blob{c, cy, rad, k};
        if (glyph) glyph[i] = g;
    }
    // Появление и исчезновение окна — как у строки (panelRect)
    if (appear < 0.999f || openWidth_.value() > 0.0005) {
        if (isOpen()) {
            const float dx = pt((float)width_.value()) * (float)openWidth_.value() * 0.5f;
            for (int i = 0; i < 4; ++i) out[i].x += dx;
        } else if (!collapseClose_) {
            const float k = (float)mo.closeScale + (1 - (float)mo.closeScale) * appear;
            const float cx = pt(maxW_) * 0.5f, cy0 = pt((float)height_.value()) * 0.5f;
            for (int i = 0; i < 4; ++i) out[i] = GlassShape::Blob{cx + (out[i].x - cx) * k, cy0 + (out[i].y - cy0) * k, out[i].r * k, out[i].k * k};
        }
    }
    return 4;
}

int Spotlight::buttonAt(POINT p) const {
    if (mode_ != Mode::Search || liquid_ != Liquid::Out) return -1;
    for (int i = 0; i < 4; ++i) {
        if (circle_[i].value() < 0.5) continue;
        const RectF b = buttonRect(i);
        const float dx = (float)p.x - b.cx(), dy = (float)p.y - b.cy();
        if (dx * dx + dy * dy <= b.w * b.w * 0.25f) return i;
    }
    return -1;
}

bool Spotlight::inButtonGroup(POINT p) const {
    if (mode_ != Mode::Search || liquid_ != Liquid::Out) return false;
    const RectF a = buttonRect(0), b = buttonRect(3);
    return (float)p.x >= a.x && (float)p.x <= b.right() && (float)p.y >= a.y && (float)p.y <= a.bottom();
}

std::wstring Spotlight::modeTitle(Mode m) {
    switch (m) {
    case Mode::Apps: return L"Приложения"; // [M] так у русского Tahoe (папка — «Программы», режим Spotlight — «Приложения»)
    case Mode::Files: return L"Файлы";
    case Mode::Actions: return L"Действия";
    case Mode::Clipboard: return L"Буфер обмена";
    default: return L"Поиск Spotlight";
    }
}

Spotlight::Ink Spotlight::ink(Color c, float a) const {
    const auto& t = env_.cfg->theme().spotlight;
    const Palette& pal = env_.cfg->palette();
    auto same = [](const Color& x, const Color& y) { return x.r == y.r && x.g == y.g && x.b == y.b && x.a == y.a; };
    float g = -1;
    if (same(c, pal.label)) g = t.vibrantLabel;
    else if (same(c, pal.secondaryLabel)) g = t.vibrantSecondary;
    else if (same(c, pal.tertiaryLabel)) g = t.vibrantTertiary;
    else if (same(c, pal.quaternaryLabel)) g = t.vibrantSeparator;
    if (!env_.cfg->isDark() || g <= 0) return Ink{col(c, a), false};
    return Ink{D2D1::ColorF(g, g, g, a), true};
}

Spotlight::Ink Spotlight::inkGray(float gray, Color fallback, float a) const {
    if (!env_.cfg->isDark() || gray <= 0) return Ink{col(fallback, a), false};
    return Ink{D2D1::ColorF(gray, gray, gray, a), true};
}

void Spotlight::drawModeGlyph(ID2D1DeviceContext* d2d, Mode m, D2D1_POINT_2F c, float em, Ink k) {
    const D2D1_COLOR_F color = k.color;
    blend(d2d, k.add);
    brush_->SetColor(color);
    switch (m) {
    case Mode::Apps: drawAppsGlyph(d2d, env_.dev->d2dFactory.Get(), brush_.Get(), c.x, c.y, em); break;
    case Mode::Files: design().drawSymbol(d2d, "folder", c, em, brush_.Get()); break;
    case Mode::Actions: design().drawSymbol(d2d, "square.2.layers.3d", c, em, brush_.Get()); break;
    case Mode::Clipboard: design().drawSymbol(d2d, "doc.on.doc", c, em, brush_.Get()); break;
    default: design().drawSymbol(d2d, "magnifyingglass", c, em, brush_.Get()); break; // [M] тонкая, как у Mac
    }
    blend(d2d, false);
}

float Spotlight::tokenWidth() const {
    if (mode_ != Mode::Apps || category_ < 0 || category_ >= (int)appcategories::names().size()) return 0;
    const auto& t = env_.cfg->theme().spotlight;
    Font big = design().font(t.fontSize, scale());
    big.tracking = pt(t.fontTracking);
    return design().measure(big, appcategories::names()[category_]) + pt(t.tokenPadH) * 2 + pt(t.tokenGap);
}

std::wstring Spotlight::placeholderText() const {
    if (mode_ == Mode::Apps && category_ >= 0) return L""; // в поле — метка категории
    if (mode_ != Mode::Search) return modeTitle(mode_);
    if (labelButton_ >= 0) return modeTitle(Mode(labelButton_ + 1));
    return modeTitle(Mode::Search);
}

bool Spotlight::tickContent(double dt) {
    const auto& mo = env_.cfg->motion().spotlight;
    bool anim = height_.step(dt);
    anim |= width_.step(dt);
    anim |= barShrink_.step(dt);
    anim |= openWidth_.step(dt);
    anim |= scroll_.step(dt);
    if (emergeT_ < 1e8) {
        // Выход: круги трогаются через buttonsCircles после строки, каждый своей пружиной; перемычки и значки идут по
        // времени — кадры, пока они не закончатся. Уход (в строку или в панель): перемычки нарастают за liquidMerge
        emergeT_ += dt;
        double done = mo.liquidMerge;
        if (liquid_ == Liquid::Out) {
            for (int i = 0; i < 4; ++i)
                if (!circleStarted_[i] && emergeT_ >= mo.buttonsCircles) {
                    circleStarted_[i] = true;
                    circle_[i].setTarget(1, SpringParams{mo.buttonsFirst + (mo.buttonsLast - mo.buttonsFirst) * i / 3.0, mo.buttonsDamping});
                }
            done = std::max(mo.liquidFrom + mo.liquidStep * 3 + mo.liquidTime, mo.glyphFrom + 0.06 + mo.glyphTime);
        }
        if (emergeT_ < done) anim = true;
        else emergeT_ = 1e9;
    }
    for (Spring& c : circle_) anim |= c.step(dt);
    // Кнопки ушли в панель режима: она их накрыла (или они слились с её краем) — кругов больше нет
    if (liquid_ == Liquid::Absorb) {
        const RectF r = panelRect(1.0f);
        bool gone = r.right() >= buttonRect(3).right() - 1.0f;
        bool inside = true;
        for (const Spring& c : circle_) inside &= c.value() < 0.03;
        if (gone || inside) {
            liquid_ = Liquid::In;
            for (Spring& c : circle_) c.snap(0);
        }
        anim = true;
    }
    // Результаты ждали, пока кнопки уйдут в строку и она почти вернётся к своей ширине, — теперь раскрываются
    if (resultsWait_ && !resultsHeld()) {
        resultsWait_ = false;
        const float target = targetHeightPt();
        height_.setTarget(target, target > height_.value() ? mo.expand : mo.collapse);
        invalidate();
        anim = true;
    }
    if (anim) updateHitRegion();
    if (!isOpen()) blink_.stop();
    return anim;
}

void Spotlight::onTimer(UINT_PTR id) {
    if(id==kPowerStatusTimer) {
        if(!isOpen() || mode_!=Mode::Search || !context || results_.size()!=1) {
            KillTimer(inputWindow(),id);return;
        }
        auto it=offers_.find(results_[0].target);
        if(it==offers_.end() || it->second.plan.op!=spot::Op::CancelPower) {KillTimer(inputWindow(),id);return;}
        const auto left=context().powerLeft;
        if(!left) {refreshQuery();return;}
        auto value=lang::trf(L"Осталось {0}",{spot::duration(int((left+999)/1000))});
        if(query_.empty() || spot::parse(query_).op==spot::Op::ShowPower) results_[0].title=std::move(value);
        else results_[0].subtitle=std::move(value);
        invalidate();
        return;
    }
    if (id == kButtonsTimer) {
        // Повели мышью buttonsDelay назад — кнопки выплывают
        if (inputWindow()) KillTimer(inputWindow(), kButtonsTimer);
        buttonsTimer_ = false;
        if (isOpen() && !pointer_) {
            pointer_ = true;
            updateButtons();
        }
        return;
    }
    if (id == kBackTimer) {
        // Напечатали (или открыли Spotlight с кнопками) buttonsBackDelay назад — кнопки уходят, если мышь не двинулась
        if (inputWindow()) KillTimer(inputWindow(), kBackTimer);
        backTimer_ = false;
        if (isOpen()) updateButtons();
        return;
    }
    if (!blink_.onTimer(id)) return;
    if (isOpen()) invalidate(); // мигание курсора ввода
    else blink_.stop();
}

void Spotlight::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    const auto& t = env_.cfg->theme().spotlight;
    RectF r = panelRect(a);
    // Капсула, пока результатов нет; раскрываясь, радиус плавно доходит до радиуса панели
    const float barH = pt(t.barHeight);
    const float grow = std::clamp((r.h - barH) / std::max(1.0f, pt(t.rowHeight)), 0.0f, 1.0f);
    const float radius = barH * 0.5f + (pt(t.radius) - barH * 0.5f) * grow;
    // Кнопки режимов — круги того же стекла, «жидко» слитые со строкой: одна форма с общим краем, линзой и тенью
    GlassBlobs blobs;
    blobs.count = liquidCircles(blobs.blob, a);
    glassShape(rtv, w, h, bg, env_.cfg->spotlightGlass(), r, radius, a, a, nullptr, nullptr, blobs.count ? &blobs : nullptr);
}

void Spotlight::trimIcons(size_t limit, size_t bytes) {
    size_t total = 0;
    const auto size = [](const Icon& ic) -> size_t {
        if (!ic.bitmap) return 0;
        const auto s = ic.bitmap->GetPixelSize();
        return size_t(s.width)*s.height*4;
    };
    for (const auto& [key,ic] : iconCache_) total += size(ic);
    if (iconCache_.size() <= limit && total <= bytes) return;
    std::vector<decltype(iconCache_)::iterator> oldest;
    oldest.reserve(iconCache_.size());
    for (auto it = iconCache_.begin(); it != iconCache_.end(); ++it) oldest.push_back(it);
    std::sort(oldest.begin(),oldest.end(),[](auto a, auto b){return a->second.lastUse < b->second.lastUse;});
    for (auto it : oldest) {
        if (iconCache_.size() <= limit && total <= bytes) break;
        total -= size(it->second);
        iconCache_.erase(it);
    }
}

ID2D1Bitmap* Spotlight::bitmapFor(const std::wstring& src, int px, bool* framed, int tile) {
    if (src.empty() || !icons_) return nullptr;
    // Плитка — со светлой или тёмной подложкой (сменили стиль значков — нарисовать заново)
    const std::wstring key = (tile >= 0 ? L"tile" + std::to_wstring(tile) + (darkIconPlate(*env_.cfg) ? L"d:" : L":") : std::wstring()) +
                             iconKey(src, px);
    auto found = iconCache_.find(key);
    if (found != iconCache_.end()) {
        found->second.lastUse = ++iconClock_;
        if (framed) *framed = found->second.framed;
        return found->second.bitmap.Get();
    }
    if (iconCache_.size() >= 256) trimIcons(224,20u<<20);
    Icon ic;
    ic.lastUse = ++iconClock_;
    ic.tile = tile;
    ic.px = px;
    ic.request = icons_->request(src, px);
    if (ic.request) iconCache_[key] = ic;
    return nullptr;
}

ID2D1Bitmap* Spotlight::iconFor(const SearchItem& it, float sizePt, bool* framed, float* box) {
    if (box) *box = 1;
    if ((it.icon.empty() && it.apple.empty()) || !icons_) return nullptr;
    const auto style = appleicons::styleFrom(env_.cfg->theme().iconAppearance, env_.cfg->isDark());
    const float fraction = env_.cfg->theme().dock.iconFraction;
    const int px = (int)std::ceil(pt(sizePt) * 2);
    const int tilePx = (int)std::ceil(pt(sizePt) / fraction * 2); // плитка: её сквиркл — ровно sizePt
    // Какой картинкой показать результат — разбор дорогой (двойник на Mac ищется по таблице и выгрузке: ~0.3 мс на
    // значок, в сетке «Приложений» это 12 мс на кадр): запоминается для описания, размера, стиля и выгрузки
    const IconTileKind windowsKind = windowsIconKind(*env_.cfg);
    std::wstring key = it.icon;
    key += L'\x1f';
    key += it.apple;
    key += L'\x1f';
    if (it.kind == SearchItem::Kind::App) key += it.title;
    key += L'\x1f' + std::to_wstring((int)it.kind) + L'@' + std::to_wstring(px) + L'/' + std::to_wstring((int)style) + L'/' +
           std::to_wstring(appleicons::generation()) + L'/' + std::to_wstring((int)windowsKind);
    auto found = iconSrc_.find(key);
    if (found == iconSrc_.end()) {
        // Раздел настроек, папка, действие — значок Mac из выгрузки (картинка с полями сетки, как значки программ)
        std::wstring src = it.icon;
        int tile = -1;
        if (src.empty()) {
            float canvas = 0;
            src = appleicons::icon(it.apple, style, (int)std::lround(px * 0.8047f), &canvas);
            if (!src.empty() && it.kind == SearchItem::Kind::Setting) tile = (int)IconTileKind::Apple; // раздел «Системных настроек» — сквирклом
        }
        if (!src.empty() && it.kind == SearchItem::Kind::App) {
            // Программа — плиткой, как в Dock (render/IconTile): двойник на Mac — значок Apple из выгрузки как есть, иначе
            // значок Windows по настройке «Значки программ Windows» — на подложке Tahoe [M] или обрезанный сквирклом
            tile = (int)windowsKind;
            if (appleicons::available()) {
                const bool aumid = it.icon.rfind(L"aumid:", 0) == 0;
                // exe — цель ярлыка программы: по одному AUMID, если он не путь (Office, Zoom), двойник не находился
                const std::wstring apple = appleicons::forWindowsApp(it.title, aumid ? it.exe : it.icon, aumid ? it.icon : std::wstring(), style, tilePx);
                if (!apple.empty()) {
                    src = apple;
                    tile = (int)IconTileKind::Apple;
                }
            }
            if (tile == (int)IconTileKind::Original) tile = -1; // «Как есть» — картинка Windows во всю рамку
        }
        if (iconSrc_.size() > 4000) iconSrc_.clear(); // не копим бесконечно
        found = iconSrc_.emplace(std::move(key), IconSrc{std::move(src), tile}).first;
    }
    const std::wstring& src = found->second.src;
    const int tile = found->second.tile;
    if (src.empty()) return nullptr;
    ID2D1Bitmap* b = bitmapFor(src, tile >= 0 ? tilePx : px, framed, tile);
    if (b && box && tile >= 0) *box = 1.0f / fraction;
    return b;
}

bool Spotlight::onIconReady(uint64_t id, IconImage& img) {
    for (auto& [src, ic] : iconCache_) {
        if (ic.request != id) continue;
        ic.request = 0;
        if (img.valid() && ic.tile >= 0) {
            // Значок программы — плитка в сетке Apple, та же, что у Dock (подложка, обрезка сквирклом, значок Apple)
            ic.bitmap = renderIconTile(*env_.dev, *env_.cfg, img, (IconTileKind)ic.tile, (float)ic.px);
        } else if (img.valid()) {
            env_.dev->d2d->CreateBitmap(D2D1::SizeU(img.width, img.height), img.pixels.data(), img.width * 4,
                                        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                        &ic.bitmap);
            // Превью-картинка (все углы непрозрачны) — в рамке и с тенью, как превью в Finder; значок — как есть
            auto alphaAt = [&](int x, int y) { return img.pixels[((size_t)y * img.width + x) * 4 + 3]; };
            const int r = img.width - 1, b = img.height - 1;
            ic.framed = alphaAt(0, 0) > 250 && alphaAt(r, 0) > 250 && alphaAt(0, b) > 250 && alphaAt(r, b) > 250;
        }
        if (isOpen()) trimIcons(256,24u<<20);
        else trimIcons(72,6u<<20);
        invalidate();
        return true;
    }
    return false;
}

float Spotlight::textAt(ID2D1DeviceContext* d2d, const std::wstring& s, float size, DWRITE_FONT_WEIGHT w, float x, float baseline, float maxW,
                        D2D1_COLOR_F c, TextAlign align, bool raw, float trackingPt) {
    if (s.empty()) return 0.0f;
    // Разметка строки (DirectWrite: CreateTextLayout, знак многоточия) — дорогая: в сетке «Приложений» ~60 мкс на подпись,
    // 2 мс на кадр. Запоминается по тексту, кеглю, начертанию, ширине и трекингу; при закрытии Spotlight — забывается
    std::wstring key = s;
    key += L'\x1f';
    key += std::to_wstring(std::lround(size * 100)) + L'/' + std::to_wstring((int)w) + L'/' + std::to_wstring((int)align) + L'/' +
           std::to_wstring(std::lround(maxW * 4)) + L'/' + std::to_wstring(std::lround(trackingPt > kDefaultTracking ? trackingPt * 100 : -1)) + L'/' +
           std::to_wstring(std::lround(scale() * 100)) + (raw ? L"r" : L"");
    auto found = textCache_.find(key);
    if (found == textCache_.end()) {
        Font f = design().font(size, scale(), w, align);
        if (trackingPt > kDefaultTracking) f.tracking = pt(trackingPt);
        auto lay = raw ? design().layoutRaw(f, s, std::max(1.0f, maxW), f.lineHeight * 2) : design().layout(f, s, std::max(1.0f, maxW), f.lineHeight * 2);
        if (!lay) return 0.0f;
        ComPtr<IDWriteInlineObject> dots;
        env_.dev->dwrite->CreateEllipsisTrimmingSign(f.format.Get(), &dots);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        lay->SetTrimming(&trim, dots.Get());
        lay->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_LINE_METRICS lm{};
        UINT32 n = 0;
        lay->GetLineMetrics(&lm, 1, &n);
        DWRITE_TEXT_METRICS tm{};
        lay->GetMetrics(&tm);
        if (textCache_.size() > 3000) textCache_.clear(); // не копим бесконечно
        found = textCache_.emplace(std::move(key), TextLine{lay, tm.top + lm.baseline, std::min(tm.widthIncludingTrailingWhitespace - f.tracking, maxW)}).first;
    }
    const TextLine& line = found->second;
    brush_->SetColor(c);
    d2d->DrawTextLayout(D2D1::Point2F(x, baseline - line.baseline), line.layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    return line.width;
}

float Spotlight::textMid(ID2D1DeviceContext* d2d, const std::wstring& s, float size, DWRITE_FONT_WEIGHT w, float x, float centerY, float maxW,
                         D2D1_COLOR_F c, TextAlign align, bool raw) {
    // Середина заглавных SF Pro — на 0.3525 кегля над базовой линией (высота заглавных 0.705)
    return textAt(d2d, s, size, w, x, centerY + pt(size) * 0.3525f, maxW, c, align, raw);
}

void Spotlight::drawField(ID2D1DeviceContext* d2d, const RectF& r, float a) {
    const auto& t = env_.cfg->theme().spotlight;
    const Palette& pal = env_.cfg->palette();
    const float barH = pt(t.barHeight);
    // [M] Поле Mac: SF Pro Display 26 pt с трекингом опубликованной таблицы Apple (+0.22 pt); набранное — Medium,
    // подсказка — обычным начертанием
    Font big = design().font(t.fontSize, scale());
    big.tracking = pt(t.fontTracking);
    Font typedFont = design().font(t.fontSize, scale(), DWRITE_FONT_WEIGHT_MEDIUM);
    typedFont.tracking = big.tracking;
    const float capY = r.y + design().capCenter(big, barH);
    // Значок слева: лупа — у строки поиска, значок режима — у панели режима
    if (mode_ == Mode::Search) drawModeGlyph(d2d, Mode::Search, D2D1::Point2F(r.x + pt(t.iconX), capY), pt(t.iconSize), ink(pal.secondaryLabel, a));
    else drawModeGlyph(d2d, mode_, D2D1::Point2F(r.x + pt(t.modeIconX), capY), pt(t.modeIconSize), ink(pal.secondaryLabel, a));
    float tx = r.x + pt(t.textX);
    float baseline = r.y + barH * 0.5f;
    {
        auto lay = design().layout(big, L"Hg", 1000, barH);
        DWRITE_LINE_METRICS lm{};
        UINT32 n = 0;
        if (lay) {
            lay->GetLineMetrics(&lm, 1, &n);
            DWRITE_TEXT_METRICS tm{};
            lay->GetMetrics(&tm);
            baseline = r.y + tm.top + lm.baseline;
        }
    }
    // «Приложения»: выбранная категория — метка в поле перед набранным [M]: светлая скруглённая плашка с названием
    // шрифтом поля; курсор ввода — за ней
    if (const float tw = tokenWidth(); tw > 0) {
        const std::wstring& name = appcategories::names()[category_];
        const float h = pt(t.tokenHeight), rad = pt(t.tokenRadius);
        const RectF tok{tx + pt(t.tokenX), capY - h * 0.5f, tw - pt(t.tokenGap), h};
        const Ink fill = inkGray(t.vibrantToken, Color{pal.label.r, pal.label.g, pal.label.b, t.tokenAlpha}, a);
        brush_->SetColor(fill.color);
        blend(d2d, fill.add);
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(tok), rad, rad), brush_.Get());
        blend(d2d, false);
        textAt(d2d, name, t.fontSize, DWRITE_FONT_WEIGHT_REGULAR, tok.x + pt(t.tokenPadH), baseline, tok.w, ink(pal.label, a), TextAlign::Leading,
               false, t.fontTracking);
        tx = tok.right() + pt(t.tokenGap);
    }
    float right = r.right() - pt(20);
    // Кнопка под курсором — справа в строке её сочетание клавишами-плашками («⌘ 1» или «Ctrl 1» — как сочетания в меню);
    // между кнопками остаётся имя последней [M]
    if (mode_ == Mode::Search && labelButton_ >= 0 && edit_.empty()) {
        const bool mac = env_.cfg->theme().menu.macShortcuts;
        const std::wstring keys[2] = {mac ? L"⌘" : L"Ctrl", std::to_wstring(labelButton_ + 1)};
        Font kf = design().font(t.keycapSize, scale(), DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
        float x = r.right() - pt(t.keycapRight);
        const float box = pt(t.keycapBox), rad = pt(t.keycapRadius);
        for (int k = 1; k >= 0; --k) {
            const float w = std::max(box, design().measureRaw(kf, keys[k]) + pt(8));
            const D2D1_RECT_F kr = D2D1::RectF(x - w, capY - box * 0.5f, x, capY + box * 0.5f);
            const Ink fill = inkGray(t.vibrantKeycap, Color{pal.label.r, pal.label.g, pal.label.b, t.keycapAlpha}, a);
            brush_->SetColor(fill.color);
            blend(d2d, fill.add);
            d2d->FillRoundedRectangle(D2D1::RoundedRect(kr, rad, rad), brush_.Get());
            blend(d2d, false);
            const Ink kk = ink(pal.secondaryLabel, a);
            brush_->SetColor(kk.color);
            blend(d2d, kk.add);
            design().drawTextRaw(d2d, kf, keys[k], kr, brush_.Get(), false);
            blend(d2d, false);
            x -= w + pt(t.keycapGap);
        }
        right = x - pt(8);
    }
    // [M] Результаты: справа в поле — значок выделенного результата (26 pt в 33 от края)
    const SearchItem* hit =
        mode_ == Mode::Search && !edit_.empty() && !resultsWait_ && sel_ >= 0 && sel_ < (int)results_.size() ? &results_[sel_] : nullptr;
    if (hit && !hit->target.starts_with(L"spot:")) {
        const float isz = pt(t.topIcon), icx = r.right() - pt(t.topIconRight);
        float box = 1;
        if (ID2D1Bitmap* bmp = iconFor(*hit, t.topIcon, nullptr, &box)) {
            const float bs = isz * box;
            d2d->DrawBitmap(bmp, D2D1::RectF(icx - bs * 0.5f, capY - bs * 0.5f, icx + bs * 0.5f, capY + bs * 0.5f), a,
                            D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        }
        right = icx - isz * 0.5f - pt(10);
    }
    // «···» панели режима (у «Действий» её нет — как у Mac)
    if (mode_ == Mode::Apps || mode_ == Mode::Files || mode_ == Mode::Clipboard) {
        const D2D1_POINT_2F c = D2D1::Point2F(r.right() - pt(t.menuButtonRight), capY);
        const Ink mk = ink(pressMenu_ || hoverMenu_ ? pal.label : pal.secondaryLabel, a);
        brush_->SetColor(mk.color);
        blend(d2d, mk.add);
        design().drawSymbol(d2d, "ellipsis.circle", c, pt(t.menuButton), brush_.Get());
        blend(d2d, false);
        right = c.x - pt(t.menuButton) * 0.5f - pt(10);
    }
    const float maxText = right - tx;
    if (edit_.empty()) {
        // Подсказка — «Поиск Spotlight» или имя режима (кнопка под курсором, открытый режим): одним цветом [M]
        textAt(d2d, placeholderText(), t.fontSize, DWRITE_FONT_WEIGHT_REGULAR, tx, baseline, maxText, ink(pal.secondaryLabel, a), TextAlign::Leading,
               false, t.fontTracking);
    }
    // Набранное: курсор где угодно, выделение, длинный запрос прокручивается за курсором (ui/TextEdit.h)
    TextEdit::Style st;
    st.text = col(pal.label, a);
    st.selection = col(pal.textSelection, a);
    // [M] Курсор ввода Spotlight (снимок Mac): в тёмном — чисто белый, не цвета акцента и не цвета текста; 2 × caretHeight,
    // середина — на caretDy от середины заглавных; в пустом поле — вплотную перед подсказкой (caretDx от начала текста)
    st.caret = env_.cfg->isDark() ? D2D1::ColorF(1, 1, 1, a) : col(pal.label, a);
    st.caretWidth = std::max(1.0f, pt(2));
    const float ch = pt(t.caretHeight);
    st.caretTop = capY - ch * 0.5f + pt(t.caretDy);
    st.caretBottom = st.caretTop + ch;
    st.emptyCaretDx = pt(t.caretDx);
    st.endPad = pt(3);
    st.focused = isOpen() && quickEditCell_ < 0; // набирают быстрые клавиши — курсор там
    st.caretOn = blink_.on();
    edit_.draw(d2d, brush_.Get(), typedFont, RectF{tx, r.y, maxText, barH}, st);
    // [M] Набранное — начало названия выделенного результата: остаток названия тем же шрифтом на светлой плашке, за ним
    // «— Открыть» вторичным; не начало — «— название». Пока в поле выделение (прошлый запрос при открытии) — нет
    if (hit && !edit_.hasSelection() && offers_.empty() && !cancel_ && !hit->target.starts_with(L"spot:")) {
        const std::wstring& typed = edit_.text();
        const std::wstring title = hit->system ? hit->title : lang::tr(hit->title);
        const float typedW = design().measureRaw(typedFont, typed);
        const bool prefix = title.size() > typed.size() &&
                            CompareStringEx(lang::localeName(), LINGUISTIC_IGNORECASE, title.c_str(), (int)typed.size(), typed.c_str(), (int)typed.size(),
                                            nullptr, nullptr, 0) == CSTR_EQUAL;
        const bool opens = hit->kind == SearchItem::Kind::App || hit->kind == SearchItem::Kind::Setting || hit->kind == SearchItem::Kind::File ||
                           hit->kind == SearchItem::Kind::Folder;
        const std::wstring rest = prefix ? title.substr(typed.size()) : std::wstring();
        const std::wstring hint = prefix ? (opens ? L"  —  " + lang::tr(L"Открыть") : std::wstring()) : L"  —  " + title;
        Font hf = design().font(t.completionHint, scale());
        const float restW = rest.empty() ? 0.0f : design().measureRaw(typedFont, rest);
        const float hintW = hint.empty() ? 0.0f : design().measureRaw(hf, hint);
        float x = tx + typedW;
        if (typedW + restW + hintW < maxText && (restW > 0 || hintW > 0)) {
            if (restW > 0) {
                const float h = pt(t.completionHeight), rad = pt(t.completionRadius), pad = pt(t.completionPad);
                const Ink fill = inkGray(t.vibrantCompletion, Color{pal.label.r, pal.label.g, pal.label.b, t.completionAlpha}, a);
                brush_->SetColor(fill.color);
                blend(d2d, fill.add);
                d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x - pad, capY - h * 0.5f, x + restW + hintW + pad * 2, capY + h * 0.5f), rad, rad),
                                          brush_.Get());
                blend(d2d, false);
                textAt(d2d, rest, t.fontSize, DWRITE_FONT_WEIGHT_MEDIUM, x, baseline, restW + pt(4), col(pal.label, a), TextAlign::Leading, true,
                       t.fontTracking);
                x += restW;
            }
            if (hintW > 0) textMid(d2d, hint, t.completionHint, DWRITE_FONT_WEIGHT_REGULAR, x, capY, hintW + pt(4), ink(pal.secondaryLabel, a),
                                   TextAlign::Leading, true);
        }
    }
}

void Spotlight::drawContent(ID2D1DeviceContext* d2d, float a) {
    addOn_ = false; // кадр начинается в слое содержимого, без обрезок
    clipStack_.clear();
    D2D1::Matrix3x2F base;
    d2d->GetTransform(&base);
    float layout = a;
    if (!isOpen() && !collapseClose_ && a < 0.999f) {
        // Исчезновение [M]: содержимое уменьшается к середине вместе с панелью (panelRect)
        const float k = (float)env_.cfg->motion().spotlight.closeScale + (1 - (float)env_.cfg->motion().spotlight.closeScale) * a;
        layout = 1.0f;
        d2d->SetTransform(D2D1::Matrix3x2F::Scale(k, k, D2D1::Point2F(pt(maxW_) * 0.5f, pt((float)height_.value()) * 0.5f)) * base);
    }
    drawBody(d2d, layout, a);
    blend(d2d, false); // назад в слой содержимого — он ляжет поверх через пересчёт
    d2d->SetTransform(base);
}

void Spotlight::drawBody(ID2D1DeviceContext* d2d, float layout, float a) {
    const auto& t = env_.cfg->theme().spotlight;
    const Palette& pal = env_.cfg->palette();
    const RectF r = panelRect(layout);
    const float barH = pt(t.barHeight);
    drawField(d2d, r, a);

    // Кнопки режимов: значок проявляется, когда круг почти на месте [M]; под курсором кнопка не меняется — режим
    // называет поле
    if (mode_ == Mode::Search) {
        GlassShape::Blob c[4];
        float glyph[4] = {};
        const int n = liquidCircles(c, layout, glyph);
        for (int i = 0; i < n; ++i) {
            if (glyph[i] <= 0.003f) continue;
            const float em = pt(t.buttonIcon) * (c[i].r * 2 / std::max(1.0f, pt(t.buttonSize)));
            // [M] Значок проступает из расфокуса: пока не проявился — размыт (кольцо из 8 копий и середина, яркость та же)
            const float blur = pt(t.glyphBlur) * (1 - glyph[i]);
            if (blur < 0.3f) {
                drawModeGlyph(d2d, Mode(i + 1), D2D1::Point2F(c[i].x, c[i].y), em, ink(pal.secondaryLabel, a * glyph[i]));
                continue;
            }
            const Ink k = ink(pal.secondaryLabel, a * glyph[i] / 9);
            for (int s = 0; s < 9; ++s) {
                const float ang = (float)s * 0.785398f, rr = s == 8 ? 0.0f : blur * 0.8f;
                drawModeGlyph(d2d, Mode(i + 1), D2D1::Point2F(c[i].x + rr * std::cos(ang), c[i].y + rr * std::sin(ang)), em, k);
            }
        }
    }

    if (mode_ != Mode::Search) {
        drawBrowse(d2d, r, a);
        return;
    }

    // Результаты — проявляются по мере раскрытия панели
    const float listH = r.h - barH;
    if (listH <= 1 || results_.empty()) return;
    const float reveal = std::clamp(listH / std::max(1.0f, pt(targetHeightPt() - t.barHeight)), 0.0f, 1.0f) * a;
    pushClip(d2d, D2D1::RectF(r.x, r.y + barH, r.right(), r.bottom()));
    const Ink line = ink(pal.quaternaryLabel, reveal);
    brush_->SetColor(line.color);
    blend(d2d, line.add);
    // [M] Линия — ровно в пиксель сразу под строкой (у Mac — один ряд, без полутона)
    const float lineY = std::round(r.y + barH);
    d2d->FillRectangle(D2D1::RectF(r.x + pt(t.separatorInset), lineY, r.right() - pt(t.separatorInset), lineY + std::max(1.0f, scale())),
                       brush_.Get());
    blend(d2d, false);
    drawChips(d2d, r, reveal);
    // [M] Строки: значок 32 (у программ — плитка, сквиркл ровно 32) в 36 от края, название 15 pt полужирное — середина
    // заглавных в titleY от верха строки, подпись 14 pt вторичным — в subtitleY; выделение — светлая плашка с полями,
    // справа место под полосу прокрутки; подписи «Приложение» справа у Mac нет
    const float top = r.y + resultsTop();
    const float content = pt(t_resultsContent()), visible = r.y + pt(targetHeightPt()) - top;
    const bool scrolls = content > visible + 1;
    pushClip(d2d, D2D1::RectF(r.x, top, r.right(), r.bottom()));
    const float rh = pt(t.rowHeight);
    for (size_t i = 0; i < results_.size(); ++i) {
        const float y = top + (float)i * rh - scroll_.value();
        if (y + rh < top || y > r.bottom()) continue;
        const SearchItem& it = results_[i];
        if ((int)i == sel_) {
            const Ink sk = inkGray(t.vibrantSelection, Color{pal.label.r, pal.label.g, pal.label.b, t.selectionAlpha}, reveal);
            brush_->SetColor(sk.color);
            blend(d2d, sk.add);
            const float rad = pt(t.selectionRadius);
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + pt(t.selectionInset), y, r.right() - pt(t.selectionInsetRight + (scrolls ? t.scroller : 0)),
                                                                    y + rh),
                                                        rad, rad),
                                      brush_.Get());
            blend(d2d, false);
        }
        // Значок: иконка приложения/файла или символ SF в круге
        const float icx = r.x + pt(t.rowIconX), icy = y + rh * 0.5f, isz = pt(t.rowIcon);
        float box = 1;
        if (ID2D1Bitmap* bmp = iconFor(it, t.rowIcon, nullptr, &box)) {
            const float bs = isz * box; // плитка программы больше рамки: её сквиркл — ровно rowIcon
            d2d->DrawBitmap(bmp, D2D1::RectF(icx - bs * 0.5f, icy - bs * 0.5f, icx + bs * 0.5f, icy + bs * 0.5f), reveal,
                            D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        } else if (!it.symbol.empty()) {
            Color circle = it.kind == SearchItem::Kind::Action ? pal.gray : it.kind == SearchItem::Kind::Folder ? pal.blue : pal.gray;
            if (it.kind == SearchItem::Kind::Calc) circle = pal.orange;
            brush_->SetColor(col(circle, reveal));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(icx - isz * 0.45f, icy - isz * 0.45f, icx + isz * 0.45f, icy + isz * 0.45f),
                                                        isz * 0.22f, isz * 0.22f),
                                      brush_.Get());
            brush_->SetColor(D2D1::ColorF(1, 1, 1, reveal));
            design().drawSymbol(d2d, it.symbol, D2D1::Point2F(icx, icy), isz * 0.5f, brush_.Get(), DWRITE_FONT_WEIGHT_MEDIUM);
        }
        const float textX = r.x + pt(t.rowTextX);
        const float titleW = std::max(0.f,drawTools(d2d,r,i,icy,r.right()-pt(t.selectionInsetRight+t.scroller),reveal)-textX);
        // Названия программ Windows, имена и пути файлов — как есть (не через таблицу перевода). [M] У Mac у строк две
        // строки — под названием, откуда результат; у программ и разделов настроек — их вид («Приложение», «Настройки»)
        const bool ownSub = !it.subtitle.empty();
        std::wstring sub=ownSub ? it.subtitle : it.detail;
        std::wstring dragging;
        const auto& title=dragLabels(it,dragging,sub)?dragging:it.title;
        if (sub.empty()) {
            textMid(d2d, title, t.titleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, textX, y + rh * 0.5f, titleW, ink(pal.label, reveal), TextAlign::Leading,
                    it.system);
        } else {
            textMid(d2d, title, t.titleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, textX, y + pt(t.titleY), titleW, ink(pal.label, reveal), TextAlign::Leading,
                    it.system);
            textMid(d2d, sub, t.subtitleSize, DWRITE_FONT_WEIGHT_REGULAR, textX, y + pt(t.subtitleY), titleW, ink(pal.secondaryLabel, reveal),
                    TextAlign::Leading, ownSub && it.system);
        }
    }
    popClip(d2d);
    // Полоса прокрутки — как у панелей режимов
    if (scrolls) {
        const float w = pt(t.scrollerKnob), inset = pt(t.scrollerInset);
        const float trackTop = top + inset, trackBottom = r.bottom() - inset;
        const float track = std::max(1.0f, trackBottom - trackTop);
        const float knob = std::clamp(track * visible / content, std::min(pt(t.scrollerMinKnob), track), track);
        const float ky = trackTop + (track - knob) * std::clamp(scroll_.value() / std::max(1.0f, content - visible), 0.0f, 1.0f);
        const float kx = r.right() - inset - w;
        Color kc = pal.label;
        kc.a = t.scrollerAlpha;
        brush_->SetColor(col(kc, reveal));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(kx, ky, kx + w, ky + knob), w * 0.5f, w * 0.5f), brush_.Get());
    }
    popClip(d2d);
}

std::vector<RECT> Spotlight::hitRects() {
    const auto& t = env_.cfg->theme().spotlight;
    RectF r = panelRect(1.0f);
    std::vector<RECT> out{RECT{(LONG)std::floor(r.x), (LONG)std::floor(r.y), (LONG)std::ceil(r.right()), (LONG)std::ceil(r.bottom())}};
    // Кнопки режимов (и промежутки между ними) — часть окна, пока они видны или выплывают: курсор между кнопками не
    // «уходит» из Spotlight, и имя режима в поле остаётся
    if (mode_ == Mode::Search && (liquid_ == Liquid::Out || buttonsShown() > 0.01 || circle_[0].value() > 0.01)) {
        const RectF last = buttonRect(3);
        out.push_back(RECT{(LONG)std::floor(groupLeft()), (LONG)std::floor(r.y), (LONG)std::ceil(last.right()), (LONG)std::ceil(r.y + pt(t.barHeight))});
    }
    return out;
}

int Spotlight::rowAt(POINT p) const {
    const auto& t = env_.cfg->theme().spotlight;
    RectF r = panelRect(1.0f);
    const float y0 = r.y + resultsTop();
    if (p.x < r.x || p.x > r.right() || p.y < y0 || p.y >= std::min(r.bottom(),r.y + pt(targetHeightPt()))) return -1;
    int i = (int)((p.y - y0 + scroll_.value()) / pt(t.rowHeight));
    return i >= 0 && i < (int)results_.size() ? i : -1;
}

LPCWSTR Spotlight::cursorAt(POINT p) {
    const auto& t = env_.cfg->theme().spotlight;
    const RectF r = panelRect(1.0f);
    float right = r.right();
    if (mode_ == Mode::Apps || mode_ == Mode::Files || mode_ == Mode::Clipboard) right -= pt(t.menuButtonRight) + pt(t.menuButton) * 0.5f;
    return p.x >= r.x + pt(t.textX) && p.x <= right && p.y >= r.y && p.y < r.y + pt(t.barHeight) ? IDC_IBEAM : nullptr;
}

void Spotlight::holdHover() {
    POINT c{};
    if (GetCursorPos(&c)) stillCursor_ = c;
}

void Spotlight::onMouse(UINT msg, POINT p) {
    // Самопроверка: настоящая мышь не вмешивается (курсор пользователя может стоять над панелью)
    if (testMode() && !testEvent()) return;
    // Содержимое появилось или сменилось под неподвижным курсором — Windows шлёт WM_MOUSEMOVE и без движения: выделение
    // и кнопки режимов отзываются, только когда мышь и правда сдвинулась (как у Mac)
    if (msg == WM_MOUSEMOVE && !testEvent()) {
        POINT c{};
        if (GetCursorPos(&c) && c.x == stillCursor_.x && c.y == stillCursor_.y) return;
        stillCursor_ = POINT{LONG_MIN, LONG_MIN};
    }
    if (msg == WM_MOUSEMOVE) pointerActivity(testEvent()); // над самим Spotlight — тоже движение мыши
    if (msg == WM_MOUSELEAVE) {
        // Курсор ушёл из Spotlight: кнопки остаются (их прячет только набор), имя режима в поле — нет [M]
        hoverButton_ = labelButton_ = -1;
        if (mode_ != Mode::Search) browseMouse(msg, p);
        invalidate();
        return;
    }
    // Строка поиска: щелчок ставит курсор, двойной — выделяет слово, тройной — всё, протягивание — выделение
    if(mode_==Mode::Search && changeLevel(msg,p)) return;
    if(msg==WM_LBUTTONDOWN || msg==WM_RBUTTONDOWN) {
        pressedResult_.clear();confirmButton_=previewPressed_=false;
        if(msg==WM_RBUTTONDOWN && !confirm_.empty()) {confirm_.clear();invalidate();}
    }
    if (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) {
        const int i = mode_ == Mode::Search ? rowAt(p) : cellAt(p);
        const auto* hit = contextItem(i);
        std::wstring path = hit ? locationOf(*hit) : std::wstring();
        if (msg == WM_RBUTTONDOWN) {
            contextPressed_ = std::move(path);
            if (!contextPressed_.empty()) {
                (mode_ == Mode::Search ? sel_ : bsel_) = i;
                holdHover();
                invalidate();
            }
        } else {
            const auto pressed = std::exchange(contextPressed_,{});
            if (!pressed.empty() && pressed == path) showItemMenu(i,p);
        }
        return;
    }
    if (msg == WM_LBUTTONDOWN && cursorAt(p)) {
        selectingText_ = true;
        edited(edit_.mouseDown((float)p.x, GetKeyState(VK_SHIFT) < 0));
        return;
    }
    if (selectingText_) {
        if (msg == WM_MOUSEMOVE) edited(edit_.mouseDrag((float)p.x));
        if (msg == WM_LBUTTONUP) selectingText_ = false;
        return;
    }
    if (mode_ != Mode::Search) {
        browseMouse(msg, p);
        return;
    }
    if (msg == WM_MOUSEMOVE) {
        // Кнопка под курсором называет режим в пустом поле; между кнопками имя остаётся, ушёл с них — пропадает [M]
        const int b = buttonAt(p);
        const int label = b >= 0 ? b : inButtonGroup(p) ? labelButton_ : -1;
        if (b != hoverButton_ || label != labelButton_) {
            hoverButton_ = b;
            labelButton_ = label;
            invalidate();
        }
    }
    if (msg == WM_LBUTTONDOWN) {
        pressButton_ = buttonAt(p);
        if (pressButton_ >= 0) {
            invalidate();
            return;
        }
    }
    if (msg == WM_LBUTTONUP && pressButton_ >= 0) {
        const int was = pressButton_;
        pressButton_ = -1;
        if (buttonAt(p) == was) setMode(Mode(was + 1));
        invalidate();
        return;
    }
    if (msg == WM_LBUTTONDOWN) {
        // Плашка-источник: только её результаты; ещё раз — снова все
        if (const int c = chipAt(p); c >= 0) {
            chip_ = chip_ == c ? -1 : c;
            applyResultChip();
            sel_ = 0;
            const float target = targetHeightPt();
            height_.setTarget(target, target > height_.value() ? env_.cfg->motion().spotlight.expand : env_.cfg->motion().spotlight.collapse);
            holdHover();
            invalidate();
            return;
        }
    }
    if (msg == WM_MOUSEWHEEL && !results_.empty()) {
        scroll_.setMax(std::max(0.0f, pt(t_resultsContent()) - resultsVisible()));
        if (scroll_.scrollBy(wheelPixels(p.x, pt(env_.cfg->theme().scrollLine), resultsVisible() * 0.9f), env_.cfg->motion().scroll)) invalidate();
        return;
    }
    int i = rowAt(p);
    if (msg == WM_MOUSEMOVE && i >= 0 && i != sel_) {
        confirm_.clear();confirmButton_=false;
        sel_ = i;
        invalidate();
    } else if(msg==WM_LBUTTONDOWN && i>=0) {
        const auto& key=results_[i].target;
        if(key!=confirm_) confirm_.clear();
        pressedResult_=key;
        confirmButton_=!confirm_.empty() && confirmButton(panelRect(1),i).contains(float(p.x),float(p.y));
        previewPressed_=previewAt(p,i);
        sel_=i;invalidate();
    } else if(msg==WM_LBUTTONUP) {
        auto key=std::exchange(pressedResult_,{});
        const bool ok=std::exchange(confirmButton_,false);
        const bool look=std::exchange(previewPressed_,false);
        invalidate();
        if(i<0 || key.empty() || key!=results_[i].target) return;
        if(ok) {
            if(key==confirm_ && confirmButton(panelRect(1),i).contains(float(p.x),float(p.y))) accept(key,true);
        } else if(look) {
            if(previewAt(p,i)) preview(results_[i]);
        } else if(!previewAt(p,i)) launch(i);
    }
}

bool Spotlight::keyDown(WPARAM vk, int mods) {
    if(dragLevel_>=0) {onCaptureLost();return true;}
    historyKey_=false;
    // Набирают быстрые клавиши действия — все клавиши в их поле (↩ и Esc — в WM_CHAR)
    if (quickEditCell_ >= 0) {
        if (vk != VK_TAB && quickEdit_.keyDown(vk, mods) != TextEdit::Result::Ignored) {
            blink_.restart();
            invalidate();
        }
        return true;
    }
    // Ctrl+1…4 — режимы (⌘1…⌘4 у Mac)
    const auto& t=env_.cfg->theme().spotlight;
    if(vk=='H' && mods==TextEdit::kCtrl && t.activityHistory && env_.cfg->theme().spotlightResults.calc) {
        setMode(Mode::Search);typed();setQuery(lang::tr(L"история вычислений"));
        historyKey_=true;return true;
    }
    if(const auto* item=contextItem(mode_==Mode::Search?sel_:bsel_)) {
        if(!edit_.hasSelection() && vk=='C' && mods==TextEdit::kCtrl && item->kind==SearchItem::Kind::Calc) {
            if(testMode() || shellops::copyText(item->target,inputWindow())) trackMath(*item);
            return true;
        }
        if(t.resultTools && vk==VK_F3 && !mods && onPreview) {preview(*item);return true;}
        if(t.resultTools && vk=='S' && mods==TextEdit::kCtrl && onShelf &&
           env_.cfg->theme().island.enabled && env_.cfg->theme().island.shelf) {
            const auto path=locationOf(*item);
            if(!path.empty()) {hide(true);onShelf(path);return true;}
        }
    }
    if (vk == VK_APPS || (vk == VK_F10 && (mods & TextEdit::kShift))) {
        showItemMenu(mode_ == Mode::Search ? sel_ : bsel_);
        return true;
    }
    if ((mods & TextEdit::kCtrl) && !(mods & TextEdit::kShift) && vk >= '1' && vk <= '4') {
        setMode(Mode(vk - '0'));
        return true;
    }
    if (mode_ != Mode::Search) {
        // Панель режима: ↑ ↓ — по строкам (в сетке — на ряд), ← → в сетке — по значкам, пока поле пустое (с набранным
        // они двигают курсор ввода)
        const bool grid = gridLayout();
        switch (vk) {
        case VK_DOWN: moveSelection(0, 1); return true;
        case VK_UP: moveSelection(0, -1); return true;
        case VK_LEFT:
        case VK_RIGHT:
            if (grid && edit_.empty() && !mods) {
                moveSelection(vk == VK_RIGHT ? 1 : -1, 0);
                return true;
            }
            break;
        }
    } else {
        if(vk==VK_DOWN || vk==VK_UP) {confirm_.clear();pressedResult_.clear();confirmButton_=false;}
        switch (vk) {
        case VK_DOWN:
            if (!results_.empty()) sel_ = (sel_ + 1) % (int)results_.size();
            ensureResultVisible(sel_);
            invalidate();
            return true;
        case VK_UP:
            if (!results_.empty()) sel_ = (sel_ + (int)results_.size() - 1) % (int)results_.size();
            ensureResultVisible(sel_);
            invalidate();
            return true;
        }
    }
    // Поле поиска: ← →, Home/End, Delete, Ctrl+A/C/X/V/Z
    const TextEdit::Result r = edit_.keyDown(vk, mods);
    edited(r);
    return r != TextEdit::Result::Ignored;
}

bool Spotlight::onKeyMsg(UINT msg, WPARAM wp) {
    if (msg == WM_KEYDOWN) {
        int mods = 0;
        if (GetKeyState(VK_SHIFT) < 0) mods |= TextEdit::kShift;
        if (GetKeyState(VK_CONTROL) < 0) mods |= TextEdit::kCtrl;
        return keyDown(wp, mods);
    }
    if (msg != WM_CHAR) return false;
    const wchar_t c = (wchar_t)wp;
    if(std::exchange(historyKey_,false) && c==8) return true;
    if(c==27 && !confirm_.empty()) {confirm_.clear();pressedResult_.clear();confirmButton_=false;invalidate();return true;}
    if (quickEditCell_ >= 0) {
        // Поле быстрых клавиш: ↩ — сохранить, Esc — отменить; не длиннее quickKeysMax
        const auto& t = env_.cfg->theme().spotlight;
        if (c == 13) endQuickEdit(true);
        else if (c == 27) endQuickEdit(false);
        else if (c >= 0x20 && !quickEdit_.hasSelection() && (int)quickEdit_.text().size() >= t.quickKeysMax) {
        } else if (quickEdit_.character(c) != TextEdit::Result::Ignored) {
            blink_.restart();
            invalidate();
        }
        return true;
    }
    switch (c) {
    case 27: // Esc: сначала очистить (и метку категории), потом закрыть — как в macOS [M]; из режима панель сворачивается
             // к строке и гаснет
        if (!edit_.empty() || category_ >= 0) {
            const bool token = category_ >= 0;
            category_ = -1;
            edit_.set(L"");
            edited(TextEdit::Result::Changed);
            if (token) rebuildBrowse();
        } else {
            if (mode_ != Mode::Search) {
                collapseClose_ = true;
                closeSpring = &env_.cfg->motion().spotlight.hideCollapse;
            }
            hide(true);
        }
        return true;
    case 13:
        if (mode_ == Mode::Search) launch(sel_);
        else openCell(bsel_);
        return true;
    case 10: // Ctrl+Enter — ⌘↩ у Mac: показать файл, папку или программу в Проводнике (в Finder)
        if(mode_==Mode::Search && sel_>=0 && sel_<int(results_.size()) &&
           !confirm_.empty() && confirm_==results_[sel_].target) {
            const auto key=confirm_;
            accept(key,true);
        } else if (mode_ == Mode::Search) reveal(sel_);
        else revealCell(bsel_);
        return true;
    case 8: // Backspace в пустом поле режима — стереть метку категории, без неё — назад к строке поиска
        if (mode_ != Mode::Search && edit_.empty()) {
            if (category_ >= 0) {
                category_ = -1;
                blink_.restart();
                rebuildBrowse();
            } else {
                setMode(Mode::Search);
            }
            return true;
        }
        break;
    }
    edited(edit_.character(c)); // буквы, Backspace (Ctrl+Backspace — слово)
    return true;
}

std::wstring Spotlight::locationOf(const SearchItem& item) {
    if (item.kind != SearchItem::Kind::File && item.kind != SearchItem::Kind::Folder && item.kind != SearchItem::Kind::App) return {};
    auto path = item.kind == SearchItem::Kind::App && !item.exe.empty() ? item.exe : item.target;
    if (path.size() < 3 || path.find_first_of(L"\"\r\n") != std::wstring::npos || path.find(L'\0') != std::wstring::npos) return {};
    const bool disk = ((path[0]>=L'A' && path[0]<=L'Z') || (path[0]>=L'a' && path[0]<=L'z')) &&
                      path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
    if (!disk && (!path.starts_with(L"\\\\") || path.starts_with(L"\\\\.\\"))) return {};
    std::replace(path.begin(),path.end(),L'/',L'\\');
    while (path.size()>3 && path.back() == L'\\') path.pop_back();
    return path;
}

const SearchItem* Spotlight::contextItem(int i) const {
    if (i < 0) return nullptr;
    if (mode_ == Mode::Search) return i < (int)results_.size() ? &results_[i] : nullptr;
    if (mode_ == Mode::Files || mode_ == Mode::Apps) return i < (int)cells_.size() ? &cells_[i].item : nullptr;
    return nullptr;
}

void Spotlight::showItemMenu(int index,std::optional<POINT> anchor) {
    const SearchItem* hit = contextItem(index);
    if (!onMenu || !hit) return;
    // Не запоминаем индекс. Ответ поиска может изменить выдачу за время выбора.
    const SearchItem item = *hit;
    const auto path = locationOf(item);
    if (path.empty()) return;
    if (!anchor) {
        const RectF r = panelRect(1);
        const bool rows = mode_ == Mode::Search;
        const float x = rows ? r.x + pt(env_.cfg->theme().spotlight.textX) : r.x + cells_[index].rect.cx();
        const float y0 = rows ? r.y + resultsTop() : browseTop(r);
        const float y = y0 + (rows ? (index+0.5f)*pt(env_.cfg->theme().spotlight.rowHeight) : cells_[index].rect.cy()) - scroll_.value();
        anchor = POINT{LONG(std::lround(x)),LONG(std::lround(std::clamp(y,y0,std::max(y0,r.bottom()-1))))};
    }
    const auto& cr = contentRect();
    anchor->x += cr.left;
    anchor->y += cr.top;
    MenuItem show, launchHere, copy;
    show.title = L"Показать в Проводнике";
    show.icon = "folder";
    show.shortcut = L"Ctrl+Enter";
    show.action = [this,item]{ revealItem(item); };
    launchHere.title = L"Открыть";
    launchHere.icon = "arrow.up.forward.square";
    launchHere.shortcut = L"Enter";
    launchHere.action = [this,item]{ if (!testMode()) { hide(true); open(item); } };
    copy.title = L"Скопировать путь";
    copy.icon = "doc.on.doc";
    copy.action = [this,path]{ if (!testMode()) shellops::copyPathsAsText({path}); };
    std::vector<MenuItem> items{std::move(launchHere),std::move(show),MenuItem::sep(),std::move(copy)};
    if(item.kind==SearchItem::Kind::Folder && finder::validAddress(item.target)) {
        const bool prefer=env_.cfg->theme().finderEnabled;
        MenuItem other;other.title=prefer?L"Открыть в Проводнике":L"Открыть в Finder";other.icon="folder";
        other.action=[this,target=item.target,prefer]{
            if(testMode()) return;
            hide(true);
            if(prefer) openShellPath(target);else finder::launchBrowser(target);
        };
        items.insert(items.begin()+1,std::move(other));
    }
    addFileTools(items,item);
    onMenu(std::move(items),*anchor,monitor_);
}

void Spotlight::revealItem(SearchItem item) {
    auto path = locationOf(item);
    if (path.empty()) return;
    if (locationHandler_) { locationHandler_(path); return; }
    if (testMode()) return;
    hide(true);
    revealInExplorer(path);
}

void Spotlight::reveal(int index) {
    if (const auto* item = contextItem(index)) revealItem(*item);
}

void Spotlight::launch(int index) {
    if (index < 0 || index >= (int)results_.size()) return;
    const SearchItem it = results_[index];
    if(it.target.starts_with(L"spot:")) {accept(it.target,false);return;}
    hide(true);
    open(it);
}

void Spotlight::open(const SearchItem& it) {
    if(it.target.starts_with(L"spot:")) return;
    if(testMode()) {trackMath(it);return;}
    if (search_) search_->noteLaunch(it); // открытое чаще — выше в следующий раз
    // Раздел «Системных настроек» (и сами настройки — «pane:» без раздела)
    if (it.target.rfind(L"pane:", 0) == 0) {
        openSettingsApp(it.target.substr(5));
        return;
    }
    // Элемент или задача Панели управления
    if (syssearch::open(it.target)) return;
    // «Искать в интернете»: браузер по умолчанию с поиском набранного
    if (it.target.rfind(L"web:", 0) == 0) {
        std::string utf8 = narrow(it.target.substr(4)), url = "https://www.google.com/search?q=";
        for (unsigned char c : utf8) {
            if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') url += (char)c;
            else if (c == ' ') url += '+';
            else {
                char hex[4];
                snprintf(hex, sizeof(hex), "%%%02X", c);
                url += hex;
            }
        }
        openShellPath(widen(url));
        return;
    }
    switch (it.kind) {
    case SearchItem::Kind::Folder:
        if(env_.cfg->theme().finderEnabled && finder::validAddress(it.target)) finder::launchBrowser(it.target);
        else openShellPath(it.target);
        break;
    case SearchItem::Kind::App: launchApp(it.target); break;
    case SearchItem::Kind::Action:
        if (onAction) onAction(narrow(it.target));
        break;
    case SearchItem::Kind::Calc:
        if (shellops::copyText(it.target,inputWindow())) trackMath(it);
        break;
    default: openShellPath(it.target); break;
    }
}

POINT Spotlight::testButtonPoint(int i) const {
    const RectF b = buttonRect(i);
    return POINT{(LONG)std::lround(b.cx() / scale()), (LONG)std::lround(b.cy() / scale())};
}

POINT Spotlight::testBarPoint() const {
    const auto& t = env_.cfg->theme().spotlight;
    const RectF r = panelRect(1.0f);
    return POINT{(LONG)std::lround((r.x + pt(t.textX) + pt(40)) / scale()), (LONG)std::lround((r.y + pt(t.barHeight) * 0.5f) / scale())};
}

POINT Spotlight::testMenuButtonPoint() const {
    const auto& t = env_.cfg->theme().spotlight;
    const RectF r = panelRect(1.0f);
    return POINT{(LONG)std::lround((r.right() - pt(t.menuButtonRight)) / scale()), (LONG)std::lround((r.y + pt(t.barHeight) * 0.5f) / scale())};
}

} // namespace tahoe
