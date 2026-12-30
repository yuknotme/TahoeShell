#include "settings/MotionCard.h"
#include "core/MotionStatus.h"
#include "core/Lang.h"
#include "render/Draw2D.h"

namespace tahoe::prefs {
namespace {
std::wstring diagnostic(const Ctx& c) {
    const auto& m=c.motion().windowTransition;
    if (!m.enabled) return lang::tr(L"Эффекты окон выключены");
    if (!windowMotionAllowed(m.respectWindows)) return lang::tr(L"Движение ограничено в Windows");
    HWND app=FindWindowW(L"TahoeShell.App",nullptr);
    if (!app) return lang::tr(L"Работает только предпросмотр");
    const auto status=MotionStatus::get(app);
    if (!status.version) return lang::tr(L"Оболочка не сообщила версию");
    const auto prefix=L"v"+std::to_wstring(status.version)+L"  ·  ";
    if (status.style!=closeStyle(m.closeStyle)) return prefix+lang::tr(L"Ожидаем применения настройки");
    switch (status.result) {
    case CloseResult::Frame: return prefix+lang::tr(L"Показан кадр окна");
    case CloseResult::Hidden: return prefix+lang::tr(L"Приложение скрыло окно");
    case CloseResult::Thumbnail: return prefix+lang::tr(L"Переход через Windows");
    case CloseResult::Instant: return prefix+lang::tr(L"Окно закрыто мгновенно");
    case CloseResult::Missing: return prefix+lang::tr(L"Нет доступного кадра окна");
    case CloseResult::Busy: return prefix+lang::tr(L"Закрытие нескольких окон");
    case CloseResult::Disabled: return prefix+lang::tr(L"Эффекты окон выключены");
    case CloseResult::Reduced: return prefix+lang::tr(L"Движение ограничено в Windows");
    case CloseResult::Excluded: return prefix+lang::tr(L"Окно без поддержки эффекта");
    case CloseResult::Interrupted: return prefix+lang::tr(L"Окно снова открыто");
    default: return prefix+lang::tr(L"Ждём закрытия окна");
    }
}

// Пример на той же временной шкале, что и настоящее окно. Для него не нужны
// другие процессы, снимки экрана, доступ к файлам или вспомогательные окна.
void sample(DrawCtx& d,RectF box,WindowPose pose) {
    auto& w=*d.win;
    auto* dc=d.d2d;
    const auto P=[&](float x){return w.pt(x);};
    const bool dark=w.config()->isDark();
    const auto at=[&](float u,float v){return D2D1::Point2F(box.x+u*box.w,box.y+v*box.h);};
    auto shape=makeContinuousRect(w.device()->d2dFactory.Get(),toD2D(box),P(10),w.config()->theme().cornerExponent);
    if (!shape) return;
    dc->PushLayer(D2D1::LayerParameters(toD2D(box),shape.Get()),nullptr);
    D2D1_GRADIENT_STOP stops[]={{0,{0.19f,0.38f,0.68f,1}},{0.48f,{0.53f,0.71f,0.92f,1}},{1,{0.98f,0.77f,0.66f,1}}};
    ComPtr<ID2D1GradientStopCollection> ramp;
    ComPtr<ID2D1LinearGradientBrush> sky;
    if (SUCCEEDED(dc->CreateGradientStopCollection(stops,3,&ramp)) &&
        SUCCEEDED(dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(at(0,0),at(0.89f,0.90f)),ramp.Get(),&sky)))
        dc->FillRectangle(toD2D(box),sky.Get());
    else dc->FillRectangle(toD2D(box),w.brush({0.27f,0.49f,0.78f,1}));
    const auto crest=[&](float x,float y,float rx,float ry,Color c) {
        dc->FillEllipse(D2D1::Ellipse(at(x,y),rx*box.w,ry*box.h),w.brush(c));
    };
    crest(-0.15f,1.24f,0.94f,0.81f,{0.23f,0.43f,0.73f,0.76f});
    crest(1.23f,1.17f,0.94f,0.85f,{0.31f,0.44f,0.68f,0.78f});
    crest(0.77f,1.20f,0.77f,0.53f,{0.10f,0.28f,0.50f,0.83f});
    crest(-0.18f,1.22f,0.82f,0.53f,{0.07f,0.35f,0.51f,0.84f});
    if (pose.opacity>0.001f && pose.scale>0 && pose.scaleY>0) {
        D2D1_MATRIX_3X2_F original;
        dc->GetTransform(&original);
        const float u=std::min(box.w/160,box.h/98);
        const auto matrix=D2D1::Matrix3x2F::Scale(pose.scale*u,pose.scaleY*u)*
                          D2D1::Matrix3x2F::Translation(box.cx(),box.cy()+pose.offsetY);
        dc->SetTransform(matrix*original);
        dc->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(),nullptr,D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                            D2D1::Matrix3x2F::Identity(),pose.opacity),nullptr);
        auto pill=[&](float x,float y,float width,float height,float rad,Color color){
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x,y,x+width,y+height),rad,rad),w.brush(color));
        };
        for(int n=6;n>0;--n) pill(-54.f-n,-30.f-n,108.f+2*n,68.f+2*n,8.f+n,{0.01f,0.045f,0.12f,0.038f});
        const Color paper=dark ? Color{0.16f,0.17f,0.19f,1} : Color{1,1,1,1};
        const Color ink=dark ? Color{0.86f,0.88f,0.91f,0.64f} : Color{0.15f,0.21f,0.29f,0.48f};
        pill(-54,-34,108,68,8,paper);
        pill(-51,-31,31,62,6,dark?Color{0.24f,0.26f,0.29f,1}:Color{0.88f,0.91f,0.95f,1});
        pill(-47,-26,4,4,2,{1,.36f,.33f,1});
        pill(-40,-26,4,4,2,{1,.73f,.23f,1});
        pill(-33,-26,4,4,2,{.19f,.78f,.36f,1});
        pill(-49,-12,27,8,3,{.22f,.56f,.96f,.25f});
        for (int i=0;i<4;i++) {
            pill(-46,-9.5f+9*i,3,3,1,{.13f,.53f,.96f,.83f});
            pill(-40,-9+9.f*i,i==2?10.f:13.f,2,1,ink);
        }
        pill(-12,-24,22,3,1.5f,ink);
        pill(33,-25,14,4,2,{.46f,.56f,.66f,.27f});
        for(int i=0;i<3;i++) {
            float x=-12+21.f*i;
            pill(x,-7,7,5,1.5f,{.23f,.53f,.86f,1});
            pill(x,-5,16,11,2,{.14f,.57f,.95f,1});
            pill(x,-3,16,9,2,{.32f,.70f,1,1});
            pill(x+2,10,12,2,1,ink);
        }
        dc->PopLayer();
        dc->SetTransform(original);
    }
    dc->PopLayer();
}
} // namespace

