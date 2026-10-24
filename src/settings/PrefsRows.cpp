// Строки страницы «Системных настроек»: высота, раскладка, рисование и попадания всех видов строк и элементов
// управления. Размеры — theme.json → prefs ([M] замеры по записям Mac пользователя, docs/settings-app.md)
#include "settings/PrefsWindow.h"
#include "core/Lang.h"
#include "render/Draw2D.h"
#include "ui/Slider.h"

namespace tahoe::prefs {

namespace {

Color withA(Color c, float k) {
    c.a *= k;
    return c;
}

Color mixC(Color a, Color b, float t) {
    return Color{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

bool hasIcon(const Row& r) { return !r.icon.empty() && r.kind != Kind::Header && r.kind != Kind::HeaderRow && r.kind != Kind::Profile; }

// Описание и ссылка «Подробнее…» одной строкой для переноса. Части переводятся по отдельности (склеенной строки в таблице
// перевода нет); ссылка в тексте — переводом «ссылка|…» (у английского Mac «Learn More…», на кнопке — «Details…»);
// linkStart/linkLen — где в строке ссылка
struct DescText {
    std::wstring text;
    UINT32 linkStart = 0, linkLen = 0;
};
DescText descText(const Row& r) {
    DescText d;
    d.text = lang::tr(r.desc);
    const std::wstring link = lang::trc(L"ссылка", r.link);
    if (!link.empty()) {
        if (!d.text.empty()) d.text += L" ";
        d.linkStart = (UINT32)d.text.size();
        d.linkLen = (UINT32)link.size();
        d.text += link;
    }
    return d;
}

} // namespace

// ───────────────────────────── размеры ─────────────────────────────

float RowPainter::descHeight(const Row& r, float width) {
    if (r.desc.empty() && r.link.empty()) return 0;
    const auto& t = w_.T();
    auto lay = w_.wrapped(w_.font(t.descSize), descText(r).text, std::max(1.0f, width), w_.pt(t.descLine));
    DWRITE_TEXT_METRICS m{};
    if (lay) lay->GetMetrics(&m);
    return std::ceil(m.height);
}

float RowPainter::buttonWidth(const std::wstring& title) {
    const auto& t = w_.T();
    return std::ceil(design().measure(w_.font(t.buttonTextSize), title)) + w_.pt(t.buttonPadH) * 2;
}

float RowPainter::footerButtonWidth(const FooterButton& b) {
    if (b.menu.empty()) return buttonWidth(b.title);
    return std::max(buttonWidth(b.title) + w_.pt(14), w_.pt(w_.T().menuButtonMinWidth));
}

std::vector<std::pair<float, float>> RowPainter::iconTileColumns(const Row& r, RectF row) {
    const auto& t = w_.T();
    auto P = [&](float v) { return w_.pt(v); };
    const std::string cur = r.choice ? r.choice() : "";
    // Колонка — по ширине подписи (у выбранной — полужирной, как у Mac: соседние колонки сдвигаются), не уже кольца
    std::vector<float> widths;
    float total = 0;
    for (const Option& o : r.options) {
        const Font f = w_.font(t.tileLabelSize, o.key == cur ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
        widths.push_back(std::max(std::ceil(design().measure(f, o.title)), P(t.iconTileSize) + P(t.iconTileRing) * 2));
        total += widths.back();
    }
    if (!widths.empty()) total += P(t.iconTileGap) * (float)(widths.size() - 1);
    std::vector<std::pair<float, float>> cols;
    float x = row.right() - P(t.tileRight) - total;
    for (float w : widths) {
        cols.emplace_back(x, w);
        x += w + P(t.iconTileGap);
    }
    return cols;
}

float RowPainter::popupWidth(const Row& r) {
    const auto& t = w_.T();
    const std::string cur = r.choice ? r.choice() : "";
    std::wstring label;
    bool icon = false;
    for (const Option& o : r.options)
        if (o.key == cur) {
            label = o.title;
            icon = o.color.a > 0;
        }
    return std::ceil(design().measure(w_.font(t.textSize), label)) + w_.pt(t.popupTextGap) + w_.pt(t.popupCircle) + (icon ? w_.pt(18) : 0);
}

namespace {
// Строки, у которых подпись и элемент стоят на первой строке, а не по центру высокой строки [M] s5/s6: плитки,
// образцы цвета, ползунок с флажком или подписями под ним
bool topAligned(const Row& r) {
    if (r.kind == Kind::Tiles || r.kind == Kind::Swatches) return true;
    if (r.kind == Kind::Slider && r.wide) return true;
    return r.kind == Kind::Slider && (!r.checkTitle.empty() || !r.minLabel.empty() || !r.maxLabel.empty());
}
} // namespace

float RowPainter::textLeftIn(const Row& r) {
    const auto& t = w_.T();
    auto P = [&](float v) { return w_.pt(v); };
    if (r.kind == Kind::Check) { // флажок, за ним значок и подпись (как в draw)
        const float boxRight = P(t.checkRowInset) + P((float)r.indent * 30) + P(t.checkSize);
        return r.icon.empty() ? boxRight + P(t.checkGap) : boxRight + P(t.checkIconGap) + P(t.checkRowIcon) + P(t.checkTextGap);
    }
    if (hasIcon(r)) {
        const bool big = (!r.subtitle.empty() && r.iconSize <= 0) || r.iconSize >= 26;
        return P(r.textX > 0 ? r.textX : big ? 50 : t.rowTextX);
    }
    return P(t.rowInset) + P((float)r.indent * 30);
}

float RowPainter::textRightIn(const Row& r, RectF row) {
    const auto& t = w_.T();
    auto P = [&](float v) { return w_.pt(v); };
    switch (r.kind) {
    case Kind::Switch: {
        // Кнопка-символ (лупа «Объектов входа») — слева от переключателя: текст кончается перед ней
        const float x = controlAt(r, row, row.cy()).x - P(t.controlGap);
        return r.accessory.empty() ? x : x - P(t.accessorySize) - P(t.accessoryGap);
    }
    case Kind::Button: {
        const float x = controlAt(r, row, row.cy()).x - P(t.controlGap);
        return r.note.empty() ? x : x - design().measure(w_.font(t.textSize), r.note) - P(t.valueGap); // пояснение перед кнопкой
    }
    case Kind::Popup:
    case Kind::Status:
    case Kind::Stepper:
    case Kind::Field: return controlAt(r, row, row.cy()).x - P(t.controlGap);
    case Kind::Check: return r.value.empty() && r.options.empty() ? row.right() - P(t.rowInset) : controlAt(r, row, row.cy()).x - P(t.controlGap);
    case Kind::Nav: return row.right() - P(t.chevronRight) - P(14);
    // Строка сведений: значение — с середины; без значения (заголовок с пояснением в группе [M] s5 «Результаты из
    // приложений») — текст во всю ширину
    case Kind::Info: return r.value.empty() && !r.info && !r.spinner ? row.right() - P(t.rowInset) : row.cx();
    default: return row.right() - P(t.rowInset);
    }
}

int RowPainter::titleLines(const Row& r, float width) {
    if (r.title.empty() || r.subtitle.size()) return 1;
    const auto& t = w_.T();
    auto P = [&](float v) { return w_.pt(v); };
    switch (r.kind) {
    case Kind::Switch:
    case Kind::Popup:
    case Kind::Button:
    case Kind::Info:
    case Kind::Nav:
    case Kind::Check:
    case Kind::Stepper:
    case Kind::Field: break;
    default: return 1;
    }
    const float tw = textRightIn(r, RectF{0, 0, width, P(t.rowHeight)}) - textLeftIn(r);
    const Font f = w_.font(t.textSize, r.bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_REGULAR);
    if (tw <= P(40) || design().measure(f, r.title) <= tw + 0.5f) return 1;
    auto lay = w_.wrapped(f, r.title, tw, P(16));
    DWRITE_TEXT_METRICS m{};
    if (!lay || FAILED(lay->GetMetrics(&m))) return 1;
    return std::max(1, (int)m.lineCount);
}

float RowPainter::height(const Row& r, float width) {
    const float h = heightOneLine(r, width);
    const int lines = titleLines(r, width);
    if (lines <= 1) return h;
    // [M] s8 «Экран блокировки» (кадр 26550): строка с подписью в две строки — 52: поля rowPadV и строки текста по 16
    // (а не высота однострочной плюс строка — у строки выбора вышло бы 53)
    const auto& t = w_.T();
    const float desc = descHeight(r, textRightIn(r, RectF{0, 0, width, w_.pt(t.rowHeight)}) - textLeftIn(r));
    return std::max(h, w_.pt(t.rowPadV) * 2 + w_.pt(16) * (float)lines + (desc > 0 ? w_.pt(t.descGap) + desc : 0));
}

float RowPainter::heightOneLine(const Row& r, float width) {
    const auto& t = w_.T();
    auto P = [&](float v) { return w_.pt(v); };
    // Описание переносится в ширину текста строки — те же края, что при рисовании
    const float descW = textRightIn(r, RectF{0, 0, width, P(t.rowHeight)}) - textLeftIn(r);
    const float headerW = width - P(50) - P(t.rowInset) - (r.set ? P(t.switchWidth) + P(t.controlGap) : 0);
    const float desc = descHeight(r, r.kind == Kind::HeaderRow ? headerW : descW);
    const float descBlock = desc > 0 ? P(t.descGap) + desc : 0;
    switch (r.kind) {
    case Kind::Header: {
        // Шапка: значок, название, описание по центру
        const std::wstring text = descText(r).text;
        auto lay = w_.wrapped(w_.font(t.headerDescSize), text, width - P(t.headerDescInset * 2), P(t.headerDescLine));
        DWRITE_TEXT_METRICS m{};
        if (lay && !text.empty()) lay->GetMetrics(&m);
        return P(t.headerIconTop + t.headerIcon + t.headerTitleGap + t.headerTitleLine + t.headerDescGap) + std::ceil(m.height) +
               P(t.headerPadBottom);
    }
    case Kind::HeaderRow:
        return std::max(P(t.headerRowIcon) + P(16), P(t.rowPadV) * 2 + P(16) + descBlock);
    case Kind::Nav:
        if (!r.subtitle.empty()) return P(t.rowPadV) * 2 + P(16) + P(16) + descBlock;
        return std::max(hasIcon(r) ? P(t.iconRowHeight) : P(t.rowHeight), P(t.rowPadV) * 2 + P(16) + descBlock);
    case Kind::Info:
        // [M] s3: строка со значением и «ⓘ» («Автообновление — Выкл. ⓘ») — 38; со значком [M] s8 «Хранилище» — 44 (шаг 45)
        if (hasIcon(r)) return std::max(P(t.iconRowHeight), P(t.rowPadV) * 2 + P(16) + descBlock);
        return std::max(r.info ? P(t.infoRowHeight) : P(t.rowHeight), P(t.rowPadV) * 2 + P(16) + descBlock);
    case Kind::Popup: return std::max(P(r.accessory.empty() ? t.popupRowHeight : t.accessoryRowHeight), P(t.rowPadV) * 2 + P(16) + descBlock);
    case Kind::Check:
        // [M] s5 «Строка меню»: строка флажка со значком — 44 (шаг 45)
        return std::max(!r.icon.empty() ? P(t.iconRowHeight) : P(t.rowHeight), P(t.rowPadV) * 2 + P(16) + descBlock);
    case Kind::Switch:
        // [M] s5 Spotlight «Результаты из приложений»: строка переключателя со значком — 43 (шаг 44); с подзаголовком
        // [M] s8 «Объекты входа» — 52, как строка-переход с подзаголовком
        if (!r.subtitle.empty()) return P(t.rowPadV) * 2 + P(16) + P(16) + descBlock;
        if (!r.icon.empty()) return std::max(P(t.switchIconRowHeight), P(t.rowPadV) * 2 + P(16) + descBlock);
        return std::max(P(t.rowHeight), P(t.rowPadV) * 2 + P(16) + descBlock);
    case Kind::Slider:
        if (r.wide) return P(t.sliderRowHeight) + descBlock;
        if (!r.checkTitle.empty()) return P(t.rowPadV) * 2 + P(8) + P(t.sliderCheckGap) + P(t.checkSize) / 2 + descBlock;
        if (!r.minLabel.empty() || !r.maxLabel.empty()) return std::max(P(t.sliderLabeledRowHeight), P(t.rowPadV) * 2 + P(16) + descBlock);
        return std::max(P(t.rowHeight) + (r.ticks > 0 ? P(t.sliderTicksExtra) : 0), P(t.rowPadV) * 2 + P(16) + descBlock);
    case Kind::SliderPair: return P(t.sliderRowHeight);
    case Kind::Segmented: return r.wide ? P(t.segmentHeight) + P(t.rowPadV) * 2 : std::max(P(t.popupRowHeight), P(t.rowPadV) * 2 + P(16) + descBlock);
    case Kind::Radio: {
        if (r.inlineOptions) return std::max(P(t.rowHeight), P(t.rowPadV) * 2 + P(16) + descBlock);
        float h = P(t.rowPadV) + (r.title.empty() ? 0 : P(16) + P(6)) + P(t.radioRowHeight) * (float)r.options.size() + P(4);
        return h + descBlock;
    }
    case Kind::Text: return P(t.rowPadV) * 2 + desc;
    case Kind::Tiles:
        if (r.wide) return P(t.iconTilesRowHeight) + descBlock;
        return std::max(P(t.tileTop) + P(t.tileHeight) + P(4) + P(14) + P(t.tileBottom), P(t.rowPadV) * 2 + P(16) + descBlock);
    case Kind::Swatches: return P(t.swatchRowHeight);
    case Kind::List: {
        const bool header = !r.title.empty() && r.wide;
        // [M] s6: таблица с шапкой — во всю ширину группы, без полей: шапка 28, строки 24 (+1 снизу); с «+ −» [M] s8 —
        // тело не меньше listMinBody, под ним линия и полоса кнопок
        const bool buttons = r.wide && (r.add || r.remove);
        if (header || buttons) {
            float body = P(t.listRowHeight) * (float)r.options.size();
            if (buttons) body = r.options.empty() ? std::max(body, P(t.listMinBody)) : body + P(t.listBodyPad);
            return (header ? P(t.listHeaderHeight) : 0) + body + P(1) + (buttons ? P(t.listFooterHeight) : 0);
        }
        // [M] s4 «Дисплеи»: строки — в listPadTop от верха группы, следующая строка (переключатель) — без линии,
        // её середина — в 18 под концом списка минус listPadBottom
        return P(t.listPadTop) + P(t.listRowHeight) * (float)r.options.size() + P(t.listPadBottom);
    }
    case Kind::Status: return std::max(P(t.iconRowHeight), P(t.rowPadV) * 2 + P(16) + descBlock);
    case Kind::Progress: return P(t.progressHeight);
    case Kind::Buttons: return P(t.buttonHeight);
    case Kind::Profile: return P(r.wide ? t.deviceRowHeight : t.profileHeight);
    case Kind::Custom: return r.height ? r.height(width) : P(t.rowHeight);
    default: return std::max(P(t.rowHeight), P(t.rowPadV) * 2 + P(16) + descBlock);
    }
}

RectF RowPainter::control(const Row& r, RectF row) {
    const auto& t = w_.T();
    // Элемент — напротив первой строки текста, если под ней что-то есть (описание, подзаголовок) или подпись переносится
    // [M] s8 «Экран блокировки»: «2 минуты ⌃⌄» — на высоте первой строки «Выключать дисплей… при работе / от аккумулятора»
    const bool top = !r.desc.empty() || !r.link.empty() || !r.subtitle.empty() || topAligned(r) || titleLines(r, row.w) > 1;
    return controlAt(r, row, top ? row.y + w_.pt(t.rowPadV) + w_.pt(8) : row.cy());
}

RectF RowPainter::controlAt(const Row& r, RectF row, float lineCy) {
    const auto& t = w_.T();
    auto P = [&](float v) { return w_.pt(v); };
    const float right = row.right() - P(t.rowInset);
    switch (r.kind) {
    case Kind::Switch: {
        // [M] s8 «Экран блокировки»: с кнопкой («Задать…») переключатель левее, кнопка — у правого края
        const float shift = r.value.empty() ? 0 : buttonWidth(r.value) + P(t.controlGap);
        return RectF{right - shift - P(t.switchWidth), lineCy - P(t.switchHeight) / 2, P(t.switchWidth), P(t.switchHeight)};
    }
    case Kind::HeaderRow:
        return RectF{right - P(t.switchWidth), row.y + P(t.rowPadV) + P(8) - P(t.switchHeight) / 2, P(t.switchWidth), P(t.switchHeight)};
    case Kind::Popup: {
        const float w = popupWidth(r);
        const float acc = r.accessory.empty() ? 0 : P(t.accessoryRight) + P(t.accessorySize) + P(t.accessoryGap) - P(t.popupRight);
        return RectF{row.right() - P(t.popupRight) - acc - w, lineCy - P(t.popupCircle) / 2, w, P(t.popupCircle)};
    }
    case Kind::Button:
    case Kind::Status:
    case Kind::Check: {
        if (r.kind == Kind::Check && !r.options.empty()) { // [M] s8 «Строка меню»: «Показывать во время использования ⌃⌄»
            const float w = popupWidth(r);
            return RectF{row.right() - P(t.popupRight) - w, lineCy - P(t.popupCircle) / 2, w, P(t.popupCircle)};
        }
        if (r.kind == Kind::Check && r.value.empty()) return RectF{right, row.cy(), 0, 0};
        const float w = buttonWidth(r.value);
        return RectF{right - w, lineCy - P(t.buttonHeight) / 2, w, P(t.buttonHeight)};
    }
    case Kind::Slider: {
        if (r.wide) {
            const float y = row.y + P(t.rowPadV) + P(16) + P(t.sliderTitleGap);
            return RectF{row.x + P(t.rowInset), y, row.w - P(t.rowInset) * 2, P(t.sliderKnobHeight)};
        }
        // [M] s6: справа, шириной 248 + значки по краям (13 через 8); ползунок с подписями, но без значков — той же
        // общей ширины («Баланс» под «Громкостью на выходе»)
        const bool labels = r.minIcon.empty() && r.maxIcon.empty() && (!r.minLabel.empty() || !r.maxLabel.empty());
        const float iconW = (!r.minIcon.empty() || labels ? P(t.sliderIcon) + P(t.sliderIconGap) : 0);
        const float iconW2 = (!r.maxIcon.empty() || labels ? P(t.sliderIcon) + P(t.sliderIconGap) : 0);
        const float w = P(t.sliderWidth) + iconW + iconW2;
        return RectF{right - w, lineCy - P(t.sliderKnobHeight) / 2, w, P(t.sliderKnobHeight)};
    }
    case Kind::Segmented: {
        if (r.wide) return RectF{row.x + P(t.rowInset), row.y + P(t.rowPadV), row.w - P(t.rowInset) * 2, P(t.segmentHeight)};
        float w = 0;
        for (const Option& o : r.options) w = std::max(w, design().measure(w_.font(t.textSize), o.title));
        w = (w + P(24)) * (float)r.options.size();
        return RectF{right - w, lineCy - P(t.segmentHeight) / 2, w, P(t.segmentHeight)};
    }
    case Kind::Stepper:
        return RectF{right - P(t.stepperWidth), lineCy - P(t.stepperHeight) / 2, P(t.stepperWidth), P(t.stepperHeight)};
    case Kind::Field: {
        const float w = std::min(row.w * 0.55f, P(260));
        return RectF{right - w, lineCy - P(t.fieldHeight) / 2, w, P(t.fieldHeight)};
    }
    default:
        return RectF{right, row.cy(), 0, 0};
    }
}

RectF RowPainter::fieldTextBox(RectF c) { return RectF{c.x + w_.pt(7), c.y, c.w - w_.pt(14), c.h}; }

RectF RowPainter::sliderTrack(const Row& r, RectF row, bool second) {
    const auto& t = w_.T();
    auto P = [&](float v) { return w_.pt(v); };
    if (r.kind == Kind::SliderPair) {
        // Два ползунка рядом [M] s5 «Панель Dock»: первый — 239 от края строки, второй — с 277 до края (без поля 10)
        const float y = row.y + P(t.rowPadV) + P(16) + P(t.sliderTitleGap);
        if (!second) return RectF{row.x + P(t.rowInset), y, P(t.sliderPairWidth1), P(t.sliderKnobHeight)};
        const float x = row.x + P(t.sliderPairX2);
        return RectF{x, y, row.right() - P(t.rowInset) - x, P(t.sliderKnobHeight)};
    }
    RectF c = control(r, row);
    if (!r.wide) {
        if (!r.minIcon.empty()) {
            c.x += P(t.sliderIcon) + P(t.sliderIconGap);
            c.w -= P(t.sliderIcon) + P(t.sliderIconGap);
        }
        if (!r.maxIcon.empty()) c.w -= P(t.sliderIcon) + P(t.sliderIconGap);
    }
    return c;
}

SliderTrack RowPainter::knobTrack(const Row& r, RectF row, bool second) {
    const RectF tr = sliderTrack(r, row, second);
    return SliderTrack{tr.x, tr.right(), w_.pt(w_.T().sliderKnobWidth)};
}

RectF RowPainter::checkUnderSlider(const Row& r, RectF row) {
    const auto& t = w_.T();
    auto P = [&](float v) { return w_.pt(v); };
    const float tw = std::ceil(design().measure(w_.font(t.textSize), r.checkTitle));
    const float w = P(t.checkSize) + P(t.checkGap) + tw;
    const float cy = row.y + P(t.rowPadV) + P(8) + P(t.sliderCheckGap);
    return RectF{row.right() - P(t.rowInset) - w, cy - P(9), w, P(18)};
}

double RowPainter::sliderValue(const Row& r, RectF row, float x, bool second) {
    const double k = knobTrack(r, row, second).fraction(x);
    const double mn = second ? r.min2 : r.min, mx = second ? r.max2 : r.max;
    double v = mn + k * (mx - mn);
    if (r.step > 0) v = mn + std::round((v - mn) / r.step) * r.step;
    return std::clamp(v, std::min(mn, mx), std::max(mn, mx));
}

// ───────────────────────────── элементы ─────────────────────────────

void RowPainter::drawSwitch(ID2D1DeviceContext* d2d, RectF c, float t, float tColor, bool pressed, bool enabled) {
    const auto& T = w_.T();
    const PrefsColors& C = w_.C();
    const float a = enabled ? 1.0f : 0.45f;
    // [M] s4: «таблетка» перескакивает почти сразу, дорожка перекрашивается следом (своя пружина)
    const float tc = std::clamp(tColor, 0.0f, 1.0f);
    // Дорожка — капсула: серая → синяя; «таблетка» — белая, чуть вытягивается, пока нажата [M] s5: 36 × 16, таблетка 21 × 13.5
    w_.fillRound(d2d, c, c.h / 2, withA(mixC(C.switchOff, w_.accent(C.switchOn), tc), a));
    const float in = w_.pt(T.switchKnobInset);
    float kw = w_.pt(T.switchKnobWidth) * (pressed ? 1.0f + T.switchPressStretch : 1.0f);
    const float kh = w_.pt(T.switchKnobHeight);
    const float x = c.x + in + (c.w - in * 2 - kw) * t;
    const RectF k{x, c.cy() - kh / 2, kw, kh};
    w_.fillRound(d2d, RectF{k.x, k.y + w_.pt(0.5f), k.w, k.h}, kh / 2, withA(C.switchKnobShadow, a));
    w_.fillRound(d2d, k, kh / 2, withA(C.switchKnob, a));
}

void RowPainter::drawCheck(ID2D1DeviceContext* d2d, RectF c, float t, bool pressed, bool enabled) {
    const auto& T = w_.T();
    const PrefsColors& C = w_.C();
    const float a = enabled ? 1.0f : 0.45f;
    Color fill = mixC(C.checkOff, w_.accent(C.checkOn), t);
    if (pressed) fill = mixC(fill, Color{0, 0, 0, fill.a}, 0.15f);
    w_.fillRound(d2d, c, w_.pt(T.checkRadius), withA(fill, a));
    if (t > 0.02f) {
        ComPtr<ID2D1PathGeometry> geo;
        w_.device()->d2dFactory->CreatePathGeometry(&geo);
        ComPtr<ID2D1GeometrySink> sink;
        if (geo && SUCCEEDED(geo->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(c.x + c.w * 0.25f, c.y + c.h * 0.52f), D2D1_FIGURE_BEGIN_HOLLOW);
            const D2D1_POINT_2F pts[2] = {{c.x + c.w * 0.42f, c.y + c.h * 0.70f}, {c.x + c.w * 0.76f, c.y + c.h * 0.30f}};
            sink->AddLines(pts, 2);
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            ComPtr<ID2D1StrokeStyle> st;
            w_.device()->d2dFactory->CreateStrokeStyle(
                D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0, &st);
            d2d->DrawGeometry(geo.Get(), w_.brush(C.checkMark, a * std::clamp(t, 0.0f, 1.0f)), w_.pt(1.9f), st.Get());
        }
    }
}

void RowPainter::drawRadio(ID2D1DeviceContext* d2d, RectF c, float t, bool pressed, bool enabled) {
    const auto& T = w_.T();
    const PrefsColors& C = w_.C();
    const float a = enabled ? 1.0f : 0.45f;
    Color fill = mixC(C.checkOff, w_.accent(C.checkOn), t);
    if (pressed) fill = mixC(fill, Color{0, 0, 0, fill.a}, 0.15f);
    d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.cx(), c.cy()), c.w / 2, c.h / 2), w_.brush(fill, a));
    if (t > 0.02f) {
        const float r = w_.pt(T.radioDot) * 0.5f * std::clamp(t, 0.0f, 1.0f);
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.cx(), c.cy()), r, r), w_.brush(C.checkMark, a));
    }
}

