#include "ui/ControlPainter.h"
#include "platform/SystemStats.h"
#include "ui/Slider.h"
#include "design/Design.h"
#include "core/Lang.h"
#include "platform/AudioService.h"
#include "platform/BrightnessService.h"
#include "platform/MediaService.h"
#include "render/Draw2D.h"

#include <algorithm>

namespace tahoe {

namespace {

D2D1_COLOR_F withAlpha(Color c, float a) { return D2D1::ColorF(c.r, c.g, c.b, c.a * a); }
float lerpf(float a, float b, float t) { return a + (b - a) * t; }
D2D1_COLOR_F mixColor(D2D1_COLOR_F a, D2D1_COLOR_F b, float t) {
    return D2D1::ColorF(lerpf(a.r, b.r, t), lerpf(a.g, b.g, t), lerpf(a.b, b.b, t), lerpf(a.a, b.a, t));
}

// Английское слово (Tahoe переносит и его — по словарю). Только надёжные места: перед суффиксом («Accessibil-ity»,
// «Notifica-tions», «Bright-ness», «Record-ing») и между двумя согласными между гласными («Ac-cess», «Mag-nification»,
// «Stop-watch»), кроме пар, с которых начинается слог («Mi-crophone», «Micro-phone»); согласные прямо перед суффиксом
// не разделяем («Record-ing», а не «Recor-ding»). Одиночную согласную и стечения из трёх («Hot-spot», «Trans-port») не
// трогаем: по написанию их слог не угадать. Слева не меньше двух букв, справа — трёх
std::vector<size_t> englishHyphenPoints(const std::wstring& word) {
    const size_t n = word.size();
    if (n < 6) return {};
    std::wstring w(word);
    for (wchar_t& c : w) c = (wchar_t)towlower(c);
    auto vowel = [&](size_t i) { return wcschr(L"aeiou", w[i]) != nullptr || (w[i] == L'y' && i > 0); };
    auto onset = [&](size_t i) {
        static const wchar_t* kOnsets[] = {L"bl", L"br", L"ch", L"cl", L"cr", L"dr", L"fl", L"fr", L"gl",
                                           L"gr", L"ph", L"pl", L"pr", L"sh", L"th", L"tr", L"wh", L"wr"};
        for (const wchar_t* o : kOnsets)
            if (w.compare(i, 2, o) == 0) return true;
        return false;
    };
    std::vector<size_t> pts;
    size_t suffix = n;
    static const wchar_t* kSuffixes[] = {L"tions", L"tion", L"sions", L"sion", L"ments", L"ment", L"ness", L"ities", L"ity", L"ing",
                                         L"able", L"ible", L"less", L"ful"};
    for (const wchar_t* sfx : kSuffixes) {
        const size_t len = wcslen(sfx);
        if (n > len + 2 && w.compare(n - len, len, sfx) == 0) {
            suffix = n - len;
            pts.push_back(suffix);
            break;
        }
    }
    for (size_t i = 1; i < n; ++i) {
        if (!vowel(i - 1) || vowel(i)) continue;
        size_t j = i;
        while (j < n && !vowel(j)) ++j;
        if (j >= n) break;
        if (j - i == 2) {
            const size_t q = onset(i) ? i : i + 1;
            bool intoSuffix = q < suffix;
            for (size_t k = q; k < suffix && intoSuffix; ++k) intoSuffix = !vowel(k);
            if (!intoSuffix) pts.push_back(q);
        }
        i = j;
    }
    std::sort(pts.begin(), pts.end());
    pts.erase(std::unique(pts.begin(), pts.end()), pts.end());
    std::vector<size_t> out;
    for (size_t p : pts)
        if (p >= 2 && n - p >= 3) out.push_back(p);
    return out;
}

// Где в слове можно поставить перенос: [M] rec16 — Tahoe переносит длинные слова в названиях плиток («Заблоки-ровать
// экран», «Фокусиро-вание»). Правила П. Христова для русского (вариант Д. Хмелёва): й/ъ/ь не отрываются от предыдущей
// буквы, между гласными, «гласная+согласная | согласная+гласная» и т. п. Латинские слова по русским правилам рвались бы
// неверно — для них свои правила (englishHyphenPoints).
// Правила применяются по очереди, каждое — слева направо; уже поставленный перенос рвёт совпадение.
// Возвращает позиции (перенос перед буквой с этим номером), по краям слова остаётся не меньше двух букв
std::vector<size_t> hyphenPoints(const std::wstring& word) {
    std::string k(word.size(), '?');
    for (size_t i = 0; i < word.size(); ++i) {
        wchar_t c = word[i];
        if ((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z')) return englishHyphenPoints(word);
        if (c >= L'А' && c <= L'Я') c = (wchar_t)(c + 32);
        if (c == L'Ё') c = L'ё';
        if (wcschr(L"аеёиоуыэюя", c)) k[i] = 'g';
        else if (wcschr(L"йъь", c)) k[i] = 'x';
        else if (c >= L'а' && c <= L'я') k[i] = 's';
    }
    std::vector<bool> brk(word.size() + 1, false);
    struct Rule {
        const char* left;
        const char* right;
    };
    const Rule rules[] = {{"x", "**"}, {"g", "g*"}, {"gs", "sg"}, {"sg", "sg"}, {"gs", "ssg"}, {"gss", "ssg"}};
    for (const Rule& r : rules) {
        const std::string pat = std::string(r.left) + r.right;
        const size_t cut = std::strlen(r.left);
        for (size_t i = 0; i + pat.size() <= k.size();) {
            bool ok = true;
            for (size_t j = 0; j < pat.size() && ok; ++j) {
                const char c = k[i + j];
                ok = c != '?' && (pat[j] == '*' || pat[j] == c) && !(j > 0 && brk[i + j]);
            }
            if (ok) {
                // Дальше — с места переноса, а не с конца совпадения: иначе «ло-ки» съедало и «ки-ро»
                // («Забло-кировать» вместо «Заблоки-ровать»)
                brk[i + cut] = true;
                i += cut;
            } else {
                ++i;
            }
        }
    }
    std::vector<size_t> out;
    for (size_t p = 2; p + 2 <= word.size(); ++p)
        if (brk[p]) out.push_back(p);
    return out;
}

} // namespace

ControlPainter::ControlPainter(ID2D1DeviceContext* d2d, ID2D1SolidColorBrush* brush, const Env& env, float scale, bool lightText)
    : d2d_(d2d), brush_(brush), env_(env), scale_(scale), V_(env.cfg->vibrant(lightText)) {}

// ───────────────────────────── примитивы ─────────────────────────────

void ControlPainter::symbol(const char* name, float cx, float cy, float sizePx, D2D1_COLOR_F c, DWRITE_FONT_WEIGHT w, bool add) {
    if (std::string_view(name) == "bluetooth") {
        bluetoothRune(cx, cy, sizePx, c);
        return;
    }
    if (std::string_view(name) == "lock.display" && design().symbolCode("display") && design().symbolCode("lock.fill")) {
        // [M] rec16: Tahoe рисует lock.display «иерархически» — экран вторичным слоем (тусклее), замок — основным.
        // В шрифте это один глиф, поэтому собираем из двух: экран (display) тусклым, замок (lock.fill) — в его середине
        D2D1_COLOR_F dim = c;
        dim.a *= V_.glyphSecondary.a;
        symbol("display", cx, cy, sizePx, dim, w, add);
        const D2D1_SIZE_F ink = design().symbolSize("display", sizePx, w);
        symbol("lock.fill", cx, cy - ink.height * 0.11f, sizePx * 0.42f, c, w, add);
        return;
    }
    brush_->SetColor(c);
    if (add) d2d_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    design().drawSymbol(d2d_, name, D2D1::Point2F(cx, cy + pt(env_.cfg->theme().controlCenter.symbolDY)), sizePx, brush_, w);
    if (add) d2d_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
}

void ControlPainter::bluetoothRune(float cx, float cy, float sizePx, D2D1_COLOR_F c) {
    brush_->SetColor(c);
    drawBluetoothRune(d2d_, env_.dev->d2dFactory.Get(), brush_, cx, cy + pt(env_.cfg->theme().controlCenter.symbolDY), sizePx);
}

void ControlPainter::textAt(const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, float x, float baseline, float maxW, D2D1_COLOR_F c,
                            float animScale, bool add, bool raw) {
    if (s.empty()) return;
    Font f = design().font(sizePt, scale_ * animScale, w);
    auto lay = raw ? design().layoutRaw(f, s, std::max(1.0f, maxW), f.lineHeight * 2) : design().layout(f, s, std::max(1.0f, maxW), f.lineHeight * 2);
    if (!lay) return;
    ComPtr<IDWriteInlineObject> dots;
    env_.dev->dwrite->CreateEllipsisTrimmingSign(f.format.Get(), &dots);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    lay->SetTrimming(&trim, dots.Get());
    DWRITE_LINE_METRICS lm{};
    UINT32 lines = 0;
    lay->GetLineMetrics(&lm, 1, &lines);
    DWRITE_TEXT_METRICS tm{};
    lay->GetMetrics(&tm);
    brush_->SetColor(c);
    // «Светится» поверх стекла: цвет прибавляется к стеклу (plus-lighter) — на оранжевом текст тёплый, на синем холодный
    if (add) d2d_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    d2d_->DrawTextLayout(D2D1::Point2F(x, baseline - (tm.top + lm.baseline)), lay.Get(), brush_, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    if (add) d2d_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
}

std::vector<std::wstring> ControlPainter::wrap(const std::wstring& text, float sizePt, DWRITE_FONT_WEIGHT w, float maxW, float animScale,
                                               int maxLines, bool hyphenate) const {
    // Режем уже переведённую строку: куски русского названия в таблице перевода не найдутся
    const std::wstring s = lang::tr(text);
    Font f = design().font(sizePt, scale_ * animScale, w);
    auto fits = [&](const std::wstring& t) { return design().measure(f, t) <= maxW; };
    std::vector<std::wstring> words;
    for (size_t i = 0; i < s.size();) {
        size_t j = s.find(L' ', i);
        if (j == std::wstring::npos) j = s.size();
        if (j > i) words.push_back(s.substr(i, j - i));
        i = j + 1;
    }
    // Самая длинная часть слова с переносом, которая влезает после prefix; пусто — никакая
    auto split = [&](const std::wstring& prefix, const std::wstring& word, std::wstring& tail) -> std::wstring {
        const std::vector<size_t> points = hyphenPoints(word);
        for (auto it = points.rbegin(); it != points.rend(); ++it)
            if (fits(prefix + word.substr(0, *it) + L"-")) {
                tail = word.substr(*it);
                return word.substr(0, *it) + L"-";
            }
        return {};
    };
    std::vector<std::wstring> lines;
    std::wstring cur;
    auto room = [&] { return (int)lines.size() + 1 < maxLines; }; // ниже есть ещё строка
    for (std::wstring word : words) {
        const std::wstring next = cur.empty() ? word : cur + L" " + word;
        if (fits(next) || !room()) {
            cur = next;
            continue;
        }
        // Слово, которое влезает в строку целиком, переходит на новую строку; длиннее строки — переносится по слогам
        // (так делает Tahoe: «Заблоки-ровать / экран», а не «ровать эк-ран»)
        if (hyphenate && !fits(word)) {
            std::wstring tail;
            if (!cur.empty()) {
                const std::wstring head = split(cur + L" ", word, tail);
                lines.push_back(head.empty() ? cur : cur + L" " + head);
                if (!head.empty()) word = tail;
                cur.clear();
            }
            while (!fits(word) && room()) {
                const std::wstring head = split(L"", word, tail);
                if (head.empty()) break;
                lines.push_back(head);
                word = tail;
            }
            cur = word;
            continue;
        }
        if (!cur.empty()) lines.push_back(cur);
        cur = word;
    }
    if (!cur.empty()) lines.push_back(cur);
    return lines;
}

void ControlPainter::sliderTrack(float x0, float x1, float y, float th, float v, bool enabled, float a, float knob, float knobW, float knobH,
                                 float glass) {
    const VibrantColors& V = V_;
    brush_->SetColor(withAlpha(V.track, a));
    d2d_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y - th / 2, x1, y + th / 2), th / 2, th / 2), brush_);
    if (!enabled) return;
    brush_->SetColor(withAlpha(V.trackFill, a));
    const float t = std::clamp(v, 0.0f, 1.0f);
    float fx = x0 + (x1 - x0) * t;
    d2d_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y - th / 2, std::max(fx, x0 + th), y + th / 2), th / 2, th / 2), brush_);
    if (knob <= 0.001f || knobW <= 0) return;
    // [M] Ручка под курсором — белая «таблетка» у конца заливки: на 100 % её правый край совпадает с концом полосы
    const float kx = x0 + knobW / 2 + (x1 - x0 - knobW) * t;
    const float g = std::clamp(glass, 0.0f, 1.0f);
    // [M] Зажатый ползунок: таблетка вырастает в стекло того же центра — общее для всех ползунков оболочки (ui/Slider.h):
    // размеры — theme.controlCenter.knobPress*, цвета — colors.*.knobGlass*; белая заливка полосы под ним приглушена
    const auto& c = env_.cfg->theme().controlCenter;
    const GlassKnobStyle st = sliderGlassStyle(env_.cfg->palette(), pt(c.knobPressWidth), pt(c.knobPressHeight), pt(c.knobPressRadius),
                                               pt(c.knobGlowDy));
    const D2D1_POINT_2F at = D2D1::Point2F(kx, y);
    if (g > 0.001f) {
        // Белая заливка полосы под стеклом чуть приглушается (250 → 238)
        const D2D1_ROUNDED_RECT shape = glassKnobShape(at, knobW, knobH, g, st);
        d2d_->PushAxisAlignedClip(D2D1::RectF(shape.rect.left, y - th / 2, shape.rect.right, y + th / 2), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        brush_->SetColor(withAlpha(V.track, a * g * c.knobPressDim));
        d2d_->FillRoundedRectangle(shape, brush_);
        d2d_->PopAxisAlignedClip();
    }
    drawGlassKnob(d2d_, at, knobW, knobH, g, a, st, withAlpha(V.knob, knob), brush_);
}

