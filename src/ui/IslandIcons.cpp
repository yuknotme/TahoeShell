#include "ui/IslandIcons.h"
#include "design/Design.h"

namespace tahoe {

namespace {

constexpr float kIconPi = 3.14159265f;

ID2D1StrokeStyle* roundStroke(ID2D1Factory1* f) {
    static ComPtr<ID2D1StrokeStyle> style;
    static ID2D1Factory1* owner = nullptr;
    if (!style || owner != f) {
        owner = f;
        style.Reset();
        f->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                             nullptr, 0, &style);
    }
    return style.Get();
}

// Путь в координатах значка: [-1, 1] по обеим осям, начало — середина
struct Path {
    ComPtr<ID2D1PathGeometry> geo;
    ComPtr<ID2D1GeometrySink> sink;
    D2D1_POINT_2F c;
    float s;
    bool open = false;
    Path(ID2D1Factory1* f, D2D1_POINT_2F center, float size) : c(center), s(size * 0.5f) {
        f->CreatePathGeometry(&geo);
        geo->Open(&sink);
    }
    D2D1_POINT_2F p(float x, float y) const { return D2D1::Point2F(c.x + x * s, c.y + y * s); }
    void begin(float x, float y, bool filled) {
        if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->BeginFigure(p(x, y), filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        open = true;
    }
    void line(float x, float y) { sink->AddLine(p(x, y)); }
    void arc(float x, float y, float r, bool clockwise, bool large = false) {
        sink->AddArc(D2D1::ArcSegment(p(x, y), D2D1::SizeF(r * s, r * s), 0, clockwise ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                                      large ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
    }
    void bezier(float x1, float y1, float x2, float y2, float x, float y) { sink->AddBezier(D2D1::BezierSegment(p(x1, y1), p(x2, y2), p(x, y))); }
    void close() {
        if (open) sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        open = false;
    }
    ID2D1PathGeometry* done() {
        if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
        open = false;
        sink->Close();
        return geo.Get();
    }
};

struct Pen {
    ID2D1DeviceContext* d2d;
    ID2D1Factory1* f;
    ID2D1Brush* b;
    D2D1_POINT_2F c;
    float s, w;
    D2D1_POINT_2F p(float x, float y) const { return D2D1::Point2F(c.x + x * s * 0.5f, c.y + y * s * 0.5f); }
    float u(float v) const { return v * s * 0.5f; }
    void line(float x1, float y1, float x2, float y2, float wk = 1) const { d2d->DrawLine(p(x1, y1), p(x2, y2), b, w * wk, roundStroke(f)); }
    void circle(float x, float y, float r, float wk = 1) const { d2d->DrawEllipse(D2D1::Ellipse(p(x, y), u(r), u(r)), b, w * wk); }
    void disc(float x, float y, float r) const { d2d->FillEllipse(D2D1::Ellipse(p(x, y), u(r), u(r)), b); }
    void rect(float x1, float y1, float x2, float y2, float r, float wk = 1) const {
        d2d->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(p(x1, y1).x, p(x1, y1).y, p(x2, y2).x, p(x2, y2).y), u(r), u(r)), b, w * wk, roundStroke(f));
    }
    void fillRect(float x1, float y1, float x2, float y2, float r) const {
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(p(x1, y1).x, p(x1, y1).y, p(x2, y2).x, p(x2, y2).y), u(r), u(r)), b);
    }
    void stroke(ID2D1Geometry* g, float wk = 1) const { d2d->DrawGeometry(g, b, w * wk, roundStroke(f)); }
    // Заливка со скруглёнными углами: заливка + обводка той же кистью
    void fillRound(ID2D1Geometry* g, float round) const {
        d2d->FillGeometry(g, b);
        d2d->DrawGeometry(g, b, u(round), roundStroke(f));
    }
};