void RowPainter::drawButton(ID2D1DeviceContext* d2d, RectF c, const std::wstring& title, bool pressed, bool enabled, bool primary, bool hover) {
    const auto& T = w_.T();
    const PrefsColors& C = w_.C();
    const float a = enabled ? 1.0f : 0.45f;
    // Окно не в фокусе: основная кнопка — как обычная (без синего) [M]
    if (!w_.isActive()) primary = false;
    Color fill = primary ? C.buttonDefault : (pressed ? C.buttonPressed : C.button);
    if (primary && pressed) fill = mixC(fill, Color{0, 0, 0, 1}, 0.15f);
    (void)hover;
    // [M] c-00.24.43, s8: кнопки Tahoe — 24 pt с «непрерывным» углом 7 (не капсулы), заливка — фон, затемнённый на ~9 %
    if (auto geo = makeContinuousRect(w_.device()->d2dFactory.Get(), toD2D(c), std::min(w_.pt(T.buttonRadius), c.h / 2),
                                      w_.config()->theme().cornerExponent))
        d2d->FillGeometry(geo.Get(), w_.brush(fill, a));
    else
        w_.fillRound(d2d, c, w_.pt(T.buttonRadius), withA(fill, a));
    design().drawText(d2d, w_.font(T.buttonTextSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center), title, toD2D(c),
                      w_.brush(primary ? C.buttonDefaultText : C.buttonText, a));
}