float ControlPainter::sliderValue(ControlId id) const {
    const Controls::Services& svc = env_.controls->services();
    if (id == ControlId::Display) return svc.brightness ? svc.brightness->brightness() : 0.5f;
    return svc.audio ? (svc.audio->muted() ? 0.0f : svc.audio->volume()) : 0.5f;
}

D2D1_COLOR_F ControlPainter::accentFor(ControlId id, float a) const {
    const Palette& light = env_.cfg->theme().light; // символ в белом круге — цвета светлого оформления
    switch (id) {
    case ControlId::Focus: return withAlpha(light.indigo, a);
    case ControlId::Appearance: return withAlpha(light.label, a);
    case ControlId::AutohideDock: return withAlpha(light.label, a);
    default: return withAlpha(light.tint, a); // синий — цветом акцента
    }
}

// ───────────────────────────── модули ─────────────────────────────

void ControlPainter::module(const View& v, RectF r, float a, float s) {
    const ControlInfo* info = controlInfo(v.id);
    if (!info || a <= 0.002f) return;
    if (info->style == ControlStyle::NowPlaying) {
        nowPlaying(r, a, s);
        return;
    }
    if (info->style == ControlStyle::Stats) {
        stats(v, r, a, s);
        return;
    }
    if (info->style == ControlStyle::Slider) {
        if (v.size == ControlSize::Wide) slider(v, r, a, s);
        else compactSlider(v, r, a, s);
        return;
    }
    switch (v.size) {
    case ControlSize::Small: circle(v, *info, r, a, s); break;
    case ControlSize::Large: square(v, *info, r, a, s); break;
    default:
        if (info->style == ControlStyle::Battery) battery(v, r, a, s);
        else tile(v, *info, r, a, s);
        break;
    }
}

