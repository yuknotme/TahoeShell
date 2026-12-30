#include "core/SpotCommand.h"
#include "core/Lang.h"
#include "common.h"

namespace tahoe::spot {
using SV=std::wstring_view;
std::wstring normalized(SV s) {
    std::wstring out;
    bool gap=false;
    for(auto c:s) {
        if(c==L' ' || c==L'\t' || c==0xa0 || c==0x202f) {gap=!out.empty();continue;}
        if(gap) out+=L' ';
        gap=false;
        out+=c==L'ё' || c==L'Ё'?L'е':c==0x2212?L'-':c;
    }
    return toLower(std::move(out));
}
bool validName(SV s) {
    if(s.empty() || s.size()>36 || normalized(s)!=s) return false;
    bool letter=false;
    for(auto c:s) {
        if((c>=L'а' && c<=L'я') || (c>=L'a' && c<=L'z')) letter=true;
        else if((c<L'0'||c>L'9') && c!=L' ' && c!=L'-' && c!=L'_') return false;
    }
    return letter;
}
bool valid(const Step& s) {
    const int v=s.amount;
    if(s.op==Op::Volume || s.op==Op::Brightness)
        return v<=100 && (s.relative ? v>=-100 && v!=0 : v>=0);
    if(s.relative) return false;
    switch(s.op) {
    case Op::Timer: case Op::Power: return v>=1 && v<=86400;
    case Op::Focus: return v==0 || (v>=60 && v<=86400);
    case Op::Move: return v>=1 && v<=64;
    case Op::Mute: case Op::Unmute: case Op::Watch: case Op::ClearShelf:
    case Op::CancelPower: case Op::ShowPower: return v==0;
    default:return false;
    }
}
bool safeRecipe(const std::vector<Step>& steps) {
    if(steps.empty() || steps.size()>maxSteps) return false;
    unsigned used=0;
    for(const auto& s:steps) {
        if(!valid(s)) return false;
        unsigned bit=0;
        switch(s.op) {
        case Op::Brightness:bit=1;break;
        case Op::Volume:bit=2;break;
        case Op::Focus:bit=4;break;
        case Op::Watch:bit=8;break;
        case Op::Timer:bit=16;break;
        case Op::Move:bit=32;break;
        case Op::Mute:case Op::Unmute:bit=64;break;
        default:return false;
        }
        if(used&bit) return false;
        used|=bit;
    }
    return true;
}
namespace {
using Options=std::initializer_list<SV>;
bool is(SV text,Options options) {for(auto p:options) if(text==p) return true;return false;}
void trim(SV& s) {
    while(!s.empty() && s.front()==L' ') s.remove_prefix(1);
    while(!s.empty() && s.back()==L' ') s.remove_suffix(1);
}
bool before(SV& s,Options prefixes,bool digit=false) {
    for(SV p:prefixes) {
        if(!s.starts_with(p)) continue;
        if(s.size()!=p.size() && s[p.size()]!=L' ' && !(digit && (s[p.size()]==L'+' ||
            s[p.size()]==L'-' || (s[p.size()]>=L'0' && s[p.size()]<=L'9')))) continue;
        s.remove_prefix(p.size());trim(s);return true;
    }
    return false;
}
bool after(SV& s,Options suffixes) {
    for(SV p:suffixes) if(s.ends_with(p)) {
        s.remove_suffix(p.size());trim(s);return true;
    }
    return false;
}
int number(SV& s) {
    int n=0;size_t i=0;
    for(auto c:s) {
        if(c<L'0' || c>L'9') break;
        if(++i>5) return -1;
        n=n*10+int(c-L'0');
    }
    if(!i) return -1;
    s.remove_prefix(i);trim(s);return n;
}
int timeValue(SV s,bool unitRequired) {
    if(s==L"час" || s==L"an hour") return 3600;
    if(s==L"полчаса" || s==L"half an hour") return 1800;
    if(s==L"минуту" || s==L"minute") return 60;
    if(s.find(L':')!=SV::npos) {
        const int first=number(s);
        if(first<0 || !s.starts_with(L":")) return -1;
        s.remove_prefix(1);
        const int second=number(s);
        if(second<0 || second>=60) return -1;
        if(s.empty()) return unitRequired?-1:first*60+second;
        if(!s.starts_with(L":")) return -1;
        s.remove_prefix(1);
        const int third=number(s);
        return s.empty() && third>=0 && third<60?first*3600+second*60+third:-1;
    }
    int total=0,last=3601;
    while(!s.empty()) {
        auto count=number(s);
        if(count<0) return -1;
        if(s.empty() && last==3601 && !unitRequired) return count*60;
        size_t n=0;
        while(n<s.size() && !(s[n]>=L'0' && s[n]<=L'9') && s[n]!=L' ') ++n;
        auto word=s.substr(0,n);s.remove_prefix(n);trim(s);
        int unit=0;
        if(is(word,{L"ч",L"час",L"часа",L"часов",L"h",L"hr",L"hour",L"hours"})) unit=3600;
        if(is(word,{L"м",L"мин",L"мин.",L"минут",L"минуты",L"минуту",L"минута",L"m",L"min",L"mins",L"minute",L"minutes"})) unit=60;
        if(is(word,{L"с",L"сек",L"сек.",L"секунд",L"секунды",L"секунду",L"секунда",L"s",L"sec",L"seconds",L"second"})) unit=1;
        if(!unit || unit>=last) return -1;
        last=unit;total+=count*unit;
        if(total>86400) return -1;
    }
    return total;
}
Step step(SV s) {
    trim(s);
    constexpr Step error{Op::Invalid};
    if(s.empty()) return {};
    Step x;
    if(is(s,{L"отменить выключение",L"отмени выключение",L"отмена выключения",L"отменить выключение пк",L"cancel shutdown",L"shutdown cancel"})) return {Op::CancelPower};
    if(is(s,{L"когда выключение",L"таймер выключения",L"shutdown status"})) return {Op::ShowPower};
    if(is(s,{L"очистить полку",L"очисти полку",L"очистка полки",L"clear shelf"})) return {Op::ClearShelf};
    if(is(s,{L"секундомер",L"запустить секундомер",L"включи секундомер",L"stopwatch",L"start stopwatch"})) return {Op::Watch};
    if(is(s,{L"без звука",L"отключить звук",L"выключить звук",L"mute"})) return {Op::Mute};
    if(is(s,{L"включить звук",L"вернуть звук",L"unmute"})) return {Op::Unmute};
    if(is(s,{L"завершить фокус",L"выключить фокус",L"фокус выкл",L"focus off"})) return {Op::Focus,0};
    before(s,{L"сделать",L"сделай",L"поставь",L"поставить",L"установить",L"установи",L"set"});
    if(before(s,{L"громкость звука",L"громкость",L"звук",L"volume",L"vol"},true)) x.op=Op::Volume;
    else if(before(s,{L"яркость экрана",L"яркость",L"brightness"},true)) x.op=Op::Brightness;
    if(x.op!=Op::None) {
        if(s.empty()) return {};
        before(s,{L"на",L"до",L"to"});
        int sign=1;
        if(!s.empty() && (s.front()==L'+' || s.front()==L'-')) {
            x.relative=true;sign=s.front()==L'+'?1:-1;s.remove_prefix(1);trim(s);
        }
        const int n=number(s);
        if(n<0) return error;
        after(s,{L"%",L" процентов",L" процента",L" процент",L"процентов",L"процента",L"процент",L"percent"});
        x.amount=n*sign;
        return s.empty() && valid(x)?x:error;
    }
    if(before(s,{L"выключить компьютер через",L"выключить пк через",L"выключи пк через",L"выключи компьютер через",
                 L"выключение через",L"выключить через",L"выключи через",L"shutdown in",L"shut down in",L"power off in"})) x.op=Op::Power;
    else if(before(s,{L"запустить таймер",L"запусти таймер",L"таймер",L"timer",L"start timer"},true)) x.op=Op::Timer;
    else if(before(s,{L"не беспокоить",L"фокусирование",L"фокус",L"focus",L"do not disturb"},true)) x.op=Op::Focus;
    if(x.op!=Op::None) {
        if(s.empty() && x.op!=Op::Power) return {};
        if(x.op!=Op::Power) before(s,{L"на",L"for"});
        x.amount=timeValue(s,x.op==Op::Power);
        return x.amount>0 && valid(x)?x:error;
    }
    if(before(s,{L"перенести окно",L"переместить окно",L"перенеси окно",L"перемести окно",L"окно на",L"move window",L"move to display",L"move to monitor"})) {
        before(s,{L"на",L"to"});before(s,{L"экран",L"дисплей",L"монитор",L"monitor",L"screen",L"display"});
        after(s,{L"монитор",L"дисплей",L"экран",L"monitor",L"screen"});
        if(is(s,{L"первый",L"первом",L"основной",L"главный",L"primary"})) return {Op::Move,1};
        if(is(s,{L"второй",L"втором",L"second"})) return {Op::Move,2};
        if(is(s,{L"третий",L"third"})) return {Op::Move,3};
        x={Op::Move,number(s)};
        after(s,{L"-й",L"й",L"ый",L"ой"});
        return s.empty() && valid(x)?x:error;
    }
    return {};
}
std::vector<Step> sequence(SV s) {
    std::vector<Step> result;
    while(!s.empty()) {
        size_t end=s.size(),skip=0;
        for(auto divider:{SV(L" затем "),SV(L" и "),SV(L" then "),SV(L" and "),SV(L";"),SV(L" → ")}) {
            const auto pos=s.find(divider);
            if(pos<end) {end=pos;skip=divider.size();}
        }
        auto part=s.substr(0,end);
        if(part.ends_with(L",")) part.remove_suffix(1);
        const auto x=step(part);
        if(!valid(x) || result.size()>=maxSteps) return {};
        result.push_back(x);
        s.remove_prefix(end+skip);trim(s);
        if(s.empty() && skip) return {};
    }
    return result;
}
bool date(SV& s,When& value) {
    if(before(s,{L"за сегодня",L"сегодня",L"сегодняшние",L"today"})) value=When::Today;
    else if(before(s,{L"за вчера",L"вчера",L"вчерашние",L"yesterday"})) value=When::Yesterday;
    else if(before(s,{L"за последние 7 дней",L"за неделю",L"за 7 дней",L"last week",L"this week",L"week"})) value=When::Week;
    else return false;
    return true;
}
Plan files(SV s) {
    Plan q;
    if(before(s,{L"тег",L"метка",L"tag"}) || s.starts_with(L"#")) {
        if(s.starts_with(L"#")) s.remove_prefix(1);
        trim(s);
        q.op=Op::Tag;q.name=s;
        if(s.size()>36) q.op=Op::Invalid;
        return q;
    }
    bool recent=before(s,{L"последние",L"недавние",L"свежие",L"recent",L"latest"});
    bool dated=date(s,q.when);
    if(before(s,{L"загрузки",L"загруженные",L"downloads",L"downloaded"})) q.downloads=true;
    else if(before(s,{L"фото",L"фотографии",L"картинки",L"изображения",L"снимки",L"photos",L"pictures",L"images"})) q.kind=Kind::Images;
    else if(before(s,{L"видео",L"ролики",L"videos",L"video"})) q.kind=Kind::Video;
    else if(before(s,{L"документы",L"documents",L"docs"})) q.kind=Kind::Documents;
    else if(before(s,{L"музыка",L"аудио",L"audio",L"music"})) q.kind=Kind::Audio;
    else if(before(s,{L"архивы",L"archives"})) q.kind=Kind::Archive;
    else if(!before(s,{L"файлы",L"files"})) return {};
    if(!dated) dated=date(s,q.when);
    if(!recent) recent=before(s,{L"последние",L"недавние",L"recent",L"latest"});
    if(!q.downloads) q.downloads=before(s,{L"из загрузок",L"в загрузках",L"from downloads",L"in downloads"});
    if(!dated) dated=date(s,q.when);
    if(!dated && !recent && !(q.downloads && q.kind!=Kind::Any)) return {};
    q.name=s;
    q.op=q.downloads?Op::LastDownloads:Op::Files;
    return q;
}
} // namespace

Plan parse(SV text) {
    if(text.empty() || text.size()>512 || text.find_first_of(L"\r\n")!=SV::npos || text.find(L'\0')!=SV::npos) return {};
    const auto q=normalized(text);
    SV s=q;
    if(s.empty()) return {};
    if(is(s,{L"команды",L"команды spotlight",L"commands",L"spotlight commands",L"?"})) return {Op::Help};
    if(is(s,{L"сценарии",L"сценарий",L"быстрые команды",L"workflow",L"workflows",L"shortcuts"})) return {Op::Recipes};
    if(is(s,{L"история вычислений",L"история калькулятора",L"вычисления",L"calc history",L"calculator history"})) return {Op::History};
    if(is(s,{L"очистить историю вычислений",L"очистить историю калькулятора",L"clear calc history"})) return {Op::ClearHistory};
    if(auto result=files(s);result.op!=Op::None) return result;
    Plan plan;
    if(before(s,{L"запомнить сценарий",L"создать сценарий",L"сохранить сценарий",L"создай сценарий",L"запомнить",L"save workflow",L"new workflow"})) {
        const auto eq=s.find(L'=');
        if(eq==SV::npos) return {Op::Invalid};
        auto name=s.substr(0,eq);trim(name);
        plan.name=name;
        plan.steps=sequence(s.substr(eq+1));
        plan.op=validName(name) && safeRecipe(plan.steps)?Op::SaveRecipe:Op::Invalid;
        return plan;
    }
    if(before(s,{L"удалить сценарий",L"забыть сценарий",L"delete workflow",L"remove workflow"})) {
        plan.op=validName(s)?Op::RemoveRecipe:Op::Invalid;plan.name=s;return plan;
    }
    if(before(s,{L"сценарий",L"запустить сценарий",L"workflow",L"run workflow"})) {
        plan.op=validName(s)?Op::Recipe:Op::Invalid;plan.name=s;return plan;
    }
    if(is(s,{L"помодоро",L"помидор",L"pomodoro"})) return {Op::Recipe,{{Op::Focus,1500},{Op::Timer,1500}},L"pomodoro"};
    const auto x=step(s);
    if(valid(x)) return {x.op,{x}};
    if(s.find(L';')!=SV::npos || s.find(L" и ")!=SV::npos || s.find(L" затем ")!=SV::npos ||
       s.find(L" and ")!=SV::npos || s.find(L" then ")!=SV::npos || s.find(L" → ")!=SV::npos) {
        auto steps=sequence(s);
        if(steps.size()>=2 && safeRecipe(steps)) return {Op::Recipe,std::move(steps)};
    }
    if(x.op==Op::Invalid) return {Op::Invalid};
    SV power=s;
    if(before(power,{L"выключить",L"выключение",L"выключи",L"shutdown",L"shut down",L"power off"}) && !power.empty() &&
       !is(power,{L"компьютер",L"пк"}) && (power.find_first_of(L"0123456789;")!=SV::npos ||
           power.starts_with(L"че") || power.starts_with(L"in") || power.find(L" через")!=SV::npos)) return {Op::Invalid};
    return {};
}
bool matchesKind(SV name,Kind kind) {
    const auto dot=name.rfind(L'.');
    if(kind==Kind::Any) return true;
    if(dot==SV::npos) return false;
    const auto x=toLower(std::wstring(name.substr(dot+1)));
    switch(kind) {
    case Kind::Images:return is(x,{L"jpg",L"jpeg",L"png",L"gif",L"webp",L"heif",L"heic",L"avif",L"tif",L"tiff",L"bmp",L"jfif",L"dng",L"jxl"});
    case Kind::Documents:return is(x,{L"doc",L"docx",L"xls",L"xlsx",L"ppt",L"pptx",L"pdf",L"rtf",L"txt",L"md",L"csv",L"odt",L"ods",L"epub"});
    case Kind::Video:return is(x,{L"mp4",L"mkv",L"webm",L"mov",L"avi",L"m4v",L"wmv",L"mpg",L"mpeg"});
    case Kind::Audio:return is(x,{L"mp3",L"m4a",L"ogg",L"opus",L"wav",L"aac",L"alac",L"flac",L"aiff"});
    case Kind::Archive:return is(x,{L"zip",L"rar",L"7z",L"tar",L"gz",L"xz",L"bz2"});
    default:return false;
    }
}
std::wstring duration(int value) {
    std::wstring label;
    auto add=[&](int n,SV unit){if(n>0) {if(!label.empty()) label+=L" ";label+=std::to_wstring(n)+L" "+lang::tr(unit);}};
    add(value/3600,L"ч");add(value/60%60,L"мин");add(value%60,L"с");
    return label;
}
std::wstring describe(const Step& step) {
    const auto v=step.amount;
    const auto level=(step.relative && v>0 ? L"+" : L"")+std::to_wstring(v)+L"%";
    switch(step.op) {
    case Op::Volume:return lang::tr(L"Громкость")+L" "+level;
    case Op::Brightness:return lang::tr(L"Яркость")+L" "+level;
    case Op::Mute:return lang::tr(L"Выключить звук");
    case Op::Unmute:return lang::tr(L"Включить звук");
    case Op::Focus:return v?lang::tr(L"Фокусирование")+L" "+duration(v):lang::tr(L"Выключить фокусирование");
    case Op::Timer:return lang::tr(L"Таймер")+L" "+duration(v);
    case Op::Watch:return lang::tr(L"Секундомер");
    case Op::Move:return lang::trf(L"Перенести окно на экран {0}",{std::to_wstring(v)});
    case Op::Power:return lang::trf(L"Выключить компьютер через {0}",{duration(v)});
    case Op::CancelPower:return lang::tr(L"Отменить выключение");
    case Op::ShowPower:return lang::tr(L"Таймер выключения");
    case Op::ClearShelf:return lang::tr(L"Очистить текущую полку");
    default:return {};
    }
}
std::wstring describe(const std::vector<Step>& steps) {
    std::wstring result;
    for(const auto& s:steps) {if(!result.empty()) result+=L"  ·  ";result+=describe(s);}
    return result;
}
Hint review(const Plan& p,const Snapshot& state) {
    Hint h;
    if(p.steps.empty() || (p.op==Op::Recipe ? !safeRecipe(p.steps) : p.steps.size()!=1 || p.op!=p.steps[0].op)) {
        h.blocked=lang::tr(L"Проверьте параметры команды");return h;
    }
    for(const auto& s:p.steps) {
        if(!valid(s)) {h.blocked=lang::tr(L"Проверьте параметры команды");return h;}
        switch(s.op) {
        case Op::Volume:case Op::Mute:case Op::Unmute:
            if(!state.sound) h.blocked=lang::tr(L"Нет устройства вывода звука");
            else if(s.op==Op::Volume && p.steps.size()==1) h.percent=std::clamp(s.amount+(s.relative?state.volume:0),0,100);
            break;
        case Op::Brightness:
            if(!state.brightness) h.blocked=lang::tr(L"Управление яркостью недоступно");
            else if(p.steps.size()==1) h.percent=std::clamp(s.amount+(s.relative?state.light:0),0,100);
            break;
        case Op::Timer:case Op::Watch:
            if(!state.timer) h.blocked=lang::tr(L"Включите часы в настройках острова");
            else if(s.op==Op::Timer && state.usingTimer) h.blocked=lang::tr(L"Сначала остановите текущий таймер");
            break;
        case Op::Move:
            if(s.amount>int(state.displays.size())) h.blocked=lang::tr(L"Такой экран не подключён");
            else if(!state.canMove) h.blocked=lang::tr(L"Нет окна для переноса");
            else h.detail=state.displays[s.amount-1];
            break;
        case Op::Power:
            if(state.powerLeft) h.blocked=lang::tr(L"Сначала отмените текущее выключение");
            else {h.detail=lang::tr(L"Отмена командой «отменить выключение»");h.confirm=true;}
            break;
        case Op::ShowPower:case Op::CancelPower:
            if(!state.powerLeft) h.blocked=lang::tr(L"Выключение не запланировано");
            else h.detail=lang::trf(L"Осталось {0}",{duration(int((state.powerLeft+999)/1000))});
            break;
        case Op::ClearShelf:
            if(!state.shelf || !state.unpinned) h.blocked=lang::tr(L"Нет незакреплённых элементов");
            else if(state.busy) h.blocked=lang::tr(L"Полка занята");
            else {
                h.confirm=true;
                h.detail=lang::trf(L"«{0}» · уберём {1}. Копии фото и текста удалятся.",{state.shelfName,std::to_wstring(state.unpinned)});
            }
            break;
        default:break;
        }
        if(!h.blocked.empty()) return h;
    }
    if(p.steps.size()>1 || p.op==Op::Recipe) h.detail=describe(p.steps);
    return h;
}
bool sameTargets(const Plan& p,const Snapshot& was,const Snapshot& now) {
    if(!review(p,now).blocked.empty()) return false;
    for(const auto& s:p.steps) {
        if(s.relative && ((s.op==Op::Volume && was.volume!=now.volume) ||
            (s.op==Op::Brightness && was.light!=now.light))) return false;
        if(s.op==Op::Move && (was.windowToken!=now.windowToken || was.displayToken!=now.displayToken ||
            was.displays!=now.displays)) return false;
        if(s.op==Op::ClearShelf && (was.shelfToken!=now.shelfToken || was.unpinned!=now.unpinned)) return false;
    }
    return true;
}
} // namespace tahoe::spot