void RowPainter::drawHelp(ID2D1DeviceContext* d2d, RectF c, bool pressed) {
    const PrefsColors& C = w_.C();
    d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.cx(), c.cy()), c.w / 2, c.h / 2), w_.brush(pressed ? C.buttonPressed : C.button));
    design().drawSymbol(d2d, "questionmark", D2D1::Point2F(c.cx(), c.cy()), c.h * 0.5f, w_.brush(C.buttonText), DWRITE_FONT_WEIGHT_SEMI_BOLD);
}

void RowPainter::drawPopupButton(ID2D1DeviceContext* d2d, RectF c, const std::wstring& value, const Icon& icon, bool pressed, bool enabled,
                                 bool hot) {
    const auto& T = w_.T();
    const PrefsColors& C = w_.C();
    const float a = enabled ? 1.0f : 0.45f;
    const float d = w_.pt(T.popupCircle);
    const float cx = c.right() - d / 2;
    const float textRight = cx - d / 2 - w_.pt(T.popupTextGap);
    const Font f = w_.font(T.textSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing);
    if (hot && enabled) {
        // [M] s5: под курсором и с открытым меню — плашка цвета кнопки под текстом и стрелками, кружка нет
        float left = textRight - design().measure(w_.font(T.textSize), value);
        if (icon.type == Icon::Type::Dot) left -= w_.pt(6) + w_.pt(13);
        const float h = w_.pt(T.popupHotHeight);
        w_.fillRound(d2d, RectF{left - w_.pt(T.popupHotPadL), c.cy() - h / 2, c.right() + w_.pt(T.popupHotPadR) - left + w_.pt(T.popupHotPadL), h},
                     w_.pt(T.popupHotRadius), pressed ? C.buttonPressed : C.button);
    }
    design().drawText(d2d, f, value, D2D1::RectF(c.x - w_.pt(4), c.cy() - w_.pt(10), textRight, c.cy() + w_.pt(10)), w_.brush(C.label, a));
    if (icon.type == Icon::Type::Dot) {
        const float tw = design().measure(w_.font(T.textSize), value);
        const float dr = w_.pt(6.5f);
        const float dx = textRight - tw - w_.pt(6) - dr;
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dx, c.cy()), dr, dr), w_.brush(icon.tint, a));
    }
    if (!(hot && enabled))
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, c.cy()), d / 2, d / 2), w_.brush(pressed ? C.buttonPressed : C.popupCircle, a));
    design().drawSymbol(d2d, "chevron.up.chevron.down", D2D1::Point2F(cx, c.cy()), w_.pt(T.popupGlyph), w_.brush(C.popupGlyph, a),
                        DWRITE_FONT_WEIGHT_SEMI_BOLD);
}

void RowPainter::drawSlider(ID2D1DeviceContext* d2d, RectF track, float t, int ticks, float glass, bool enabled, bool fill) {
    const auto& T = w_.T();
    const PrefsColors& C = w_.C();
    const float a = enabled ? 1.0f : 0.45f;
    const float th = w_.pt(T.sliderTrack), kw = w_.pt(T.sliderKnobWidth), kh = w_.pt(T.sliderKnobHeight);
    const float cy = track.cy();
    const float kx = track.x + kw / 2 + (track.w - kw) * std::clamp(t, 0.0f, 1.0f);
    w_.fillRound(d2d, RectF{track.x, cy - th / 2, track.w, th}, th / 2, withA(C.sliderTrack, a));
    // [M] s8: пока ручку держат, заливка светлее (вместе со стеклом ручки)
    if (fill) w_.fillRound(d2d, RectF{track.x, cy - th / 2, kx - track.x, th}, th / 2, withA(w_.accent(mixC(C.sliderFill, C.sliderFillPressed, std::clamp(glass, 0.0f, 1.0f))), a));
    // Деления под дорожкой [M] s5 (размер Dock), s6 (громкость)
    if (ticks > 1)
        for (int i = 0; i < ticks; ++i) {
            const float x = track.x + kw / 2 + (track.w - kw) * (float)i / (float)(ticks - 1);
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, cy + th / 2 + w_.pt(T.sliderTickGap)), w_.pt(1), w_.pt(1)), w_.brush(C.sliderTick, a));
        }
    // Ручка — белая «таблетка» с тенью; зажатая [M] s8 вырастает в стекло 24 × 20 того же центра (тень уходит с ней)
    const float g = std::clamp(glass, 0.0f, 1.0f);
    const RectF knob{kx - kw / 2, cy - kh / 2, kw, kh};
    if (g < 0.999f)
        for (int i = 1; i <= 3; ++i) {
            const float e = w_.pt(0.5f) * (float)i;
            w_.fillRound(d2d, RectF{knob.x - e, knob.y - e + w_.pt(1), knob.w + e * 2, knob.h + e * 2}, kh / 2 + e,
                         withA(C.sliderKnobShadow, a * (1.0f - g) / 3.0f));
        }
    // Стекло — общее для всех ползунков оболочки (ui/Slider.h): размеры свои, цвета — colors.*.knobGlass*
    const GlassKnobStyle st = sliderGlassStyle(w_.config()->palette(), w_.pt(T.knobPressWidth), w_.pt(T.knobPressHeight),
                                               w_.pt(T.knobPressRadius), w_.pt(T.knobGlowDy));
    drawGlassKnob(d2d, D2D1::Point2F(kx, cy), kw, kh, g, a, st, D2D1::ColorF(C.sliderKnob.r, C.sliderKnob.g, C.sliderKnob.b, C.sliderKnob.a),
                  w_.brush(Color{1, 1, 1, 1}));
}

void RowPainter::drawSpinner(ID2D1DeviceContext* d2d, float cx, float cy, float size) {
    // Индикатор ожидания macOS: 8 лепестков, яркость бежит по кругу
    const PrefsColors& C = w_.C();
    const double period = w_.config()->motion().prefs.spinnerPeriod;
    const double phase = std::fmod(w_.clock() / std::max(0.1, period), 1.0);
    const int n = 8;
    for (int i = 0; i < n; ++i) {
        const float ang = (float)(2 * kPi * i / n - kPi / 2);
        const float r0 = size * 0.22f, r1 = size * 0.48f;
        const double lead = std::fmod(phase * n - i + n, (double)n) / n;
        const float alpha = 0.25f + 0.75f * (float)(1.0 - lead);
        d2d->DrawLine(D2D1::Point2F(cx + std::cos(ang) * r0, cy + std::sin(ang) * r0), D2D1::Point2F(cx + std::cos(ang) * r1, cy + std::sin(ang) * r1),
                      w_.brush(C.secondaryLabel, alpha), std::max(1.0f, size * 0.12f));
    }
}

void RowPainter::drawChevron(ID2D1DeviceContext* d2d, float cx, float cy, Color c) {
    design().drawSymbol(d2d, "chevron.right", D2D1::Point2F(cx, cy), w_.pt(w_.T().chevronSize), w_.brush(c), DWRITE_FONT_WEIGHT_SEMI_BOLD);
}

// ───────────────────────────── текст строки ─────────────────────────────