void ControlPainter::circle(const View& v, const ControlInfo& info, RectF r, float a, float s) {
    const auto& c = env_.cfg->theme().controlCenter;
    auto P = [&](float x) { return pt(x) * s; };
    const auto MEDIUM = DWRITE_FONT_WEIGHT_MEDIUM;
    const D2D1_COLOR_F glyph = withAlpha(V_.glyph, a);
    const bool available = env_.controls->available(v.id);
    if (info.style == ControlStyle::Battery) {
        // Круг «Аккумулятор»: символ батареи и проценты под ним
        const std::string sym = env_.controls->symbol(v.id);
        symbol(sym.c_str(), r.cx(), r.cy() - P(6), P(c.glyph * 0.8f), glyph, MEDIUM);
        Font f = design().font(c.subtitleSize, scale_ * s, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center);
        brush_->SetColor(withAlpha(V_.tileSubtitle, a));
        if (V_.plusLighter) d2d_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        design().drawText(d2d_, f, env_.controls->subtitle(v.id), D2D1::RectF(r.x, r.cy() + P(4), r.right(), r.cy() + P(18)), brush_);
        d2d_->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        return;
    }
    // Включённый переключатель: круг наливается белым, символ — цветом элемента (как у плиток)
    const float onT = info.style == ControlStyle::Toggle ? std::clamp(v.on, 0.0f, 1.0f) : 0.0f;
    if (onT > 0.002f) {
        brush_->SetColor(D2D1::ColorF(1, 1, 1, a * onT));
        d2d_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.cx(), r.cy()), r.w * 0.5f, r.h * 0.5f), brush_);
    }
    D2D1_COLOR_F gc = mixColor(glyph, accentFor(v.id, a), onT);
    if (!available) gc = withAlpha(V_.tertiary, a);
    const std::string sym = env_.controls->symbol(v.id);
    if (v.id == ControlId::Screenshot) {
        // [M] Tahoe рисует camera.viewfinder «иерархически»: уголки — вторичным слоем (тусклее), камера — основным.
        // В шрифте символ один, поэтому весь — тусклым, а середину (камеру, без уголков) — поверх обычным цветом
        symbol(sym.c_str(), r.cx(), r.cy(), P(c.glyph), withAlpha(V_.glyphSecondary, a), MEDIUM);
        const D2D1_SIZE_F ink = design().symbolSize(sym, P(c.glyph), MEDIUM);
        const float dy = pt(c.symbolDY);
        d2d_->PushAxisAlignedClip(D2D1::RectF(r.cx() - ink.width * 0.34f, r.cy() + dy - ink.height * 0.34f, r.cx() + ink.width * 0.34f,
                                              r.cy() + dy + ink.height * 0.34f),
                                  D2D1_ANTIALIAS_MODE_ALIASED);
        symbol(sym.c_str(), r.cx(), r.cy(), P(c.glyph), gc, MEDIUM);
        d2d_->PopAxisAlignedClip();
        return;
    }
    // Руна Bluetooth и символы в круге 1×1 — того же кегля, что символы круглых кнопок
    symbol(sym.c_str(), r.cx(), r.cy(), P(info.id == ControlId::Bluetooth ? c.tileSymbol * 1.15f : c.glyph), gc, MEDIUM);
}

