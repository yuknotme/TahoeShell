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
void sample(DrawCtx& d,RectF box,WindowPose pose,std::string_view name,float dx,float theme) {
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
                          D2D1::Matrix3x2F::Translation(box.cx()+dx,box.cy()+pose.offsetY);
        dc->SetTransform(matrix*original);
        dc->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(),nullptr,D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                            D2D1::Matrix3x2F::Identity(),pose.opacity),nullptr);
        auto pill=[&](float x,float y,float width,float height,float rad,Color color){
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x,y,x+width,y+height),rad,rad),w.brush(color));
        };
        const float mix=dark?1-theme:theme;
        const auto shade=[mix](Color light,Color night) {
            return Color{light.r+(night.r-light.r)*mix,light.g+(night.g-light.g)*mix,
                         light.b+(night.b-light.b)*mix,light.a+(night.a-light.a)*mix};
        };
        const Color paper=shade({1,1,1,1},{.16f,.17f,.19f,1});
        const Color ink=shade({.15f,.21f,.29f,.48f},{.86f,.88f,.91f,.64f});
        if (name=="menu") {
            for(int n=5;n>0;--n) pill(-41.f-n,-30.f-n,82.f+2*n,66.f+2*n,8.f+n,{.01f,.045f,.12f,.045f});
            pill(-41,-33,82,66,8,paper);
            pill(-38,-14,76,13,4,{.12f,.49f,.98f,1});
            for(int i=0;i<4;i++) {
                const auto c=i==1?Color{1,1,1,1}:ink;
                pill(-32,-25.f+i*15,6,6,2,c);
                pill(-21,-23.f+i*15,i==2?32.f:41.f,2.5f,1.25f,c);
                pill(27,-23.f+i*15,5,2.5f,1,c);
            }
        } else if (name=="notices") {
            for(int i=0;i<2;i++) {
                const float y=-31.f+33*i;
                pill(-58,y+2,116,29,9,{0,0,.1f,.12f});
                pill(-58,y,116,29,9,paper);
                pill(-52,y+6,17,17,5,i?Color{.19f,.54f,1,1}:Color{.1f,.76f,.43f,1});
                pill(-29,y+7,i?24.f:34.f,3,1.5f,ink);
                pill(-29,y+14,79,2,1,ink);
                pill(-29,y+19,i?40.f:62.f,2,1,ink);
            }
        } else {
        for(int n=6;n>0;--n) pill(-54.f-n,-30.f-n,108.f+2*n,68.f+2*n,8.f+n,{0.01f,0.045f,0.12f,0.038f});
        pill(-54,-34,108,68,8,paper);
        pill(-51,-31,31,62,6,shade({.88f,.91f,.95f,1},{.24f,.26f,.29f,1}));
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
        }
        dc->PopLayer();
        dc->SetTransform(original);
    }
    dc->PopLayer();
}
} // namespace