void RowPainter::drawText(ID2D1DeviceContext* d2d, const Row& r, RectF area, float topY) {
    const auto& t = w_.T();
    const PrefsColors& C = w_.C();
    const float a = r.enabled ? 1.0f : 0.45f;
    const Font f = w_.font(t.textSize, r.bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_REGULAR);
    float y = topY + w_.pt(16);
    if (!r.title.empty() && r.subtitle.empty() && design().measure(f, r.title) > area.w + 0.5f && area.w > w_.pt(40)) {
        // Не влезает — переносится на следующие строки (как у Mac), а не обрезается
        if (auto lay = w_.wrapped(f, r.title, area.w, w_.pt(16))) {
            DWRITE_TEXT_METRICS m{};
            lay->GetMetrics(&m);
            d2d->DrawTextLayout(D2D1::Point2F(area.x, topY), lay.Get(), w_.brush(C.label, a));
            y = topY + w_.pt(16) * (float)std::max<UINT32>(1, m.lineCount);
        }
    } else {
        design().drawText(d2d, f, r.title, D2D1::RectF(area.x, topY, area.right(), topY + w_.pt(16)), w_.brush(C.label, a));
    }
    if (!r.subtitle.empty()) {
        float x = area.x;
        if (r.statusColor.a > 0) {
            const float d = w_.pt(w_.T().dotSize);
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + d / 2, y + w_.pt(7.5f)), d / 2, d / 2), w_.brush(r.statusColor, a));
            x += d + w_.pt(6);
        }
        design().drawText(d2d, w_.font(t.descSize), r.subtitle, D2D1::RectF(x, y, area.right(), y + w_.pt(15)), w_.brush(C.secondaryLabel, a));
        y += w_.pt(16);
    }
    if (!r.desc.empty() || !r.link.empty()) {
        y += w_.pt(t.descGap);
        const DescText dt = descText(r);
        auto lay = w_.wrapped(w_.font(t.descSize), dt.text, area.w, w_.pt(t.descLine));
        if (!lay) return;
        ComPtr<ID2D1SolidColorBrush> link;
        if (dt.linkLen && SUCCEEDED(d2d->CreateSolidColorBrush(toD2D(withA(C.link, a)), &link)))
            lay->SetDrawingEffect(link.Get(), DWRITE_TEXT_RANGE{dt.linkStart, dt.linkLen});
        d2d->DrawTextLayout(D2D1::Point2F(area.x, y), lay.Get(), w_.brush(C.secondaryLabel, a));
    }
}

// ───────────────────────────── строка целиком ─────────────────────────────