void ControlPainter::tile(const View& v, const ControlInfo& info, RectF r, float a, float s) {
    const auto& c = env_.cfg->theme().controlCenter;
    auto P = [&](float x) { return pt(x) * s; };
    const auto SEMI = DWRITE_FONT_WEIGHT_SEMI_BOLD, MEDIUM = DWRITE_FONT_WEIGHT_MEDIUM;
    const D2D1_COLOR_F text = withAlpha(V_.label, a), sub = withAlpha(V_.tileSubtitle, a), dim = withAlpha(V_.tertiary, a);
    const D2D1_COLOR_F glyph = withAlpha(V_.glyph, a);
    const bool add = V_.plusLighter;
    const std::string sym = env_.controls->symbol(v.id);
    const std::wstring t1 = env_.controls->tileTitle(v.id);
    if (info.style == ControlStyle::Button) {
        // [M] Кнопка 2×1: значок без круга, название полужирным в одну–три строки, всё по центру по высоте
        symbol(sym.c_str(), r.x + P(c.mediumIconX), r.cy(), P(c.mediumSymbol), glyph, MEDIUM);
        const float tx = r.x + P(c.mediumTitleX), tw = r.right() - tx - P(c.mediumTitleRight);
        const std::vector<std::wstring> lines = wrap(t1, c.mediumTitleSize, SEMI, tw, s, 3, true);
        const float lh = P(c.mediumTitleLine);
        // Середина заглавных первой строки и последней — симметрично относительно середины плитки
        const float capMid = P(c.mediumTitleSize * 0.36f);
        float base = r.cy() + capMid - lh * (float)(lines.size() - 1) * 0.5f;
        for (const std::wstring& line : lines) {
            textAt(line, c.mediumTitleSize, SEMI, tx, base, tw, text, s, add);
            base += lh;
        }
        return;
    }
    // Переключатель 2×1: круг со значком — включено: белый круг и цветной символ, выключено: полупрозрачный круг.
    // Переход плавный: круг «наливается» белым, символ перекрашивается
    const float onT = std::clamp(v.on, 0.0f, 1.0f);
    const float ic = P(c.iconCircle);
    const float pad = (r.h - ic) * 0.5f;
    const float cx = r.x + pad + ic / 2, cy = r.cy();
    const D2D1_COLOR_F offFill = withAlpha(V_.fill, a);
    brush_->SetColor(D2D1::ColorF(lerpf(offFill.r, 1, onT), lerpf(offFill.g, 1, onT), lerpf(offFill.b, 1, onT), lerpf(offFill.a, a, onT)));
    d2d_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), ic / 2, ic / 2), brush_);
    const D2D1_COLOR_F gc = mixColor(glyph, accentFor(v.id, a), onT);
    if (v.id == ControlId::Bluetooth) bluetoothRune(cx, cy, P(c.tileSymbol), env_.controls->available(v.id) ? gc : dim);
    else symbol(sym.c_str(), cx, cy, P(c.tileSymbol), gc);
    const std::wstring t2 = env_.controls->subtitle(v.id);
    const float tx = r.x + P(c.tileTextX);
    const float tw = r.right() - tx - P(6.6f);
    // Длинный заголовок — на две строки (по словам, длинное слово — с переносом: «Фокусиро-вание» [M] rec16),
    // а всё вместе — по центру плитки (как «Do Not / Disturb / On» в Tahoe)
    const std::vector<std::wstring> tl = wrap(t1, c.titleSize, SEMI, tw, s, 2, true);
    const std::wstring line1 = tl.empty() ? t1 : tl[0], line2 = tl.size() > 1 ? tl[1] : L"";
    if (t2.empty() && line2.empty()) {
        // Одна строка — по центру плитки (по высоте заглавных)
        textAt(t1, c.titleSize, SEMI, tx, r.cy() + P(c.titleSize * 0.35f), tw, text, s, add);
    } else if (line2.empty()) {
        textAt(t1, c.titleSize, SEMI, tx, r.y + P(c.titleBaseline), tw, text, s, add);
        textAt(t2, c.subtitleSize, MEDIUM, tx, r.y + P(c.subtitleBaseline), tw, sub, s, add);
    } else {
        const float lh = P(c.titleSize * 1.18f);
        const float shift = lh * 0.5f; // три строки вместо двух — поднимаем на половину строки
        textAt(line1, c.titleSize, SEMI, tx, r.y + P(c.titleBaseline) - shift, tw, text, s, add);
        textAt(line2, c.titleSize, SEMI, tx, r.y + P(c.titleBaseline) - shift + lh, tw, text, s, add);
        textAt(t2, c.subtitleSize, MEDIUM, tx, r.y + P(c.subtitleBaseline) + lh - shift, tw, sub, s, add);
    }
    // [M] Под курсором у плиток с подробной панелью проявляется «›» — по центру по высоте, у правого края
    if (v.hover > 0.002f && info.detail)
        symbol("chevron.right", r.right() - P(c.chevronRightX), r.cy(), P(c.chevronSize), withAlpha(V_.chevron, a * v.hover),
               DWRITE_FONT_WEIGHT_MEDIUM, add);
}