Row closeMotionCard(const Ctx& c) {
    Row card;
    card.kind=Kind::Custom;
    card.id="window.closePreview";
    card.title=L"Предпросмотр закрытия";
    card.keywords={"предпросмотр","кинескоп","анимация","preview"};
    card.height=[win=c.win](float){return win->pt(112);};
    card.draw=[c](DrawCtx& d) {
        auto& w=*d.win;
        auto& colors=w.C();
        const auto P=[&](float x){return w.pt(x);};
        const auto r=d.rect;
        const RectF box{r.x+P(13),r.y+P(10),std::min(P(151),r.w*0.36f),r.h-P(20)};
        const auto& m=c.motion().windowTransition;
        const bool motion=m.enabled && windowMotionAllowed(m.respectWindows);
        const auto style=closeStyle(m.closeStyle);
        WindowPose pose;
        const double age=w.sampleAge("close")-0.135;
        if (motion && age>=0) {
            const auto path=CloseMotion::make(style,m.closeDuration,m.scale,box.w*.675f,box.h*.694f,w.scale(),{},m.closeTuning);
            if (age<path.duration) {
                Spring s(0);s.setTarget(1,m.spring);s.step(age);
                pose=path.at(age,(float)s.value());
            } else {
                const float a=(float)std::clamp((age-path.duration-.23)/.17,0.,1.);
                pose.opacity=style==CloseStyle::None ? (a>=1 ? 1.f : 0.f) : a*a*(3-2*a);
            }
        }
        sample(d,box,pose);
        const float x=box.right()+P(16), right=r.right()-P(12);
        auto label=[&](std::wstring text,float y,float size,DWRITE_FONT_WEIGHT weight,Color color) {
            design().drawText(d.d2d,w.font(size,weight),text,D2D1::RectF(x,r.y+P(y-10),right,r.y+P(y+10)),w.brush(color));
        };
        label(lang::tr(L"Предпросмотр закрытия"),24,13,DWRITE_FONT_WEIGHT_SEMI_BOLD,colors.label);
        label(diagnostic(c),46,12,DWRITE_FONT_WEIGHT_REGULAR,colors.secondaryLabel);
        const auto play=lang::tr(L"Воспроизвести");
        auto font=w.font(w.T().buttonTextSize,DWRITE_FONT_WEIGHT_MEDIUM);
        const RectF b{x,r.y+P(67),std::min(right-x,std::ceil(design().measure(font,play))+P(41)),P(26)};
        w.fillRound(d.d2d,b,b.h*.5f,d.pressed?colors.buttonPressed:colors.button);
        auto brush=w.brush(motion?colors.buttonText:colors.secondaryLabel);
        design().drawSymbol(d.d2d,"play.fill",D2D1::Point2F(b.x+P(15),b.cy()),P(10),brush,DWRITE_FONT_WEIGHT_MEDIUM);
        design().drawText(d.d2d,font,play,D2D1::RectF(b.x+P(26),b.y,b.right()-P(7),b.bottom()),brush);
    };
    card.mouse=[c](UINT msg,float,float){
        if (msg!=WM_LBUTTONUP) return false;
        c.win->playSample("close");
        return true;
    };
    return card;
}
} // namespace tahoe::prefs