void RowPainter::draw(ID2D1DeviceContext* d2d, const Row& r, RectF row, int hoverPart, int pressPart, bool rowHover) {
    const auto& t = w_.T();
    const PrefsColors& C = w_.C();
    auto P = [&](float v) { return w_.pt(v); };
    const float a = r.enabled ? 1.0f : 0.45f;
    const RectF c = control(r, row);
    // [M] s2: у строки состояния («● Сеть Wi-Fi выключена» + «Подробнее…») текст — на первой строке, кнопка — по центру
    const bool oneLine = !topAligned(r) && r.kind != Kind::Status && r.desc.empty() && r.link.empty() && r.subtitle.empty();
    const int lines = titleLines(r, row.w);
    // [M] s3 «Обновление ПО»: строка со значением и «ⓘ» выше обычной (38), но подпись и «ⓘ» стоят, как в обычной (36)
    const float midY = r.kind == Kind::Info && r.info && lines == 1 ? row.y + P(t.rowHeight) * 0.5f : row.cy();
    const float textTop = oneLine ? midY - P(8) * (float)lines : row.y + P(t.rowPadV);
    float textLeft = row.x + textLeftIn(r);
    (void)rowHover;
    (void)hoverPart;

    // Значок слева (строки-переходы, строки приложений); у строки-флажка значок — после флажка
    if (hasIcon(r) && r.kind != Kind::Check) {
        // Крупный значок (строка с подзаголовком) [M] s2, s6: виден 26 с центром в 25 от края группы, подпись — с 50
        const bool big = (!r.subtitle.empty() && r.iconSize <= 0) || r.iconSize >= 26;
        const float s = P(r.iconSize > 0 ? r.iconSize : big ? t.bigIconSize : t.rowIcon);
        const float cy = oneLine || r.iconSize >= 26 ? row.cy() : row.y + P(t.rowPadV) + (r.subtitle.empty() ? P(8) : P(16));
        const float ix = r.iconX > 0 ? r.iconX : big ? t.bigIconX : t.rowIconX;
        w_.drawIcon(d2d, r.icon, RectF{row.x + P(ix) - s / 2, cy - s / 2, s, s}, a);
    }

    switch (r.kind) {
    case Kind::Header: {
        // Шапка панели [M] s1/s3: значок 52 по центру, название 22 полужирным, описание 13 pt по центру
        const float is = P(t.headerIcon);
        const float cx = row.cx();
        w_.drawIcon(d2d, r.icon, RectF{cx - is / 2, row.y + P(t.headerIconTop), is, is});
        float y = row.y + P(t.headerIconTop) + is + P(t.headerTitleGap);
        Font tf = w_.font(t.headerTitleSize, (DWRITE_FONT_WEIGHT)(int)t.headerTitleWeight, TextAlign::Center);
        tf.tracking = P(t.headerTitleTracking);
        design().drawText(d2d, tf, r.title, D2D1::RectF(row.x, y, row.right(), y + P(t.headerTitleLine)), w_.brush(C.label));
        y += P(t.headerTitleLine + t.headerDescGap);
        const DescText dt = descText(r);
        if (auto lay = w_.wrapped(w_.font(t.headerDescSize), dt.text, row.w - P(t.headerDescInset * 2), P(t.headerDescLine))) {
            lay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            ComPtr<ID2D1SolidColorBrush> link;
            if (dt.linkLen && SUCCEEDED(d2d->CreateSolidColorBrush(toD2D(C.link), &link)))
                lay->SetDrawingEffect(link.Get(), DWRITE_TEXT_RANGE{dt.linkStart, dt.linkLen});
            d2d->DrawTextLayout(D2D1::Point2F(row.x + P(t.headerDescInset), y), lay.Get(), w_.brush(C.secondaryLabel));
        }
        return;
    }
    case Kind::Profile: {
        // Шапка по центру [M] s2 (учётная запись), s3 («Описание»)
        if (!r.wide) {
            const float as = P(t.profileAvatar);
            w_.drawIcon(d2d, r.icon, RectF{row.cx() - as / 2, row.y + P(t.profileAvatarTop), as, as});
            const float ny = row.y + P(t.profileNameY), sy = row.y + P(t.profileSubY);
            design().drawText(d2d, w_.font(t.profileNameSize, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center), r.title,
                              D2D1::RectF(row.x, ny - P(12), row.right(), ny + P(12)), w_.brush(C.label));
            design().drawText(d2d, w_.font(t.profileSubSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center), r.value,
                              D2D1::RectF(row.x, sy - P(11), row.right(), sy + P(11)), w_.brush(C.label));
        } else {
            // Монитор с обоями рабочего стола (у Mac — картинка устройства с его экраном)
            const float mw = P(t.deviceWidth), mh = P(t.deviceHeight) - P(9);
            const RectF bez{row.cx() - mw / 2, row.y + P(t.deviceTop), mw, mh};
            w_.fillRound(d2d, bez, P(4), Color{0.08f, 0.08f, 0.09f, 1});
            const RectF scr{bez.x + P(3), bez.y + P(3), bez.w - P(6), bez.h - P(6)};
            ID2D1Bitmap* bmp = r.icon.image.empty() ? nullptr : w_.imageFor(r.icon.image);
            if (!bmp && !r.icon.image.empty()) w_.requestImage(r.icon.image);
            if (bmp) {
                ComPtr<ID2D1RectangleGeometry> clip;
                w_.device()->d2dFactory->CreateRectangleGeometry(toD2D(scr), &clip);
                ComPtr<ID2D1Layer> layer;
                d2d->CreateLayer(&layer);
                d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), layer.Get());
                const D2D1_SIZE_F bs = bmp->GetSize();
                const float k = std::max(scr.w / std::max(1.0f, bs.width), scr.h / std::max(1.0f, bs.height));
                const D2D1_RECT_F dst = D2D1::RectF(scr.cx() - bs.width * k / 2, scr.cy() - bs.height * k / 2, scr.cx() + bs.width * k / 2,
                                                    scr.cy() + bs.height * k / 2);
                d2d->DrawBitmap(bmp, &dst, 1, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
                d2d->PopLayer();
            } else {
                d2d->FillRectangle(toD2D(scr), w_.brush(r.icon.tint));
            }
            // Ножка и подставка — серебристые
            d2d->FillRectangle(D2D1::RectF(row.cx() - P(7), bez.bottom(), row.cx() + P(7), bez.bottom() + P(6)), w_.brush(Color{0.66f, 0.67f, 0.69f, 1}));
            w_.fillRound(d2d, RectF{row.cx() - P(20), bez.bottom() + P(6), P(40), P(3)}, P(1.5f), Color{0.76f, 0.77f, 0.79f, 1});
            const float ty = row.y + P(t.deviceTitleY);
            design().drawText(d2d, w_.font(t.deviceTitleSize, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center), r.title,
                              D2D1::RectF(row.x, ty - P(16), row.right(), ty + P(16)), w_.brush(C.label), true);
        }
        return;
    }
    case Kind::HeaderRow: {
        // Строка-шапка Wi-Fi / Bluetooth [M] s2: значок 30, название, описание со ссылкой, переключатель справа
        const float is = P(t.headerRowIcon);
        w_.drawIcon(d2d, r.icon, RectF{row.x + P(t.headerRowIconX) - is / 2, row.y + P(t.rowPadV) + P(t.headerRowIconTop), is, is}, a);
        Row tr = r;
        RectF area{row.x + P(50), row.y, (r.set ? c.x - P(t.controlGap) : row.right() - P(t.rowInset)) - row.x - P(50), row.h};
        drawText(d2d, tr, area, row.y + P(t.rowPadV));
        if (r.set) {
            const double on = r.get && r.get() ? 1.0 : 0.0;
            const float k = (float)w_.animTo(r.id + "#sw", on, w_.config()->motion().prefs.switchKnob);
            const float kc = (float)w_.animTo(r.id + "#swc", on, w_.config()->motion().prefs.switchColor);
            drawSwitch(d2d, c, k, kc, pressPart == 0, r.enabled);
        }
        return;
    }
    default: break;
    }

    // Подпись, подзаголовок, описание
    float textRight = textRightIn(r, row);
    if (r.kind == Kind::Check) {
        // Флажок слева, за ним значок (если есть) и подпись [M] s5 «Строка меню» (кадр 870, по «чернилам»): флажок
        // 14…30 от края группы, значок 22 с 38.5, подпись с 67 — флажок отступает от края больше, чем текст строк
        const float cs = P(t.checkSize);
        const float bx = row.x + P(t.checkRowInset) + P((float)r.indent * 30);
        const RectF box{bx, textTop + P(8) - cs / 2, cs, cs};
        if (!r.checkHidden) {
            const float k = (float)w_.animTo(r.id + "#ck", r.get && r.get() ? 1.0 : 0.0, w_.config()->motion().prefs.check);
            drawCheck(d2d, box, k, pressPart == 0, r.enabled);
        }
        if (!r.value.empty()) {
            textRight = c.x - P(t.controlGap);
            drawButton(d2d, c, r.value, pressPart == 1, r.enabled);
        } else if (!r.options.empty()) {
            // Кнопка выбора справа; без флажка — бледная и не нажимается [M] s8 («Повтор экрана»)
            textRight = c.x - P(t.controlGap);
            const std::string cur = r.choice ? r.choice() : "";
            std::wstring value;
            for (const Option& o : r.options)
                if (o.key == cur) value = o.title;
            const bool on = r.enabled && (!r.get || r.get());
            drawPopupButton(d2d, c, value, Icon{}, pressPart == 103, on, on && (hoverPart == 103 || pressPart == 103 || w_.popupOpenFor(r.id)));
        }
        textLeft = box.right() + P(t.checkGap);
        if (!r.icon.empty()) {
            const float is = P(t.checkRowIcon);
            w_.drawIcon(d2d, r.icon, RectF{box.right() + P(t.checkIconGap), textTop + P(8) - is / 2, is, is}, a);
            textLeft = box.right() + P(t.checkIconGap) + is + P(t.checkTextGap);
        }
    }
    if (r.kind == Kind::Status && r.statusColor.a > 0) {
        // [M] s2: кружок 10 с центром в 7.5 от начала текста строки, подпись — с 19.5
        const float d = P(t.statusDotSize);
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(textLeft + P(t.statusDotX), textTop + P(8)), d / 2, d / 2), w_.brush(r.statusColor, a));
        Row tr = r;
        tr.statusColor = Color{0, 0, 0, 0};
        design().drawText(d2d, w_.font(t.textSize), r.title, D2D1::RectF(textLeft + P(t.statusTextX), textTop, textRight, textTop + P(16)),
                          w_.brush(C.secondaryLabel, a));
    } else if (r.kind == Kind::Text) {
        Row tr = r;
        // Текст со значком слева («Диктовка» [M] s8) — правее значка
        const DescText dt = descText(r);
        if (auto lay = w_.wrapped(w_.font(t.descSize), dt.text, row.right() - P(t.rowInset) - textLeft, P(t.descLine))) {
            ComPtr<ID2D1SolidColorBrush> link;
            if (dt.linkLen && SUCCEEDED(d2d->CreateSolidColorBrush(toD2D(C.link), &link)))
                lay->SetDrawingEffect(link.Get(), DWRITE_TEXT_RANGE{dt.linkStart, dt.linkLen});
            d2d->DrawTextLayout(D2D1::Point2F(textLeft, row.y + P(t.rowPadV)), lay.Get(), w_.brush(C.secondaryLabel, a));
        }
    } else if (r.kind != Kind::SliderPair && r.kind != Kind::Radio && r.kind != Kind::Progress && !(r.kind == Kind::Custom && r.draw) && !(r.kind == Kind::Segmented && r.wide) &&
               !(r.kind == Kind::List && (r.title.empty() || r.wide))) {
        drawText(d2d, r, RectF{textLeft, row.y, textRight - textLeft, row.h}, textTop);
    }

    switch (r.kind) {
    case Kind::Switch: {
        const double on = r.get && r.get() ? 1.0 : 0.0;
        const float k = (float)w_.animTo(r.id + "#sw", on, w_.config()->motion().prefs.switchKnob);
        const float kc = (float)w_.animTo(r.id + "#swc", on, w_.config()->motion().prefs.switchColor);
        drawSwitch(d2d, c, k, kc, pressPart == 0, r.enabled);
        // [M] s8 «Экран блокировки»: кнопка справа от переключателя («Задать…»), при выключенном — бледная
        if (!r.value.empty()) {
            const float bw = buttonWidth(r.value);
            drawButton(d2d, RectF{c.right() + P(t.controlGap), c.cy() - P(t.buttonHeight) / 2, bw, P(t.buttonHeight)}, r.value, pressPart == 1,
                       r.enabled && on > 0.5);
        }
        // [M] s8 «Объекты входа»: кнопка-символ слева от переключателя (лупа — «Показать в Проводнике»), в accessoryGap
        if (!r.accessory.empty()) {
            const float s = P(t.accessorySize);
            design().drawSymbol(d2d, r.accessory, D2D1::Point2F(c.x - P(t.accessoryGap) - s / 2, c.cy()), s,
                                w_.brush(pressPart == 101 ? C.label : C.secondaryLabel, a));
        }
        break;
    }
    case Kind::Popup: {
        const std::string cur = r.choice ? r.choice() : "";
        std::wstring value;
        Icon icon;
        for (const Option& o : r.options)
            if (o.key == cur) {
                value = o.title;
                if (o.color.a > 0) icon = Icon::dot(o.color);
            }
        drawPopupButton(d2d, c, value, icon, pressPart == 0, r.enabled, hoverPart == 0 || pressPart == 0 || w_.popupOpenFor(r.id));
        if (!r.accessory.empty()) {
            const float s = P(t.accessorySize);
            design().drawSymbol(d2d, r.accessory, D2D1::Point2F(row.right() - P(t.accessoryRight) - s / 2, c.cy()), s,
                                w_.brush(pressPart == 101 ? C.label : C.secondaryLabel, a));
        }
        break;
    }
    case Kind::Button:
        if (!r.note.empty())
            design().drawText(d2d, w_.font(t.textSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing), r.note,
                              D2D1::RectF(row.cx() - P(80), c.cy() - P(8), c.x - P(t.valueGap), c.cy() + P(8)), w_.brush(C.secondaryLabel, a), true);
        drawButton(d2d, c, r.value, pressPart == 0, r.enabled);
        break;
    case Kind::Status:
        if (!r.value.empty()) drawButton(d2d, c, r.value, pressPart == 0, r.enabled);
        break;
    case Kind::Info: {
        // [M] s8 «Хранилище»: пока считается — индикатор ожидания слева от «Вычисление…»; без текста — индикатор на месте значения
        const float valueRight = row.right() - P(t.rowInset) - (r.info ? P(t.infoSize + t.infoGap) : 0);
        if (r.spinner && r.value.empty()) {
            drawSpinner(d2d, row.right() - P(t.rowInset) - P(t.spinnerSize) / 2, row.y + (oneLine ? row.h / 2 : P(t.rowPadV + 8)), P(t.spinnerSize));
        } else {
            const Font vf = w_.font(t.textSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing);
            design().drawText(d2d, vf, r.value, D2D1::RectF(row.cx() - P(40), textTop, valueRight, textTop + P(16)), w_.brush(C.secondaryLabel, a));
            if (r.spinner)
                drawSpinner(d2d, valueRight - design().measure(vf, r.value) - P(t.valueGap) - P(t.spinnerSize) / 2, textTop + P(8), P(t.spinnerSize));
        }
        if (r.info) {
            const float s = P(t.infoSize), cx = row.right() - P(t.rowInset) - s / 2, cy = textTop + P(8);
            design().drawSymbol(d2d, "info.circle", D2D1::Point2F(cx, cy), s, w_.brush(C.secondaryLabel, hoverPart == 101 ? 1.0f : 0.8f));
        }
        break;
    }
    case Kind::Nav: {
        const float chevX = row.right() - P(t.chevronRight);
        const float cy = oneLine ? row.cy() : row.y + P(t.rowPadV) + (r.subtitle.empty() ? P(8) : P(16));
        if (r.chevron) drawChevron(d2d, chevX, cy, C.chevron);
        // Кнопка справа «ⓘ» / «⋯» (у строки без «›»), перед ней — значки (замок, сила сигнала Wi-Fi)
        float tx = row.right() - P(t.rowInset);
        if (r.info && !r.chevron) {
            const float s = P(t.infoSize);
            design().drawSymbol(d2d, r.infoSymbol.empty() ? "info.circle" : r.infoSymbol, D2D1::Point2F(tx - s / 2, cy), s,
                                w_.brush(C.secondaryLabel, hoverPart == 101 ? 1.0f : 0.8f));
            tx -= s + P(t.trailingGap);
        } else if (r.chevron) {
            tx = chevX - P(14);
        }
        for (int k = (int)r.trailing.size() - 1; k >= 0; --k) {
            const std::string& sym = r.trailing[k];
            const float s = P(t.trailingSize);
            const D2D1_POINT_2F at = D2D1::Point2F(tx - s / 2, cy);
            if (sym.rfind("tahoe.wifi", 0) == 0) {
                // Веер Wi-Fi: точка и две дуги; заполнено по силе сигнала (1…3), остальное — бледно
                const int level = std::clamp(sym.back() - '0', 1, 3);
                const float bx = at.x, by = at.y + s * 0.34f;
                ComPtr<ID2D1StrokeStyle> st;
                w_.device()->d2dFactory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), nullptr, 0, &st);
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by - s * 0.02f), s * 0.1f, s * 0.1f), w_.brush(C.secondaryLabel, a));
                for (int arc = 1; arc <= 2; ++arc) {
                    const float rr = s * (arc == 1 ? 0.36f : 0.62f);
                    ComPtr<ID2D1PathGeometry> geo;
                    w_.device()->d2dFactory->CreatePathGeometry(&geo);
                    ComPtr<ID2D1GeometrySink> sink;
                    if (!geo || FAILED(geo->Open(&sink))) continue;
                    const float a0 = (float)(-kPi * 0.75), a1 = (float)(-kPi * 0.25);
                    sink->BeginFigure(D2D1::Point2F(bx + std::cos(a0) * rr, by + std::sin(a0) * rr), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(bx + std::cos(a1) * rr, by + std::sin(a1) * rr), D2D1::SizeF(rr, rr), 0,
                                                  D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                    sink->Close();
                    d2d->DrawGeometry(geo.Get(), w_.brush(arc < level ? C.secondaryLabel : C.tertiaryLabel, a), s * 0.15f, st.Get());
                }
            } else {
                design().drawSymbol(d2d, sym, at, s * 0.8f, w_.brush(C.secondaryLabel, a));
            }
            tx -= s + P(t.trailingGap) * 0.6f;
        }
        if (r.spinner) drawSpinner(d2d, chevX - P(14) - P(t.spinnerSize) / 2, cy, P(t.spinnerSize));
        else if (!r.value.empty())
            design().drawText(d2d, w_.font(t.textSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing), r.value,
                              D2D1::RectF(row.cx() - P(60), cy - P(8), chevX - P(13), cy + P(8)), w_.brush(C.secondaryLabel, a));
        break;
    }
    case Kind::Slider: {
        const RectF tr = sliderTrack(r, row, false);
        const double v = r.number ? r.number() : r.min;
        float k = (float)std::clamp((v - r.min) / std::max(1e-9, r.max - r.min), 0.0, 1.0);
        w_.sliderDragK(r.id, false, k); // перетаскиваемая ручка — под курсором, а не по записанному значению
        const float g = (float)w_.animTo(r.id + "#kg", pressPart == 0 ? 1.0 : 0.0, w_.config()->motion().slider.knobGlass);
        drawSlider(d2d, tr, k, r.ticks, g, r.enabled, r.fill);
        if (!r.minIcon.empty())
            design().drawSymbol(d2d, r.minIcon, D2D1::Point2F(tr.x - P(t.sliderIconGap) - P(t.sliderIcon) / 2, tr.cy()), P(t.sliderIcon) * 0.85f,
                                w_.brush(C.secondaryLabel, a));
        if (!r.maxIcon.empty())
            design().drawSymbol(d2d, r.maxIcon, D2D1::Point2F(tr.right() + P(t.sliderIconGap) + P(t.sliderIcon) / 2, tr.cy()), P(t.sliderIcon),
                                w_.brush(C.secondaryLabel, a));
        if (!r.checkTitle.empty()) {
            // [M] s6: «☐ Выключить звук» — под ползунком, правым краем к краю строки
            const RectF cr = checkUnderSlider(r, row);
            const float cs = P(t.checkSize);
            const RectF box{cr.x, cr.cy() - cs / 2, cs, cs};
            const float ck = (float)w_.animTo(r.id + "#sck", r.checkGet && r.checkGet() ? 1.0 : 0.0, w_.config()->motion().prefs.check);
            drawCheck(d2d, box, ck, pressPart == 102, r.enabled);
            design().drawText(d2d, w_.font(t.textSize), r.checkTitle, D2D1::RectF(box.right() + P(t.checkGap), cr.y, cr.right() + P(4), cr.bottom()),
                              w_.brush(C.label, a));
        }
        if (!r.minLabel.empty() || !r.maxLabel.empty()) {
            const Font lf = w_.font(t.sliderLabelSize);
            const float ly = tr.bottom() + P(t.sliderLabelGap);
            design().drawText(d2d, lf, r.minLabel, D2D1::RectF(tr.x, ly, tr.cx(), ly + P(13)), w_.brush(C.secondaryLabel, a));
            design().drawText(d2d, w_.font(t.sliderLabelSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing), r.maxLabel,
                              D2D1::RectF(tr.cx(), ly, tr.right(), ly + P(13)), w_.brush(C.secondaryLabel, a));
        }
        break;
    }
    case Kind::SliderPair: {
        for (int s = 0; s < 2; ++s) {
            const RectF tr = sliderTrack(r, row, s == 1);
            const std::wstring& title = s == 0 ? r.title : r.title2;
            design().drawText(d2d, w_.font(t.textSize), title, D2D1::RectF(tr.x, row.y + P(t.rowPadV) - P(1), tr.right(), row.y + P(t.rowPadV) + P(15)),
                              w_.brush(C.label, a));
            const double v = s == 0 ? (r.number ? r.number() : r.min) : (r.number2 ? r.number2() : r.min2);
            const double mn = s == 0 ? r.min : r.min2, mx = s == 0 ? r.max : r.max2;
            float k = (float)std::clamp((v - mn) / std::max(1e-9, mx - mn), 0.0, 1.0);
            w_.sliderDragK(r.id, s == 1, k);
            const float g = (float)w_.animTo(r.id + (s == 0 ? "#kg" : "#kg2"), pressPart == (s == 0 ? 0 : 2) ? 1.0 : 0.0,
                                             w_.config()->motion().slider.knobGlass);
            drawSlider(d2d, tr, k, s == 0 ? r.ticks : r.ticks2, g, r.enabled);
            const Font lf = w_.font(t.sliderLabelSize);
            const float ly = tr.bottom() + P(t.sliderLabelGap);
            design().drawText(d2d, lf, s == 0 ? r.minLabel : r.minLabel2, D2D1::RectF(tr.x, ly, tr.cx(), ly + P(13)), w_.brush(C.secondaryLabel, a));
            design().drawText(d2d, w_.font(t.sliderLabelSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing), s == 0 ? r.maxLabel : r.maxLabel2,
                              D2D1::RectF(tr.cx(), ly, tr.right(), ly + P(13)), w_.brush(C.secondaryLabel, a));
        }
        break;
    }
    case Kind::Segmented: {
        const std::string cur = r.choice ? r.choice() : "";
        w_.fillRound(d2d, c, P(t.segmentRadius), withA(C.segmentFill, a));
        const float sw = c.w / std::max<size_t>(1, r.options.size());
        for (size_t i = 0; i < r.options.size(); ++i) {
            const RectF s{c.x + sw * (float)i, c.y, sw, c.h};
            const bool sel = r.options[i].key == cur;
            if (sel) w_.fillRound(d2d, RectF{s.x + P(t.segmentInset) * 0, s.y, s.w, s.h}, P(t.segmentRadius), withA(w_.accent(C.segmentSelected), a));
            design().drawText(d2d, w_.font(t.textSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center), r.options[i].title, toD2D(s),
                              w_.brush(sel ? C.segmentSelectedText : C.label, a));
        }
        break;
    }
    case Kind::Checks: {
        // [M] s5: «☑ На Рабочем столе  ☐ В Постановщике» — справа
        float x = row.right() - P(t.rowInset);
        for (int i = (int)r.options.size() - 1; i >= 0; --i) {
            const float tw = design().measure(w_.font(t.textSize), r.options[i].title);
            const float cs = P(t.checkSize);
            const float bx = x - tw - P(t.checkGap) - cs;
            const bool on = i < (int)r.checksGet.size() && r.checksGet[i] && r.checksGet[i]();
            const float k = (float)w_.animTo(r.id + "#c" + std::to_string(i), on ? 1.0 : 0.0, w_.config()->motion().prefs.check);
            drawCheck(d2d, RectF{bx, row.cy() - cs / 2, cs, cs}, k, pressPart == i + 1, r.enabled && r.options[i].enabled);
            design().drawText(d2d, w_.font(t.textSize), r.options[i].title, D2D1::RectF(bx + cs + P(t.checkGap), row.y, x + P(2), row.bottom()),
                              w_.brush(C.label, r.options[i].enabled ? a : 0.45f));
            x = bx - P(22);
        }
        break;
    }
    case Kind::Radio: {
        if (r.inlineOptions) {
            const std::string cur = r.choice ? r.choice() : "";
            const float cs = P(t.radioSize), cy = row.cy();
            design().drawText(d2d, w_.font(t.textSize), r.title, D2D1::RectF(row.x + P(t.rowInset), cy - P(8), row.cx(), cy + P(8)), w_.brush(C.label, a));
            float x = row.right() - P(t.rowInset);
            for (size_t i = r.options.size(); i-- > 0;) {
                const float tw = design().measure(w_.font(t.textSize), r.options[i].title);
                x -= tw;
                design().drawText(d2d, w_.font(t.textSize), r.options[i].title, D2D1::RectF(x, cy - P(8), x + tw + P(2), cy + P(8)),
                                  w_.brush(C.label, r.options[i].enabled ? a : 0.45f));
                x -= P(t.checkGap) + cs;
                const float k = (float)w_.animTo(r.id + "#r" + r.options[i].key, r.options[i].key == cur ? 1.0 : 0.0, w_.config()->motion().prefs.check);
                drawRadio(d2d, RectF{x, cy - cs / 2, cs, cs}, k, pressPart == (int)i + 1, r.enabled && r.options[i].enabled);
                x -= P(t.radioInlineGap);
            }
            break;
        }
        float y = row.y + P(t.rowPadV);
        if (!r.title.empty()) {
            design().drawText(d2d, w_.font(t.textSize), r.title, D2D1::RectF(row.x + P(t.rowInset), y, row.right(), y + P(16)), w_.brush(C.label, a));
            y += P(16) + P(6);
        }
        const std::string cur = r.choice ? r.choice() : "";
        for (size_t i = 0; i < r.options.size(); ++i) {
            const float cs = P(t.radioSize);
            const RectF box{row.x + P(t.rowInset), y + (P(t.radioRowHeight) - cs) / 2, cs, cs};
            const float k = (float)w_.animTo(r.id + "#r" + r.options[i].key, r.options[i].key == cur ? 1.0 : 0.0, w_.config()->motion().prefs.check);
            drawRadio(d2d, box, k, pressPart == (int)i + 1, r.enabled && r.options[i].enabled);
            design().drawText(d2d, w_.font(t.textSize), r.options[i].title, D2D1::RectF(box.right() + P(t.checkGap), y, row.right(), y + P(t.radioRowHeight)),
                              w_.brush(C.label, r.options[i].enabled ? a : 0.45f));
            y += P(t.radioRowHeight);
        }
        break;
    }
    case Kind::Tiles: {
        // Плитки с картинкой и подписью справа [M] s4 «Оформление»: выбранная — синяя рамка и полужирная подпись
        const std::string cur = r.choice ? r.choice() : "";
        if (r.wide) {
            // Плитки под подписью [M] s8 «Оформление значков и виджетов»: значок по центру колонки, у выбранной — кольцо
            // цвета акцента и полужирная подпись
            const float is = P(t.iconTileSize);
            const auto cols = iconTileColumns(r, row);
            for (size_t i = 0; i < r.options.size() && i < cols.size(); ++i) {
                const Option& o = r.options[i];
                const bool sel = o.key == cur, on = r.enabled && o.enabled;
                const RectF icon{cols[i].first + cols[i].second * 0.5f - is * 0.5f, row.y + P(t.iconTileTop), is, is};
                if (r.draw) {
                    DrawCtx ctx{d2d, &w_, icon, w_.scale(), hoverPart == (int)i + 1, (int)i == pressPart - 1, on};
                    ctx.index = (int)i;
                    ctx.selected = sel;
                    r.draw(ctx);
                }
                if (sel) {
                    const float e = P(t.iconTileRingWidth), g = P(t.iconTileRing) - e * 0.5f, rr = P(t.iconTileRingRadius) - e * 0.5f;
                    const RectF ring{icon.x - g, icon.y - g, icon.w + g * 2, icon.h + g * 2};
                    d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(ring), rr, rr), w_.brush(C.checkOn, a), e);
                }
                design().drawText(d2d, w_.font(t.tileLabelSize, sel ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center),
                                  o.title,
                                  D2D1::RectF(cols[i].first - P(4), icon.bottom() + P(t.iconTileLabelGap), cols[i].first + cols[i].second + P(4),
                                              icon.bottom() + P(t.iconTileLabelGap) + P(14)),
                                  w_.brush(sel ? C.label : C.secondaryLabel, on ? a : a * 0.5f));
            }
            break;
        }
        const float tw = P(t.tileWidth), th = P(t.tileHeight);
        float x = row.right() - P(t.tileRight) - tw * (float)r.options.size() - P(t.tileGap) * (float)(r.options.size() - 1);
        for (size_t i = 0; i < r.options.size(); ++i) {
            const Option& o = r.options[i];
            const RectF tile{x, row.y + P(t.tileTop), tw, th};
            const bool sel = o.key == cur;
            if (r.draw) {
                // Своя картинка плитки (Оформление: окна на обоях)
                DrawCtx ctx{d2d, &w_, tile, w_.scale(), hoverPart == (int)i + 1, (int)i == pressPart - 1, r.enabled};
                ctx.index = (int)i;
                ctx.selected = sel;
                r.draw(ctx);
            } else if (o.icon.type != Icon::Type::None) {
                w_.drawIcon(d2d, o.icon, tile, a);
            } else {
                w_.fillRound(d2d, tile, P(t.tileRadius), o.color.a > 0 ? o.color : C.segmentFill);
            }
            if (sel) {
                const float e = P(t.tileRingWidth), g = P(t.tileRingGap) + e * 0.5f;
                const RectF ring{tile.x - g, tile.y - g, tile.w + g * 2, tile.h + g * 2};
                d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(ring), P(t.tileRadius) + g, P(t.tileRadius) + g), w_.brush(C.checkOn, a), e);
            }
            design().drawText(d2d, w_.font(t.tileLabelSize, sel ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center),
                              o.title, D2D1::RectF(tile.x - P(12), tile.bottom() + P(3), tile.right() + P(12), tile.bottom() + P(17)),
                              w_.brush(sel ? C.label : C.secondaryLabel, a));
            x += tw + P(t.tileGap);
        }
        break;
    }
    case Kind::Swatches: {
        // Цвета акцента [M] s4: кружки 20 через 36, у выбранного — кольцо и подпись под ним
        const std::string cur = r.choice ? r.choice() : "";
        const float d = P(t.swatchSize), pitch = d + P(t.swatchGap);
        float x = row.right() - P(t.rowInset) - d * (float)r.options.size() - P(t.swatchGap) * (float)(r.options.size() - 1);
        const float cy = row.y + P(t.rowPadV) + d / 2;
        for (size_t i = 0; i < r.options.size(); ++i) {
            const Option& o = r.options[i];
            const float cx = x + d / 2;
            if (o.key == "multicolor") {
                // «Многоцветный» [M] s5 — плавная радуга по кругу (конический градиент): узкие секторы с цветом между
                // опорными, чтобы не было ступенек
                const Color rainbow[7] = {{1, 0.23f, 0.19f, 1}, {1, 0.6f, 0, 1}, {1, 0.8f, 0, 1}, {0.2f, 0.78f, 0.35f, 1},
                                          {0, 0.48f, 1, 1},     {0.69f, 0.32f, 0.87f, 1}, {1, 0.23f, 0.19f, 1}};
                constexpr int kSlices = 72;
                for (int s = 0; s < kSlices; ++s) {
                    ComPtr<ID2D1PathGeometry> geo;
                    w_.device()->d2dFactory->CreatePathGeometry(&geo);
                    ComPtr<ID2D1GeometrySink> sink;
                    if (!geo || FAILED(geo->Open(&sink))) continue;
                    // Срез чуть шире своего угла — без щелей между соседями
                    const float a0 = (float)(2 * kPi * s / kSlices - kPi / 2 - 0.01), a1 = (float)(2 * kPi * (s + 1) / kSlices - kPi / 2 + 0.01);
                    const float u = (float)(s + 0.5f) / kSlices * 6.0f;
                    const int k = std::min(5, (int)u);
                    const Color sliceC = mixC(rainbow[k], rainbow[k + 1], u - (float)k);
                    sink->BeginFigure(D2D1::Point2F(cx, cy), D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLine(D2D1::Point2F(cx + std::cos(a0) * d / 2, cy + std::sin(a0) * d / 2));
                    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + std::cos(a1) * d / 2, cy + std::sin(a1) * d / 2), D2D1::SizeF(d / 2, d / 2), 0,
                                                  D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    d2d->FillGeometry(geo.Get(), w_.brush(sliceC, a));
                }
            } else {
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2, d / 2), w_.brush(o.color, a));
            }
            // Кромка 1 px темнее заливки [M] s5 (синий 16/110/248 → 61/100/168 по краю)
            {
                const float rw = std::max(1.0f, P(0.75f));
                const Color rim = o.key == "multicolor" ? Color{0, 0, 0, t.swatchRim} : mixC(o.color, Color{0, 0, 0, 1}, t.swatchRim);
                d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2 - rw / 2, d / 2 - rw / 2), w_.brush(rim, a), rw);
            }
            if (o.key == cur) {
                const float rr = d / 2 + P(t.swatchRing);
                d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rr, rr), w_.brush(o.key == "multicolor" ? C.checkOn : o.color, a),
                                 P(t.swatchRingWidth));
                const float ly = cy + d / 2 + P(t.swatchLabelGap);
                design().drawText(d2d, w_.font(t.tileLabelSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center), o.title,
                                  D2D1::RectF(cx - P(60), ly, cx + P(60), ly + P(14)), w_.brush(C.secondaryLabel, a));
            }
            x += pitch - P(t.swatchGap) + P(t.swatchGap);
        }
        break;
    }
    case Kind::List: {
        // Таблица с выбором [M] s4 (разрешения), s6 (устройства звука): строки 24, выбранная — серая плашка
        const std::string cur = r.choice ? r.choice() : "";
        const bool header = !r.title.empty() && r.wide;
        const bool buttons = r.wide && (r.add || r.remove);
        const bool table = header || buttons; // во всю ширину группы, строки без скругления
        float y = table ? row.y : row.y + P(t.listPadTop);
        const float col2 = row.x + row.w * (r.split > 0 ? r.split : 0.64f);
        if (buttons) {
            // [M] s8 «Объекты входа», «Язык и регион»: шапка (если есть) и полоса кнопок светлее группы, тело — цвета группы,
            // строки «зеброй»; линии под шапкой и над кнопками; «+» и «−» (без выбранной строки — бледный), между ними черта
            const float fy = row.bottom() - P(t.listFooterHeight);
            const float hair = std::max(1.0f, std::round(P(1)));
            if (header) {
                d2d->FillRectangle(D2D1::RectF(row.x, row.y, row.right(), row.y + P(t.listHeaderHeight)), w_.brush(C.listBackground, a));
                d2d->FillRectangle(D2D1::RectF(row.x, row.y + P(t.listHeaderHeight) - hair, row.right(), row.y + P(t.listHeaderHeight)), w_.brush(C.listLine, a));
            }
            d2d->FillRectangle(D2D1::RectF(row.x, fy, row.right(), row.bottom()), w_.brush(C.listBackground, a));
            d2d->FillRectangle(D2D1::RectF(row.x, fy - hair, row.right(), fy), w_.brush(C.listLine, a));
            // Без шапки (под заголовком внутри группы) — верхняя граница во всю ширину, в промежутке между строками
            if (!header) d2d->FillRectangle(D2D1::RectF(row.x, row.y - hair, row.right(), row.y), w_.brush(C.listLine, a));
            const float cy = fy + P(t.listFooterHeight) / 2, g = P(t.listFooterGlyph) / 2, sw = std::max(1.0f, std::round(P(1)));
            const float px = row.x + P(t.listFooterPlusX), mx = row.x + P(t.listFooterMinusX);
            ID2D1SolidColorBrush* plus = w_.brush(r.add ? C.listButton : C.listButtonOff, a);
            ID2D1SolidColorBrush* minus = w_.brush(r.remove && !cur.empty() ? C.listButton : C.listButtonOff, a);
            if (pressPart == 1001) plus = w_.brush(C.label, a);
            if (pressPart == 1002 && !cur.empty()) minus = w_.brush(C.label, a);
            d2d->FillRectangle(D2D1::RectF(px - g, cy - sw / 2, px + g, cy + sw / 2), plus);
            d2d->FillRectangle(D2D1::RectF(px - sw / 2, cy - g, px + sw / 2, cy + g), plus);
            d2d->FillRectangle(D2D1::RectF(mx - g, cy - sw / 2, mx + g, cy + sw / 2), minus);
            const float dx = row.x + P(t.listFooterDividerX), dh = P(t.listFooterDividerHeight) / 2;
            d2d->FillRectangle(D2D1::RectF(dx, cy - dh, dx + sw, cy + dh), w_.brush(C.listDivider, a));
            if (header) {
                design().drawText(d2d, w_.font(t.descSize), r.title, D2D1::RectF(row.x + P(t.listHeaderInset), y, col2, y + P(t.listHeaderHeight)), w_.brush(C.listHeader));
                design().drawText(d2d, w_.font(t.descSize), r.title2, D2D1::RectF(col2, y, row.right(), y + P(t.listHeaderHeight)), w_.brush(C.listHeader));
                y += P(t.listHeaderHeight);
            }
            for (size_t i = 1; i < r.options.size(); i += 2) // «зебра» [M] s8: вторая строка светлее
                d2d->FillRectangle(D2D1::RectF(row.x, y + P(t.listRowHeight) * (float)i, row.right(), y + P(t.listRowHeight) * (float)(i + 1)),
                                   w_.brush(C.listBackground, a));
        } else if (header) {
            d2d->FillRectangle(toD2D(row), w_.brush(C.listBackground, a));
            design().drawText(d2d, w_.font(t.descSize), r.title, D2D1::RectF(row.x + P(t.listHeaderInset), y, col2, y + P(t.listHeaderHeight)), w_.brush(C.listHeader));
            design().drawText(d2d, w_.font(t.descSize), r.title2, D2D1::RectF(col2, y, row.right(), y + P(t.listHeaderHeight)), w_.brush(C.listHeader));
            y += P(t.listHeaderHeight);
        }
        for (size_t i = 0; i < r.options.size(); ++i) {
            const Option& o = r.options[i];
            const RectF lr{row.x + P(t.rowInset) * (table ? 0.0f : 1.0f), y, row.w - P(t.rowInset) * (table ? 0.0f : 2.0f), P(t.listRowHeight)};
            if (o.key == cur) w_.fillRound(d2d, lr, table ? 0 : P(t.listRadius), C.listSelection);
            else if (pressPart == (int)i + 1) w_.fillRound(d2d, lr, table ? 0 : P(t.listRadius), withA(C.listSelection, 0.5f));
            design().drawText(d2d, w_.font(t.textSize), o.title, D2D1::RectF(lr.x + P(t.rowInset), y, table ? col2 - P(8) : lr.right(), y + P(t.listRowHeight)),
                              w_.brush(C.label, o.enabled ? a : 0.45f));
            if (!o.detail.empty())
                design().drawText(d2d, w_.font(t.textSize), o.detail, D2D1::RectF(table ? col2 : lr.cx(), y, lr.right() - P(t.rowInset), y + P(t.listRowHeight)),
                                  w_.brush(header ? C.label : C.secondaryLabel, a));
            y += P(t.listRowHeight);
        }
        break;
    }
    case Kind::Stepper: {
        const double v = r.number ? r.number() : 0;
        design().drawText(d2d, w_.font(t.textSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing), r.format ? r.format(v) : std::to_wstring((int)v),
                          D2D1::RectF(c.x - P(120), c.y, c.x - P(8), c.bottom()), w_.brush(C.label, a));
        w_.fillRound(d2d, c, P(6), withA(C.button, a));
        design().drawSymbol(d2d, "chevron.up", D2D1::Point2F(c.cx(), c.y + c.h * 0.28f), P(8), w_.brush(C.label, a), DWRITE_FONT_WEIGHT_SEMI_BOLD);
        design().drawSymbol(d2d, "chevron.down", D2D1::Point2F(c.cx(), c.y + c.h * 0.72f), P(8), w_.brush(C.label, a), DWRITE_FONT_WEIGHT_SEMI_BOLD);
        break;
    }
    case Kind::Field: {
        const bool focused = w_.focusedRow(r.id);
        const bool ring = focused && w_.active_; // кольцо фокуса — только у активного окна, как у Mac
        w_.fillRound(d2d, c, P(t.fieldRadius), C.fieldFill);
        d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(c), P(t.fieldRadius), P(t.fieldRadius)),
                                  w_.brush(ring ? C.focusRing : C.fieldBorder), ring ? P(2.5f) : P(1));
        const RectF tb = fieldTextBox(c);
        const Font f = w_.font(t.textSize);
        const bool hidden = r.secure && !(r.reveal && r.reveal()); // пароль — точками, пока не просили показать
        if (focused) w_.fieldEdit_.setSecure(hidden);
        std::wstring text = focused ? w_.fieldEdit_.text() : r.text ? r.text() : L"";
        // Набранное — как есть, подсказка — на языке интерфейса
        if (text.empty()) design().drawText(d2d, f, r.placeholder, toD2D(tb), w_.brush(C.tertiaryLabel, a));
        if (focused) {
            // В фокусе — правка (ui/TextEdit.h): курсор где угодно, выделение, длинный текст прокручивается за курсором
            const Palette& pal = w_.env_.cfg->palette();
            TextEdit::Style st;
            st.text = toD2D(withA(C.label, a));
            st.selection = toD2D(withA(w_.active_ ? pal.textSelection : pal.textSelectionInactive, a));
            Color caret = C.focusRing;
            caret.a = std::min(1.0f, caret.a * 2);
            st.caret = toD2D(withA(caret, a));
            st.caretWidth = std::max(1.0f, P(1.5f));
            st.caretTop = tb.cy() - P(15) / 2;
            st.caretBottom = tb.cy() + P(15) / 2;
            st.emptyCaretDx = st.caretWidth * 0.5f;
            st.endPad = P(2);
            st.focused = true;
            st.caretOn = w_.active_ && w_.blink_.on();
            w_.fieldEdit_.draw(d2d, w_.brush(C.label), f, tb, st);
        } else if (!text.empty()) {
            if (hidden) text.assign(text.size(), L'•');
            design().drawTextRaw(d2d, f, text, toD2D(tb), w_.brush(C.label, a));
        }
        break;
    }
    case Kind::Progress: {
        // Полоса хранилища [M] s3: заголовок, справа «Используется: …», полоса 20 из сегментов, ниже — легенда
        const float ty = row.y + P(t.progressTitleY);
        design().drawText(d2d, w_.font(t.textSize), r.title, D2D1::RectF(row.x + P(t.rowInset), ty - P(8), row.cx(), ty + P(8)), w_.brush(C.label, a));
        design().drawText(d2d, w_.font(t.textSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing), r.value,
                          D2D1::RectF(row.cx() - P(80), ty - P(8), row.right() - P(t.rowInset), ty + P(8)), w_.brush(C.secondaryLabel, a));
        const RectF bar{row.x + P(t.rowInset), row.y + P(t.progressBarY), row.w - P(t.rowInset) * 2, P(t.progressBarHeight)};
        ComPtr<ID2D1RoundedRectangleGeometry> clip;
        w_.device()->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(bar), P(t.progressRadius), P(t.progressRadius)), &clip);
        ComPtr<ID2D1Layer> layer;
        d2d->CreateLayer(&layer);
        d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), layer.Get());
        d2d->FillRectangle(toD2D(bar), w_.brush(C.progressFree));
        float x = bar.x;
        for (const auto& [frac, col] : r.segments) {
            const float wseg = bar.w * (float)std::clamp(frac, 0.0, 1.0);
            d2d->FillRectangle(D2D1::RectF(x, bar.y, x + wseg, bar.bottom()), w_.brush(col, a));
            x += wseg;
            if (wseg > P(1)) d2d->FillRectangle(D2D1::RectF(x - P(1), bar.y, x, bar.bottom()), w_.brush(C.windowBackground, 0.8f));
        }
        d2d->PopLayer();
        // Свободное место — подписью внутри светлой части, если влезает
        if (!r.title2.empty() && design().measure(w_.font(t.descSize), r.title2) + P(12) < bar.right() - x)
            design().drawText(d2d, w_.font(t.descSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center), r.title2, D2D1::RectF(x, bar.y, bar.right(), bar.bottom()),
                              w_.brush(C.label, a));
        // Легенда
        float lx = bar.x;
        const float ly = row.y + P(t.progressLegendY) - P(7);
        for (const Option& o : r.options) {
            const float d = P(t.dotSize);
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(lx + d / 2, ly + P(7)), d / 2, d / 2), w_.brush(o.color, a));
            const float tw = design().measure(w_.font(t.descSize), o.title);
            design().drawText(d2d, w_.font(t.descSize), o.title, D2D1::RectF(lx + d + P(4), ly, lx + d + P(4) + tw + P(4), ly + P(14)), w_.brush(C.secondaryLabel, a));
            lx += d + P(4) + tw + P(14);
        }
        break;
    }
    case Kind::Buttons: {
        // Кнопки в ряд справа [M] s4 («Заставка…», «Внешний вид часов…»): капсулы 24 через 8
        float x = row.right();
        for (int i = (int)r.options.size() - 1; i >= 0; --i) {
            const float bw = buttonWidth(r.options[i].title);
            drawButton(d2d, RectF{x - bw, row.y, bw, P(t.buttonHeight)}, r.options[i].title, pressPart == i + 1, r.enabled && r.options[i].enabled);
            x -= bw + P(t.buttonsGap);
        }
        break;
    }
    case Kind::Custom:
        if (r.draw) {
            DrawCtx ctx{d2d, &w_, row, w_.scale(), hoverPart >= 0, pressPart >= 0, r.enabled};
            r.draw(ctx);
        }
        break;
    default: break;
    }
}