void ControlPainter::square(const View& v, const ControlInfo& info, RectF r, float a, float s) {
    // [M] Квадрат 2×2 (галерея Tahoe: «Запустить заставку»; rec16: «Заблокировать экран»): символ вверху слева без
    // круга, название внизу слева. Переключатель 2×2 [≈] — как плитка 2×1, только крупнее: круг со значком вверху
    // слева (выключен — полупрозрачный, включён — белый с цветным символом), внизу название и состояние
    const auto& c = env_.cfg->theme().controlCenter;
    auto P = [&](float x) { return pt(x) * s; };
    const auto SEMI = DWRITE_FONT_WEIGHT_SEMI_BOLD;
    const bool toggle = info.style == ControlStyle::Toggle;
    const float onT = toggle ? std::clamp(v.on, 0.0f, 1.0f) : 0.0f;
    const D2D1_COLOR_F gc = mixColor(withAlpha(V_.glyph, a), accentFor(v.id, a), onT);
    const float sx = r.x + P(c.largeSymbolX), sy = r.y + P(c.largeSymbolY);
    if (toggle) {
        const float d = P(c.iconCircle);
        const D2D1_COLOR_F off = withAlpha(V_.fill, a);
        brush_->SetColor(D2D1::ColorF(lerpf(off.r, 1, onT), lerpf(off.g, 1, onT), lerpf(off.b, 1, onT), lerpf(off.a, a, onT)));
        d2d_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(sx, sy), d / 2, d / 2), brush_);
    }
    const std::string sym = env_.controls->symbol(v.id);
    symbol(sym.c_str(), sx, sy, P(toggle ? c.tileSymbol : c.largeSymbol), env_.controls->available(v.id) ? gc : withAlpha(V_.tertiary, a),
           DWRITE_FONT_WEIGHT_MEDIUM);
    const float tx = r.x + P(c.largeTitleX), tw = r.w - P(c.largeTitleX) * 2;
    const std::wstring sub = toggle ? env_.controls->subtitle(v.id) : std::wstring();
    const std::vector<std::wstring> lines = wrap(env_.controls->tileTitle(v.id), c.mediumTitleSize, SEMI, tw, s, sub.empty() ? 3 : 2, true);
    // Последняя строка (название или состояние) — на нижней базовой линии, остальные — выше
    const int count = (int)lines.size() + (sub.empty() ? 0 : 1);
    float base = r.y + P(c.largeTitleBaseline) - P(c.largeTitleLine) * (float)(count - 1);
    for (const std::wstring& line : lines) {
        textAt(line, c.mediumTitleSize, SEMI, tx, base, tw, withAlpha(V_.label, a), s, V_.plusLighter);
        base += P(c.largeTitleLine);
    }
    if (!sub.empty())
        textAt(sub, c.subtitleSize, DWRITE_FONT_WEIGHT_MEDIUM, tx, base, tw, withAlpha(V_.tileSubtitle, a), s, V_.plusLighter);
}