Row effectMotionCard(const Ctx& c,std::string name,std::wstring title,std::wstring detail) {
    Row card;
    card.kind=Kind::Custom;
    card.id="window."+name+"Preview";
    card.title=title;
    card.keywords={"предпросмотр","анимация","preview",name};
    card.height=[win=c.win](float){return win->pt(112);};
    card.draw=[c,name,title,detail](DrawCtx& d) {
        auto& w=*d.win;
        auto& colors=w.C();
        const auto P=[&](float x){return w.pt(x);};
        const auto r=d.rect;
        const RectF box{r.x+P(13),r.y+P(10),std::min(P(151),r.w*0.36f),r.h-P(20)};
        const auto& mo=c.motion();
        const auto& m=mo.windowTransition;
        const auto& tune=mo.effects;
        const bool window=name=="open" || name=="close" || name=="resize";
        const bool allowed=windowMotionAllowed(m.respectWindows);
        const bool enabled=(!window || m.enabled) && allowed;
        const double age=w.sampleAge(name);
        const float u=std::min(box.w/160,box.h/98);
        const double t=std::max(0.,age-.135);
        const auto spring=[](const SpringParams& p,double time) {
            Spring s(0);s.setTarget(1,p);s.step(time);return float(s.value());
        };
        WindowPose pose;
        float dx=0,theme=0;
        if (enabled && age>=0) {
            if (name=="close" && age>=.135) {
                const auto style=closeStyle(m.closeStyle);
                const auto path=CloseMotion::make(style,m.closeDuration,m.scale,box.w*.675f,box.h*.694f,w.scale(),{},m.closeTuning);
                if (t<path.duration) pose=path.at(t,spring(m.spring,t));
                else {
                    const double a=(t-path.duration-.23)/.17;
                    pose.opacity=style==CloseStyle::None?(a>=1?1.f:0.f):float(motion::smooth(a));
                }
            } else if (name=="open") {
                const auto path=motion::OpenPath::make(motion::opening(m.openStyle),m.openDuration,m.scale,108,68,1,tune);
                pose=path.at(t,spring(m.spring,t+m.openSkip));
                pose.offsetY*=u;
                if (age<.135) pose.opacity=0;
            } else if (name=="resize" && motion::sizing(m.resizeStyle)!=motion::Resize::System) {
                const RECT a{-540,-340,540,340},b{-746,-448,746,448};
                const bool returning=t>=.44;
                const auto path=motion::ResizePath::make(motion::sizing(m.resizeStyle),returning?b:a,returning?a:b,tune);
                const auto at=path.at(returning?t-.44:t);
                pose=WindowPose(float(at.right-at.left)/1080,1,0,float(at.bottom-at.top)/680);
            } else if (name=="menu") {
                const auto kind=motion::menu(mo.menu.style);
                const float alpha=kind==motion::Menu::None?1.f:std::clamp(spring(mo.menu.open,t),0.f,1.f);
                const auto p=motion::menuPose(kind,alpha,false,-1,8,0,82,66,1,tune);
                pose=WindowPose(p.scale,age<.135?0:alpha,p.dy*u);
                dx=p.dx*u;
            } else if (name=="notices") {
                const float a=tune.notices?spring(mo.island.tile,t):1.f;
                const float shift=tune.notices?spring(mo.island.tileSlide,t):1.f;
                pose=WindowPose(1,age<.135?0:std::clamp(a,0.f,1.f),-.27f*33*(1-shift)*u);
            } else if (name=="theme") {
                const auto fade=[&](double dt){return tune.theme?motion::smooth(dt/tune.themeDuration):(dt>=0?1.:0.);};
                theme=float(fade(age-.135)-fade(age-.59));
            }
        }
        sample(d,box,pose,name,dx,theme);
        const float x=box.right()+P(16), right=r.right()-P(12);
        auto label=[&](std::wstring text,float y,float size,DWRITE_FONT_WEIGHT weight,Color color) {
            design().drawText(d.d2d,w.font(size,weight),text,D2D1::RectF(x,r.y+P(y-10),right,r.y+P(y+10)),w.brush(color));
        };
        label(lang::tr(title),24,13,DWRITE_FONT_WEIGHT_SEMI_BOLD,colors.label);
        label(name=="close"?diagnostic(c):!allowed?lang::tr(L"Движение ограничено в Windows"):
            !enabled?lang::tr(L"Эффекты окон выключены"):lang::tr(detail),46,12,DWRITE_FONT_WEIGHT_REGULAR,colors.secondaryLabel);
        if (!enabled) return;
        if (name=="resize" && motion::sizing(m.resizeStyle)==motion::Resize::System) {
            label(lang::tr(L"Выберите «Плавно» или «Быстро»"),76,12,DWRITE_FONT_WEIGHT_MEDIUM,colors.secondaryLabel);
            return;
        }
        const auto play=lang::tr(L"Воспроизвести");
        auto font=w.font(w.T().buttonTextSize,DWRITE_FONT_WEIGHT_MEDIUM);
        const RectF b{x,r.y+P(67),std::min(right-x,std::ceil(design().measure(font,play))+P(41)),P(26)};
        w.fillRound(d.d2d,b,b.h*.5f,d.pressed?colors.buttonPressed:colors.button);
        auto brush=w.brush(colors.buttonText);
        design().drawSymbol(d.d2d,"play.fill",D2D1::Point2F(b.x+P(15),b.cy()),P(10),brush,DWRITE_FONT_WEIGHT_MEDIUM);
        design().drawText(d.d2d,font,play,D2D1::RectF(b.x+P(26),b.y,b.right()-P(7),b.bottom()),brush);
    };
    card.mouse=[c,name](UINT msg,float,float){
        if (msg!=WM_LBUTTONUP) return false;
        const auto& m=c.motion().windowTransition;
        if (!windowMotionAllowed(m.respectWindows) || ((name=="open" || name=="close" || name=="resize") && !m.enabled) ||
            (name=="resize" && motion::sizing(m.resizeStyle)==motion::Resize::System)) return false;
        c.win->playSample(name);
        return true;
    };
    return card;
}

Row closeMotionCard(const Ctx& c) {
    return effectMotionCard(c,"close",L"Предпросмотр закрытия",L"");
}
} // namespace tahoe::prefs