// Треугольник «вправо» с вершинами (x0, y0-h) (x0, y0+h) (x0+w, y0)
void triangle(Path& path, float x0, float y0, float w, float h, bool right) {
    const float d = right ? 1.0f : -1.0f;
    path.begin(x0, y0 - h, true);
    path.line(x0 + d * w, y0);
    path.line(x0, y0 + h);
    path.close();
}

} // namespace

const char* islandSymbol(IslandIcon icon, float level) {
    switch (icon) {
    case IslandIcon::Play: return "play.fill";
    case IslandIcon::Pause: return "pause.fill";
    case IslandIcon::Backward: return "backward.fill";
    case IslandIcon::Forward: return "forward.fill";
    case IslandIcon::Note: return "music.note";
    case IslandIcon::Bell: return "bell.fill";
    // Контуром — как соседние значки стеклянных кнопок (папка, текст, «⋯»): на одном уровне — один стиль [05.11]
    case IslandIcon::Tray: return "tray.and.arrow.down";
    case IslandIcon::Timer: return "timer";
    case IslandIcon::Stopwatch: return "stopwatch"; // контуром, как остальные значки вкладок и таймер
    case IslandIcon::Speaker:
        return level <= 0.001f ? "speaker.fill" : level < 0.34f ? "speaker.wave.1.fill" : level < 0.67f ? "speaker.wave.2.fill" : "speaker.wave.3.fill";
    case IslandIcon::SpeakerMute: return "speaker.slash.fill";
    case IslandIcon::Sun: return "sun.max.fill";
    case IslandIcon::Globe: return "globe";
    case IslandIcon::CapsLock: return "capslock.fill";
    case IslandIcon::Battery: return nullptr; // заряд рисуется сам (уровень)
    case IslandIcon::Bolt: return "bolt.fill";
    case IslandIcon::Download: return "arrow.down.to.line";
    case IslandIcon::Camera: return "camera.viewfinder";
    case IslandIcon::Mic: return "mic.fill";
    case IslandIcon::Video: return "video.fill";
    case IslandIcon::Close: return "xmark";
    case IslandIcon::Plus: return "plus";
    case IslandIcon::Folder: return "folder";
    case IslandIcon::Copy: return "doc.on.doc";
    case IslandIcon::Zip: return "doc.zipper";
    case IslandIcon::Trash: return "trash";
    case IslandIcon::Open: return "arrow.up.forward.app";
    case IslandIcon::ArrowUp: return "arrow.up";
    case IslandIcon::Check: return "checkmark";
    case IslandIcon::Doc: return "doc.fill";
    case IslandIcon::Gear: return "gearshape.fill";
    case IslandIcon::Stop: return "stop.fill";
    case IslandIcon::ShotArea: return "rectangle.dashed";
    case IslandIcon::ShotWindow: return "macwindow";
    case IslandIcon::ShotScreen: return "menubar.dock.rectangle";
    case IslandIcon::More: return "ellipsis";
    case IslandIcon::RecordScreen: return "menubar.dock.rectangle.badge.record";
    case IslandIcon::RecordArea: return "rectangle.dashed.badge.record";
    case IslandIcon::TextScan: return "text.viewfinder";
    case IslandIcon::Inbox: return "tray";
    case IslandIcon::BellLine: return "bell";
    case IslandIcon::ChevronLeft: return "chevron.left";
    case IslandIcon::ChevronRight: return "chevron.right";
    case IslandIcon::AirPlay: return "airplayaudio";
    }
    return nullptr;
}