void ControlPainter::battery(const View& v, RectF r, float a, float s) {
    // [M] «Аккумулятор» 2×1 (галерея Tahoe): символ батареи и «100 %» вместе по центру плитки
    const auto& c = env_.cfg->theme().controlCenter;
    auto P = [&](float x) { return pt(x) * s; };
    const std::string sym = env_.controls->symbol(v.id);
    const std::wstring text = env_.controls->subtitle(v.id);
    Font f = design().font(c.batteryTextSize, scale_ * s, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    const D2D1_SIZE_F ink = design().symbolSize(sym, P(c.batterySymbol), DWRITE_FONT_WEIGHT_MEDIUM);
    const float gap = P(6), tw = design().measure(f, text);
    const float total = ink.width + gap + tw;
    const float x0 = r.cx() - total / 2;
    symbol(sym.c_str(), x0 + ink.width / 2, r.cy(), P(c.batterySymbol), withAlpha(V_.glyph, a), DWRITE_FONT_WEIGHT_MEDIUM);
    textAt(text, c.batteryTextSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, x0 + ink.width + gap, r.cy() + P(c.batteryTextSize * 0.36f), tw + P(4),
           withAlpha(V_.label, a), s, V_.plusLighter);
    if (v.hover > 0.002f)
        symbol("chevron.right", r.right() - P(c.chevronRightX), r.cy(), P(c.chevronSize), withAlpha(V_.chevron, a * v.hover),
               DWRITE_FONT_WEIGHT_MEDIUM, V_.plusLighter);
}

void ControlPainter::ring(float cx, float cy, float d, float w, float v, float a) {
    const float rad = (d - w) * 0.5f;
    brush_->SetColor(withAlpha(V_.fill, a));
    d2d_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), brush_, w);
    if (v <= 0.002f) return;
    brush_->SetColor(withAlpha(V_.glyph, a));
    if (v >= 0.999f) {
        d2d_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), brush_, w);
        return;
    }
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(env_.dev->d2dFactory->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return;
    const float ang = v * 6.2831853f;
    sink->BeginFigure(D2D1::Point2F(cx, cy - rad), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + rad * std::sin(ang), cy - rad * std::cos(ang)), D2D1::SizeF(rad, rad), 0,
                                  D2D1_SWEEP_DIRECTION_CLOCKWISE, v > 0.5f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    ComPtr<ID2D1StrokeStyle> round;
    D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND);
    env_.dev->d2dFactory->CreateStrokeStyle(sp, nullptr, 0, &round);
    d2d_->DrawGeometry(path.Get(), brush_, w, round.Get());
}