// ───────────────────────────── попадания ─────────────────────────────

int RowPainter::hit(const Row& r, RectF row, float x, float y) {
    const auto& t = w_.T();
    auto P = [&](float v) { return w_.pt(v); };
    if (!row.contains(x, y)) return -1;
    const RectF c = control(r, row);
    auto grow = [&](RectF q, float e) { return RectF{q.x - e, q.y - e, q.w + e * 2, q.h + e * 2}; };
    // Ссылка «Подробнее…» в описании
    if (!r.link.empty() && r.linkAction) {
        const bool header = r.kind == Kind::Header;
        const DescText dt = descText(r);
        float ax = row.x + P(t.rowInset), ay = row.y + P(t.rowPadV) + P(16) + P(t.descGap), aw = row.w - P(t.rowInset) * 2;
        if (header) {
            ax = row.x + P(t.headerDescInset);
            aw = row.w - P(t.headerDescInset * 2);
            ay = row.y + P(t.headerIconTop + t.headerIcon + t.headerTitleGap + t.headerTitleLine + t.headerDescGap);
        } else if (r.kind == Kind::HeaderRow) {
            ax = row.x + P(50);
            aw = (r.set ? c.x - P(t.controlGap) : row.right() - P(t.rowInset)) - ax;
        } else if (r.kind == Kind::Text) {
            ay = row.y + P(t.rowPadV);
            if (hasIcon(r)) {
                ax = row.x + P(t.rowTextX);
                aw = row.right() - P(t.rowInset) - ax;
            }
        }
        if (auto lay = w_.wrapped(w_.font(header ? t.headerDescSize : t.descSize), dt.text, aw, P(header ? t.headerDescLine : t.descLine))) {
            if (header) lay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            DWRITE_HIT_TEST_METRICS hm[8];
            UINT32 n = 0;
            if (SUCCEEDED(lay->HitTestTextRange(dt.linkStart, dt.linkLen, ax, ay, hm, 8, &n)))
                for (UINT32 i = 0; i < n; ++i)
                    if (x >= hm[i].left && x < hm[i].left + hm[i].width && y >= hm[i].top && y < hm[i].top + hm[i].height) return 100;
        }
    }
    switch (r.kind) {
    case Kind::Switch:
        if (!r.accessory.empty() && std::abs(x - (c.x - P(t.accessoryGap) - P(t.accessorySize) / 2)) <= P(t.accessorySize) / 2 + P(3) &&
            std::abs(y - c.cy()) < P(t.accessorySize))
            return 101;
        if (!r.value.empty()) {
            const float bw = buttonWidth(r.value);
            if (grow(RectF{c.right() + P(t.controlGap), c.cy() - P(t.buttonHeight) / 2, bw, P(t.buttonHeight)}, P(3)).contains(x, y)) return 1;
        }
        [[fallthrough]];
    case Kind::HeaderRow: return grow(c, P(6)).contains(x, y) ? 0 : -1;
    case Kind::Popup:
        if (!r.accessory.empty() && x > row.right() - P(t.accessoryRight) - P(t.accessorySize) - P(4) && std::abs(y - c.cy()) < P(t.accessorySize))
            return 101;
        return grow(c, P(4)).contains(x, y) ? 0 : -1;
    case Kind::Button:
    case Kind::Status:
    case Kind::Field: return grow(c, P(4)).contains(x, y) ? 0 : -1;
    case Kind::Check:
        if (!r.value.empty() && grow(c, P(4)).contains(x, y)) return 1;
        if (!r.options.empty() && grow(c, P(4)).contains(x, y)) return 103;
        return r.checkHidden ? -1 : 0; // флажок — по всей строке, как у Mac
    case Kind::Info:
        if (r.info && x > row.right() - P(t.rowInset) - P(t.infoSize) - P(6)) return 101;
        return -1;
    case Kind::Slider:
        if (!r.checkTitle.empty() && checkUnderSlider(r, row).contains(x, y)) return 102;
        return grow(sliderTrack(r, row, false), P(6)).contains(x, y) ? 0 : -1;
    case Kind::SliderPair:
        if (grow(sliderTrack(r, row, false), P(6)).contains(x, y)) return 0;
        if (grow(sliderTrack(r, row, true), P(6)).contains(x, y)) return 2;
        return -1;
    case Kind::Segmented:
        if (!c.contains(x, y) || r.options.empty()) return -1;
        return 1 + std::min((int)r.options.size() - 1, (int)((x - c.x) / (c.w / r.options.size())));
    case Kind::Checks: {
        float rx = row.right() - P(t.rowInset);
        for (int i = (int)r.options.size() - 1; i >= 0; --i) {
            const float tw = design().measure(w_.font(t.textSize), r.options[i].title);
            const float cs = P(t.checkSize);
            const float bx = rx - tw - P(t.checkGap) - cs;
            if (x >= bx - P(3) && x < rx + P(3)) return i + 1;
            rx = bx - P(22);
        }
        return -1;
    }
    case Kind::Radio: {
        if (r.inlineOptions) {
            float rx = row.right() - P(t.rowInset);
            for (size_t i = r.options.size(); i-- > 0;) {
                const float left = rx - design().measure(w_.font(t.textSize), r.options[i].title) - P(t.checkGap) - P(t.radioSize);
                if (x >= left - P(3) && x < rx + P(3) && std::abs(y - row.cy()) < P(12)) return (int)i + 1;
                rx = left - P(t.radioInlineGap);
            }
            return -1;
        }
        float ry = row.y + P(t.rowPadV) + (r.title.empty() ? 0 : P(16) + P(6));
        for (size_t i = 0; i < r.options.size(); ++i) {
            if (y >= ry && y < ry + P(t.radioRowHeight) && x < row.x + P(t.rowInset) + P(t.radioSize) + P(t.checkGap) +
                                                                    design().measure(w_.font(t.textSize), r.options[i].title) + P(8))
                return (int)i + 1;
            ry += P(t.radioRowHeight);
        }
        return -1;
    }
    case Kind::Tiles: {
        if (r.wide) {
            const auto cols = iconTileColumns(r, row);
            const float top = row.y + P(t.iconTileTop) - P(t.iconTileRing), bottom = row.y + P(t.iconTileTop) + P(t.iconTileSize) + P(20);
            for (size_t i = 0; i < cols.size(); ++i)
                if (x >= cols[i].first - P(4) && x < cols[i].first + cols[i].second + P(4) && y >= top && y < bottom) return (int)i + 1;
            return -1;
        }
        const float tw = P(t.tileWidth), th = P(t.tileHeight);
        float tx = row.right() - P(t.tileRight) - tw * (float)r.options.size() - P(t.tileGap) * (float)(r.options.size() - 1);
        for (size_t i = 0; i < r.options.size(); ++i) {
            if (RectF{tx - P(4), row.y, tw + P(8), P(t.tileTop) + th + P(20)}.contains(x, y)) return (int)i + 1;
            tx += tw + P(t.tileGap);
        }
        return -1;
    }
    case Kind::Swatches: {
        const float d = P(t.swatchSize);
        float sx = row.right() - P(t.rowInset) - d * (float)r.options.size() - P(t.swatchGap) * (float)(r.options.size() - 1);
        const float cy = row.y + P(t.rowPadV) + d / 2;
        for (size_t i = 0; i < r.options.size(); ++i) {
            if (std::hypot(x - (sx + d / 2), y - cy) <= d / 2 + P(5)) return (int)i + 1;
            sx += d + P(t.swatchGap);
        }
        return -1;
    }
    case Kind::List: {
        const bool header = !r.title.empty() && r.wide;
        const bool buttons = r.wide && (r.add || r.remove);
        if (buttons && y >= row.bottom() - P(t.listFooterHeight)) {
            if (std::abs(x - (row.x + P(t.listFooterPlusX))) <= P(t.listFooterDividerX) / 2) return 1001;
            if (std::abs(x - (row.x + P(t.listFooterMinusX))) <= P(t.listFooterDividerX) / 2) return 1002;
            return -1;
        }
        float ly = header ? row.y + P(t.listHeaderHeight) : buttons ? row.y : row.y + P(t.listPadTop);
        for (size_t i = 0; i < r.options.size(); ++i) {
            if (y >= ly && y < ly + P(t.listRowHeight)) return (int)i + 1;
            ly += P(t.listRowHeight);
        }
        return -1;
    }
    case Kind::Stepper:
        if (!grow(c, P(3)).contains(x, y)) return -1;
        return y < c.cy() ? 1 : 2;
    case Kind::Nav:
        if (r.info && !r.chevron && x > row.right() - P(t.rowInset) - P(t.infoSize) - P(6)) return 101;
        return 0;
    case Kind::Buttons: {
        float bx = row.right();
        for (int i = (int)r.options.size() - 1; i >= 0; --i) {
            const float bw = buttonWidth(r.options[i].title);
            if (x >= bx - bw && x < bx && y >= row.y && y < row.y + P(t.buttonHeight)) return i + 1;
            bx -= bw + P(t.buttonsGap);
        }
        return -1;
    }
    case Kind::Custom: return 0;
    default: return -1;
    }
}

} // namespace tahoe::prefs