void drawIslandIcon(ID2D1DeviceContext* d2d, ID2D1Factory1* f, IslandIcon icon, D2D1_POINT_2F c, float size, ID2D1Brush* b, float level,
                    float weight) {
    if (!d2d || !f || !b || size <= 0.5f) return;
    // Символы SF из шрифта SF Pro — как во всей оболочке; нет шрифта — свои линии того же вида. По горизонтали — по ширине
    // глифа, как у Apple: «▶», «◀◀ ▶▶» в круге подсветки — по оптическому центру, а не по «чернилам» (иначе кажутся сдвинутыми),
    // динамик не прыгает, когда пропадают «волны»
    if (const char* sym = islandSymbol(icon, level); sym && design().hasSymbols() && design().symbolCode(sym)) {
        design().drawSymbol(d2d, sym, c, size * kIslandSymbolScale, b, weight > 1.05f ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_MEDIUM, true);
        return;
    }
    const Pen pen{d2d, f, b, c, size, std::max(1.0f, size * 0.085f * weight)};
    switch (icon) {
    case IslandIcon::Play: {
        Path path(f, c, size);
        triangle(path, -0.52f, 0, 1.22f, 0.78f, true);
        pen.fillRound(path.done(), 0.16f);
        break;
    }
    case IslandIcon::Pause:
        pen.fillRect(-0.62f, -0.78f, -0.16f, 0.78f, 0.14f);
        pen.fillRect(0.16f, -0.78f, 0.62f, 0.78f, 0.14f);
        break;
    case IslandIcon::Forward:
    case IslandIcon::Backward: {
        const bool right = icon == IslandIcon::Forward;
        Path path(f, c, size);
        const float d = right ? 1.0f : -1.0f;
        triangle(path, -0.92f * d, 0, 0.9f, 0.62f, right);
        triangle(path, 0.0f, 0, 0.9f, 0.62f, right);
        pen.fillRound(path.done(), 0.12f);
        break;
    }
    case IslandIcon::Stop: pen.fillRect(-0.6f, -0.6f, 0.6f, 0.6f, 0.18f); break;
    case IslandIcon::Note:
        pen.disc(-0.32f, 0.5f, 0.3f);
        pen.line(-0.04f, 0.5f, -0.04f, -0.78f);
        pen.line(-0.04f, -0.78f, 0.52f, -0.56f);
        pen.line(0.52f, -0.56f, 0.52f, -0.2f);
        break;
    case IslandIcon::Bell:
    case IslandIcon::BellLine: {
        Path path(f, c, size);
        path.begin(-0.62f, 0.42f, false);
        path.bezier(-0.48f, 0.3f, -0.52f, 0.1f, -0.52f, -0.14f);
        path.bezier(-0.52f, -0.52f, -0.28f, -0.74f, 0.0f, -0.74f);
        path.bezier(0.28f, -0.74f, 0.52f, -0.52f, 0.52f, -0.14f);
        path.bezier(0.52f, 0.1f, 0.48f, 0.3f, 0.62f, 0.42f);
        path.line(-0.62f, 0.42f);
        path.close();
        pen.stroke(path.done());
        pen.line(-0.16f, 0.66f, 0.16f, 0.66f);
        break;
    }
    case IslandIcon::Tray:
    case IslandIcon::Inbox: {
        Path path(f, c, size);
        path.begin(-0.78f, 0.05f, false);
        path.line(-0.5f, -0.6f);
        path.line(0.5f, -0.6f);
        path.line(0.78f, 0.05f);
        path.line(0.78f, 0.62f);
        path.line(-0.78f, 0.62f);
        path.close();
        path.begin(-0.78f, 0.05f, false);
        path.line(-0.28f, 0.05f);
        path.line(-0.2f, 0.26f);
        path.line(0.2f, 0.26f);
        path.line(0.28f, 0.05f);
        path.line(0.78f, 0.05f);
        pen.stroke(path.done());
        break;
    }
    case IslandIcon::Timer:
        pen.circle(0, 0.12f, 0.68f);
        pen.line(0, 0.12f, 0.26f, -0.16f);
        pen.line(-0.22f, -0.86f, 0.22f, -0.86f);
        pen.line(0, -0.86f, 0, -0.58f);
        break;
    case IslandIcon::Stopwatch:
        pen.circle(0, 0.12f, 0.68f);
        pen.line(0, 0.12f, 0, -0.26f);
        pen.line(-0.22f, -0.86f, 0.22f, -0.86f);
        pen.line(0, -0.86f, 0, -0.58f);
        pen.line(0.52f, -0.5f, 0.64f, -0.62f);
        break;
    case IslandIcon::Speaker:
    case IslandIcon::SpeakerMute: {
        Path path(f, c, size);
        path.begin(-0.86f, -0.24f, true);
        path.line(-0.52f, -0.24f);
        path.line(-0.12f, -0.62f);
        path.line(-0.12f, 0.62f);
        path.line(-0.52f, 0.24f);
        path.line(-0.86f, 0.24f);
        path.close();
        pen.fillRound(path.done(), 0.1f);
        if (icon == IslandIcon::SpeakerMute) {
            pen.line(0.22f, -0.28f, 0.78f, 0.28f);
            pen.line(0.22f, 0.28f, 0.78f, -0.28f);
            break;
        }
        // Дуги: сколько видно — по громкости, остальные бледные
        for (int i = 0; i < 3; ++i) {
            const float r = 0.3f + 0.26f * i;
            Path a(f, D2D1::Point2F(c.x - size * 0.06f, c.y), size);
            const float ang = 0.72f;
            a.begin(r * std::cos(-ang), r * std::sin(-ang), false);
            a.arc(r * std::cos(ang), r * std::sin(ang), r, true);
            const bool on = level > (float)i / 3.0f + 0.001f;
            if (!on) b->SetOpacity(0.3f);
            pen.stroke(a.done());
            if (!on) b->SetOpacity(1.0f);
        }
        break;
    }
    case IslandIcon::Sun:
        pen.circle(0, 0, 0.3f);
        for (int i = 0; i < 8; ++i) {
            const float a = i * kIconPi / 4;
            pen.line(0.5f * std::cos(a), 0.5f * std::sin(a), 0.78f * std::cos(a), 0.78f * std::sin(a));
        }
        break;
    case IslandIcon::Globe:
        pen.circle(0, 0, 0.78f);
        pen.line(-0.78f, 0, 0.78f, 0, 0.8f);
        d2d->DrawEllipse(D2D1::Ellipse(c, size * 0.17f, size * 0.39f), b, pen.w * 0.8f);
        pen.line(-0.66f, -0.4f, 0.66f, -0.4f, 0.7f);
        pen.line(-0.66f, 0.4f, 0.66f, 0.4f, 0.7f);
        break;
    case IslandIcon::CapsLock: {
        Path path(f, c, size);
        path.begin(0, -0.8f, false);
        path.line(0.66f, -0.06f);
        path.line(0.3f, -0.06f);
        path.line(0.3f, 0.32f);
        path.line(-0.3f, 0.32f);
        path.line(-0.3f, -0.06f);
        path.line(-0.66f, -0.06f);
        path.close();
        pen.stroke(path.done());
        pen.line(-0.3f, 0.66f, 0.3f, 0.66f);
        break;
    }
    case IslandIcon::Battery: {
        pen.rect(-0.86f, -0.42f, 0.66f, 0.42f, 0.16f, 0.9f);
        pen.fillRect(0.76f, -0.16f, 0.88f, 0.16f, 0.06f);
        const float x1 = -0.72f + 1.24f * std::clamp(level, 0.0f, 1.0f);
        if (x1 > -0.68f) pen.fillRect(-0.72f, -0.28f, x1, 0.28f, 0.08f);
        break;
    }
    case IslandIcon::Bolt: {
        Path path(f, c, size);
        path.begin(0.12f, -0.86f, true);
        path.line(-0.46f, 0.1f);
        path.line(-0.02f, 0.1f);
        path.line(-0.14f, 0.86f);
        path.line(0.46f, -0.12f);
        path.line(0.02f, -0.12f);
        path.close();
        pen.fillRound(path.done(), 0.06f);
        break;
    }
    case IslandIcon::Download:
        pen.line(0, -0.74f, 0, 0.36f);
        pen.line(-0.4f, -0.04f, 0, 0.36f);
        pen.line(0.4f, -0.04f, 0, 0.36f);
        pen.line(-0.66f, 0.74f, 0.66f, 0.74f);
        break;
    case IslandIcon::Camera:
        pen.rect(-0.82f, -0.42f, 0.82f, 0.62f, 0.2f);
        pen.line(-0.3f, -0.42f, -0.18f, -0.62f);
        pen.line(-0.18f, -0.62f, 0.18f, -0.62f);
        pen.line(0.18f, -0.62f, 0.3f, -0.42f);
        pen.circle(0, 0.1f, 0.28f);
        break;
    case IslandIcon::Mic:
        pen.rect(-0.24f, -0.82f, 0.24f, 0.18f, 0.24f);
        {
            Path a(f, c, size);
            a.begin(-0.5f, -0.1f, false);
            a.arc(0.5f, -0.1f, 0.5f, false);
            pen.stroke(a.done());
        }
        pen.line(0, 0.4f, 0, 0.78f);
        break;
    case IslandIcon::Video: {
        pen.rect(-0.86f, -0.46f, 0.3f, 0.46f, 0.16f);
        Path path(f, c, size);
        path.begin(0.42f, -0.12f, true);
        path.line(0.86f, -0.4f);
        path.line(0.86f, 0.4f);
        path.line(0.42f, 0.12f);
        path.close();
        pen.fillRound(path.done(), 0.08f);
        break;
    }
    case IslandIcon::Close:
        pen.line(-0.52f, -0.52f, 0.52f, 0.52f);
        pen.line(-0.52f, 0.52f, 0.52f, -0.52f);
        break;
    case IslandIcon::Plus:
        pen.line(-0.62f, 0, 0.62f, 0);
        pen.line(0, -0.62f, 0, 0.62f);
        break;
    case IslandIcon::ChevronLeft:
        pen.line(0.22f, -0.58f, -0.3f, 0);
        pen.line(-0.3f, 0, 0.22f, 0.58f);
        break;
    case IslandIcon::ChevronRight:
        pen.line(-0.22f, -0.58f, 0.3f, 0);
        pen.line(0.3f, 0, -0.22f, 0.58f);
        break;
    case IslandIcon::AirPlay:
        pen.line(-0.5f, 0.75f, 0.5f, 0.75f);
        pen.line(-0.5f, 0.75f, 0, 0.2f);
        pen.line(0.5f, 0.75f, 0, 0.2f);
        break;
    case IslandIcon::Check:
        pen.line(-0.6f, 0.02f, -0.16f, 0.46f);
        pen.line(-0.16f, 0.46f, 0.62f, -0.48f);
        break;
    case IslandIcon::Folder: {
        Path path(f, c, size);
        path.begin(-0.82f, 0.62f, false);
        path.line(-0.82f, -0.6f);
        path.line(-0.26f, -0.6f);
        path.line(-0.12f, -0.42f);
        path.line(0.82f, -0.42f);
        path.line(0.82f, 0.62f);
        path.close();
        pen.stroke(path.done());
        pen.line(-0.82f, -0.2f, 0.82f, -0.2f, 0.8f);
        break;
    }
    case IslandIcon::Copy:
        pen.rect(-0.66f, -0.36f, 0.3f, 0.78f, 0.16f);
        pen.line(-0.36f, -0.56f, -0.36f, -0.6f);
        {
            Path path(f, c, size);
            path.begin(-0.36f, -0.6f, false);
            path.line(-0.36f, -0.76f);
            path.line(0.66f, -0.76f);
            path.line(0.66f, 0.38f);
            path.line(0.5f, 0.38f);
            pen.stroke(path.done());
        }
        break;
    case IslandIcon::Zip:
        pen.rect(-0.66f, -0.82f, 0.66f, 0.82f, 0.16f);
        for (int i = 0; i < 4; ++i) { // «молния» — чередующиеся зубцы
            const float x0 = i % 2 ? 0.0f : -0.16f;
            pen.line(x0, -0.68f + i * 0.2f, x0 + 0.16f, -0.68f + i * 0.2f, 0.8f);
        }
        pen.rect(-0.16f, 0.16f, 0.16f, 0.5f, 0.06f, 0.8f);
        break;
    case IslandIcon::Trash:
        pen.line(-0.72f, -0.5f, 0.72f, -0.5f);
        pen.line(-0.22f, -0.5f, -0.16f, -0.76f);
        pen.line(-0.16f, -0.76f, 0.16f, -0.76f);
        pen.line(0.16f, -0.76f, 0.22f, -0.5f);
        {
            Path path(f, c, size);
            path.begin(-0.56f, -0.5f, false);
            path.line(-0.46f, 0.72f);
            path.line(0.46f, 0.72f);
            path.line(0.56f, -0.5f);
            pen.stroke(path.done());
        }
        pen.line(-0.16f, -0.22f, -0.12f, 0.46f, 0.8f);
        pen.line(0.16f, -0.22f, 0.12f, 0.46f, 0.8f);
        break;
    case IslandIcon::ArrowUp:
        pen.line(0.0f, 0.7f, 0.0f, -0.7f);
        pen.line(-0.55f, -0.15f, 0.0f, -0.7f);
        pen.line(0.55f, -0.15f, 0.0f, -0.7f);
        break;
    case IslandIcon::Open:
        pen.line(-0.4f, 0.4f, 0.62f, -0.62f);
        pen.line(-0.06f, -0.62f, 0.62f, -0.62f);
        pen.line(0.62f, -0.62f, 0.62f, 0.06f);
        break;
    case IslandIcon::Doc: {
        Path path(f, c, size);
        path.begin(-0.6f, -0.84f, false);
        path.line(0.2f, -0.84f);
        path.line(0.6f, -0.44f);
        path.line(0.6f, 0.84f);
        path.line(-0.6f, 0.84f);
        path.close();
        pen.stroke(path.done());
        pen.line(0.2f, -0.84f, 0.2f, -0.44f, 0.8f);
        pen.line(0.2f, -0.44f, 0.6f, -0.44f, 0.8f);
        break;
    }
    case IslandIcon::Gear:
        pen.circle(0, 0, 0.5f);
        pen.circle(0, 0, 0.18f, 0.9f);
        for (int i = 0; i < 8; ++i) {
            const float a = i * kIconPi / 4;
            pen.line(0.56f * std::cos(a), 0.56f * std::sin(a), 0.8f * std::cos(a), 0.8f * std::sin(a), 1.4f);
        }
        break;
    case IslandIcon::ShotArea:
        // Пунктирный прямоугольник: по три штриха на длинной стороне, по два — на короткой
        for (int i = 0; i < 3; ++i) {
            const float x0 = -0.82f + i * 0.6f;
            pen.line(x0, -0.6f, x0 + 0.32f, -0.6f);
            pen.line(x0, 0.6f, x0 + 0.32f, 0.6f);
        }
        for (int i = 0; i < 2; ++i) {
            const float y0 = -0.42f + i * 0.56f;
            pen.line(-0.86f, y0, -0.86f, y0 + 0.28f);
            pen.line(0.86f, y0, 0.86f, y0 + 0.28f);
        }
        break;
    case IslandIcon::ShotWindow:
        pen.rect(-0.84f, -0.66f, 0.84f, 0.66f, 0.16f);
        pen.line(-0.84f, -0.3f, 0.84f, -0.3f);
        pen.disc(-0.6f, -0.48f, 0.06f);
        pen.disc(-0.42f, -0.48f, 0.06f);
        break;
    case IslandIcon::ShotScreen:
        pen.rect(-0.84f, -0.66f, 0.84f, 0.66f, 0.16f);
        pen.line(-0.84f, -0.44f, 0.84f, -0.44f);
        pen.fillRect(-0.4f, 0.36f, 0.4f, 0.5f, 0.06f);
        break;
    case IslandIcon::More:
        pen.disc(-0.56f, 0, 0.1f);
        pen.disc(0, 0, 0.1f);
        pen.disc(0.56f, 0, 0.1f);
        break;
    }
}

} // namespace tahoe