void ControlPainter::stats(const View& v, RectF r, float a, float s) {
    // [≈] «Система»: кольца загрузки процессора и видеокарты — как кольца аккумуляторов в виджете macOS: проценты
    // внутри кольца, под ним «ЦП 45°» (горячая — оранжевым); 2×2 — то же крупнее и с названием. Нет данных (галерея,
    // датчика нет) — пустые кольца и «—»
    const auto& c = env_.cfg->theme().controlCenter;
    const auto& st = c.stats;
    auto P = [&](float x) { return pt(x) * s; };
    const auto SEMI = DWRITE_FONT_WEIGHT_SEMI_BOLD, MEDIUM = DWRITE_FONT_WEIGHT_MEDIUM;
    const bool add = V_.plusLighter;
    const SystemStatsSample smp = env_.controls->services().stats ? env_.controls->services().stats->sample() : SystemStatsSample{};
    const D2D1_COLOR_F text = withAlpha(V_.label, a), sub = withAlpha(V_.tileSubtitle, a);
    const D2D1_COLOR_F hot = withAlpha(env_.cfg->theme().light.orange, a);
    struct Part {
        const wchar_t* label;
        float load, temp;
    };
    const Part parts[2] = {{L"ЦП", smp.cpuLoad, smp.cpuTemp}, {L"ГП", smp.gpuLoad, smp.gpuTemp}};
    auto tempColor = [&](float t) { return t >= st.hotTemp ? hot : text; };
    auto centred = [&](const std::wstring& t, float size, DWRITE_FONT_WEIGHT w, float cx, float baseline, D2D1_COLOR_F col, bool raw) {
        Font f = design().font(size, scale_ * s, w);
        const float tw = raw ? design().measureRaw(f, t) : design().measure(f, t);
        textAt(t, size, w, cx - tw / 2, baseline, tw + P(4), col, s, add, raw);
    };
    if (v.size == ControlSize::Large) {
        const float d = P(st.ringLarge), w = P(st.ringWidthLarge);
        textAt(L"Система", c.titleSize, SEMI, r.x + P(c.largeTitleX), r.y + P(c.titleBaseline), r.w - P(c.largeTitleX) * 2, text, s, add);
        const float cy = r.cy() + P(2);
        for (int i = 0; i < 2; ++i) {
            const Part& p = parts[i];
            const float cx = r.x + r.w * (i == 0 ? 0.27f : 0.73f);
            ring(cx, cy, d, w, p.load, a);
            centred(statsLoad(p.load), st.ringValueSize, SEMI, cx, cy + P(st.ringValueSize * 0.36f), text, true);
            const float by = cy + d / 2 + P(c.subtitleSize * 1.5f);
            centred(lang::tr(p.label) + L" " + statsTemp(p.temp), c.subtitleSize, MEDIUM, cx, by, p.temp >= st.hotTemp ? hot : sub, true);
        }
    } else {
        const float d = P(st.ringMedium), w = P(st.ringWidth);
        for (int i = 0; i < 2; ++i) {
            const Part& p = parts[i];
            const float cx = r.x + r.w * (i == 0 ? 0.27f : 0.73f), cy = r.y + P(st.mediumRingY);
            ring(cx, cy, d, w, p.load, a);
            centred(statsLoad(p.load), st.ringLabelSize, SEMI, cx, cy + P(st.ringLabelSize * 0.36f), text, true);
            centred(lang::tr(p.label) + L" " + statsTemp(p.temp), c.subtitleSize, MEDIUM, cx, r.y + P(st.mediumLabelBaseline),
                    tempColor(p.temp).a > 0 && p.temp >= st.hotTemp ? hot : sub, true);
        }
    }
}

void ControlPainter::slider(const View& v, RectF r, float a, float s) {
    const auto& c = env_.cfg->theme().controlCenter;
    auto P = [&](float x) { return pt(x) * s; };
    const bool display = v.id == ControlId::Display;
    const float val = v.value >= 0 ? v.value : sliderValue(v.id);
    const bool enabled = env_.controls->available(v.id);
    const D2D1_COLOR_F text = withAlpha(V_.label, a), dim = withAlpha(V_.tertiary, a), glyph = withAlpha(V_.glyph, a);
    const D2D1_COLOR_F tc = enabled ? text : dim, ic = enabled ? glyph : dim;
    const bool add = V_.plusLighter;
    // [M] подскок значка на том конце, до которого довели ручку
    const float endK = std::clamp(v.endK, -0.5f, 1.0f);
    const float endL = 1.0f + (v.endSide < 0 ? endK : 0.0f), endR = 1.0f + (v.endSide > 0 ? endK : 0.0f);
    textAt(display ? L"Дисплей" : L"Звук", c.titleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, r.x + P(c.sliderTitleX), r.y + P(c.sliderTitleBaseline),
           r.w - P(c.sliderTitleX) * 2, tc, s, add);
    // «›» — на высоте заголовка (по середине заглавных)
    if (v.hover > 0.002f)
        symbol("chevron.right", r.right() - P(c.chevronRightX), r.y + P(c.sliderTitleBaseline - c.titleSize * 0.36f), P(c.chevronSize),
               withAlpha(V_.chevron, a * v.hover), DWRITE_FONT_WEIGHT_MEDIUM, add);
    const float ty = r.y + P(c.trackY);
    const float tx0 = r.x + P(display ? c.trackStart : c.soundTrackStart);
    const float tx1 = r.right() - P(display ? c.trackEndInset : c.soundTrackEndInset);
    if (display) {
        symbol("sun.min.fill", r.x + P(c.sliderIconX), ty, P(c.sliderIconSmall) * endL, ic);
        symbol("sun.max.fill", r.right() - P(c.sliderIconRightX), ty, P(c.sliderIconBig) * endR, ic);
    } else {
        const Controls::Services& svc = env_.controls->services();
        symbol(svc.audio && svc.audio->muted() ? "speaker.slash.fill" : "speaker.fill", r.x + P(c.speakerIconX), ty, P(c.speakerSmall) * endL, ic);
        symbol("speaker.wave.3.fill", r.right() - P(c.soundIconRightX), ty, P(c.speakerBig) * endR, ic);
        // Кнопка выхода звука справа (как в Tahoe) — открывает список устройств
        const float bx = r.right() - P(c.outputButtonX), bd = P(c.outputButtonSize);
        brush_->SetColor(withAlpha(V_.button, a));
        d2d_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, ty), bd / 2, bd / 2), brush_);
        symbol("airplayaudio", bx, ty, P(c.outputButtonGlyph), ic, DWRITE_FONT_WEIGHT_MEDIUM);
    }
    sliderTrack(tx0, tx1, ty, P(c.trackHeight), val, enabled, a, v.knob ? 1.0f : 0.0f, P(c.knobWidth), P(c.knobHeight),
                std::clamp(v.knobGlass, 0.0f, 1.0f));
}

void ControlPainter::compactSlider(const View& v, RectF r, float a, float s) {
    // [M] Ползунок 2×1 (галерея Tahoe, «Звуки»): название сверху слева, у «Звука» — значок выхода справа вверху,
    // ниже — динамик (солнце) и полоса
    const auto& c = env_.cfg->theme().controlCenter;
    auto P = [&](float x) { return pt(x) * s; };
    const bool display = v.id == ControlId::Display;
    const bool enabled = env_.controls->available(v.id);
    const D2D1_COLOR_F tc = withAlpha(enabled ? V_.label : V_.tertiary, a), ic = withAlpha(enabled ? V_.glyph : V_.tertiary, a);
    textAt(display ? L"Дисплей" : L"Звук", c.titleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, r.x + P(c.compactTitleX),
           r.y + P(c.compactTitleBaseline), r.w * 0.6f, tc, s, V_.plusLighter);
    const float ty = r.y + P(c.trackY);
    const float endK = std::clamp(v.endK, -0.5f, 1.0f), endL = 1.0f + (v.endSide < 0 ? endK : 0.0f);
    if (!display) {
        symbol("airplayaudio", r.right() - P(c.compactButtonX), r.y + P(c.compactButtonY), P(c.outputButtonGlyph), ic, DWRITE_FONT_WEIGHT_MEDIUM);
        const Controls::Services& svc = env_.controls->services();
        symbol(svc.audio && svc.audio->muted() ? "speaker.slash.fill" : "speaker.wave.1.fill", r.x + P(c.compactIconX), ty,
               P(c.speakerSmall) * endL, ic);
    } else {
        symbol("sun.min.fill", r.x + P(c.compactIconX), ty, P(c.sliderIconSmall) * endL, ic);
    }
    sliderTrack(r.x + P(c.compactTrackStart), r.right() - P(c.compactTrackEndInset), ty, P(c.trackHeight), v.value >= 0 ? v.value : sliderValue(v.id), enabled, a,
                v.knob ? 1.0f : 0.0f, P(c.knobWidth), P(c.knobHeight), std::clamp(v.knobGlass, 0.0f, 1.0f));
}

void ControlPainter::nowPlaying(RectF r, float a, float s) {
    const auto& c = env_.cfg->theme().controlCenter;
    auto P = [&](float x) { return pt(x) * s; };
    const auto SEMI = DWRITE_FONT_WEIGHT_SEMI_BOLD, MEDIUM = DWRITE_FONT_WEIGHT_MEDIUM;
    const Controls::Services& svc = env_.controls->services();
    const MediaState md = svc.media ? svc.media->state() : MediaState{};
    const D2D1_COLOR_F text = withAlpha(V_.label, a), sub = withAlpha(V_.tileSubtitle, a), dim = withAlpha(V_.tertiary, a);
    const D2D1_COLOR_F glyph = withAlpha(V_.glyph, a);
    const bool add = V_.plusLighter;
    const float pad = P(c.npPad), art = P(c.npArt);
    const RectF ar{r.x + pad, r.y + pad, art, art};
    const float artR = P(7.7f);
    if (env_.artwork && md.has) {
        ComPtr<ID2D1RoundedRectangleGeometry> clip;
        env_.dev->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(ar), artR, artR), &clip);
        ComPtr<ID2D1Layer> layer;
        d2d_->CreateLayer(&layer);
        d2d_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), a),
                        layer.Get());
        d2d_->DrawBitmap(env_.artwork, toD2D(ar), 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        d2d_->PopLayer();
    } else {
        brush_->SetColor(withAlpha(V_.placeholder, a));
        d2d_->FillRoundedRectangle(D2D1::RoundedRect(toD2D(ar), artR, artR), brush_);
    }
    const float tw = r.w - pad * 2;
    const float base = r.y + P(c.npTitleBaseline);
    // [A] русская macOS: без музыки — «Не исполняется»
    textAt(md.has && !md.title.empty() ? md.title : L"Не исполняется", c.titleSize, SEMI, r.x + pad, base, tw, text, s, add);
    if (md.has) textAt(md.artist, c.subtitleSize, MEDIUM, r.x + pad, base + P(14.3f), tw, sub, s, add);
    const float cy = r.y + P(c.npControlsY), cx = r.cx();
    // Без музыки кнопки «светятся» слабо (как в Tahoe), с музыкой — белые
    const D2D1_COLOR_F gc = md.has ? glyph : dim;
    symbol("backward.fill", cx - P(c.npSkipDX), cy, P(c.npSkip), gc, SEMI, !md.has && add);
    symbol(md.playing ? "pause.fill" : "play.fill", cx, cy, P(c.npPlay), md.has ? glyph : sub, SEMI, !md.has && add);
    symbol("forward.fill", cx + P(c.npSkipDX), cy, P(c.npSkip), gc, SEMI, !md.has && add);
}

} // namespace tahoe
