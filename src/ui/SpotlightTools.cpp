#include "ui/Spotlight.h"
#include "core/Lang.h"
#include "core/Paths.h"
#include "platform/ShellOps.h"
#include <cmath>

namespace tahoe {
namespace {
using Op=spot::Op;
using Plan=spot::Plan;
const char* icon(Op op) {
    switch(op) {
    case Op::Volume:case Op::Unmute:return "speaker.wave.3.fill";
    case Op::Mute:return "speaker.slash.fill";
    case Op::Brightness:return "sun.max.fill";
    case Op::Focus:return "moon.fill";
    case Op::Timer:return "timer";
    case Op::Watch:return "stopwatch";
    case Op::Power:case Op::CancelPower:case Op::ShowPower:return "power";
    case Op::Move:return "display";
    case Op::SaveRecipe:return "plus";
    case Op::ClearShelf:case Op::ClearHistory:case Op::RemoveRecipe:return "trash";
    case Op::Recipe:return "bolt.fill";
    default:return "magnifyingglass";
    }
}
bool workflow(std::wstring_view s) {
    return s.starts_with(L"сценарий ") || s.starts_with(L"workflow ") || s.starts_with(L"запустить сценарий ") || s.starts_with(L"run workflow ");
}
}
std::pair<RECT,float> Spotlight::fitPanel(const MonitorInfo& monitor,float scale,float width,float height,float top) {
    const auto area=IsRectEmpty(&monitor.work)?monitor.rect:monitor.work;
    const float w=float(std::max(1L,area.right-area.left)),h=float(std::max(1L,area.bottom-area.top));
    const float actual=std::max(.01f,std::min({scale,w/(width+24),h/(height+28)}));
    const LONG sw=std::max(1L,LONG(std::ceil(width*actual))),sh=std::max(1L,LONG(std::ceil(height*actual)));
    const LONG y=monitor.rect.top+std::lround((monitor.rect.bottom-monitor.rect.top)*top);
    const LONG pad=std::lround(actual*10);
    const LONG originX=area.left+(area.right-area.left-sw)/2;
    const LONG originY=std::clamp(y,area.top+pad,std::max(area.top+pad,area.bottom-sh-pad));
    return {{originX,originY,originX+sw,originY+sh},actual};
}
void Spotlight::abortLocal() {
    if(inputWindow()) KillTimer(inputWindow(),kPowerStatusTimer);
    if(cancel_) cancel_->store(true);
    cancel_.reset();
    localQueries_.discard();
    ++token_;
    dragLevel_=-1;
    offers_.clear();
    confirm_.clear();confirmButton_=previewPressed_=false;pressedResult_.clear();contextPressed_.clear();
}
void Spotlight::startTools(const std::wstring& storage) {
    if(!notify_ || storage.empty() || !storage_.empty()) return;
    storage_=storage;
    loading_=stateJobs_.submit(notify_,WM_APP_SPOT_QUERY,[storage](LocalResult& out){
        out.kind=LocalResult::Loaded;
        try {out.success=spot::loadRecipes(storage,out.recipes);} catch(...) {out.success=false;}
    },8);
    if(!loading_) protectedStorage_=true;
}
void Spotlight::stopTools() {
    abortLocal();
    tagMenu_={};
    localQueries_.close();
    stateJobs_.wait(std::chrono::milliseconds(1250));
    stateJobs_.close();
}
void Spotlight::clearPrivate() {
    abortLocal();
    ++menuToken_;
    tagMenu_={};
    discardClips();mathHistory_.clear();edit_.set(L"");query_.clear();filter_.clear();
    cells_.clear();sections_.clear();chips_.clear();modeFiles_.clear();
    quick_.clear();results_.clear();files_.clear();allResults_.clear();fileGen_=modeFileGen_=0;
    recent_.reset();recentAt_=0;++recentGen_;recentJobs_.discard();
    textCache_.clear();trimIcons(0,0);iconSrc_.clear();
    if(search_) search_->requestFiles({});
}
void Spotlight::syncTools() {
    if(!env_.cfg->theme().spotlight.activityHistory || !env_.cfg->theme().spotlightResults.calc) mathHistory_.clear();
    if(isOpen() && mode_==Mode::Search) refreshQuery();
}
void Spotlight::refreshQuery() {
    if(!isOpen() || mode_!=Mode::Search) return;
    setQuery(query_);
    updateButtons();
}
void Spotlight::toolsReady() {
    while(auto value=stateJobs_.take()) {
        switch(value->kind) {
        case LocalResult::Loaded:
            loading_=false;protectedStorage_=!value->success;
            if(value->success) recipes_=std::move(value->recipes);
            if(const auto op=spot::parse(query_).op;op==Op::Recipes || op==Op::Recipe || op==Op::SaveRecipe || op==Op::RemoveRecipe) refreshQuery();
            break;
        case LocalResult::Saved:
            saving_=false;
            if(value->success) recipes_=std::move(value->recipes);
            if(feedback) feedback(lang::tr(value->success?L"Сценарии обновлены":L"Сохранить сценарий не удалось"));
            if(isOpen() && mode_==Mode::Search) refreshQuery();
            break;
        case LocalResult::Tagged:
            if(feedback) feedback(lang::tr(value->success?L"Теги обновлены":L"Изменить теги не удалось"));
            if(spot::parse(query_).op==Op::Tag) refreshQuery();
            break;
        case LocalResult::Inspected:
            if(value->token==menuToken_ && isOpen() && tagMenu_) tagItems(value->path,value->tags);
            break;
        default:break;
        }
    }
    while(auto value=localQueries_.take()) {
        if(value->token!=token_ || !isOpen() || mode_!=Mode::Search || !cancel_ || cancel_->load()) continue;
        files_=std::move(value->found.files);quick_.clear();offers_.clear();
        std::erase_if(files_,[&](const auto& item){return !wanted(item);});
        if(files_.empty()) {
            bool tags=spot::parse(query_).op==Op::Tag;
            const auto message=value->found.unavailable?L"Теги недоступны":value->found.limited?L"Не удалось проверить все папки":L"Ничего не найдено";
            const auto tip=tags?L"Добавьте тег через меню файла в Spotlight":L"Учитывается дата изменения файла на этом компьютере";
            addSuggestion(lang::tr(message),lang::tr(tip),"magnifyingglass",{{},{},true});
        } else if(value->found.limited) {
            addSuggestion(lang::tr(L"Показана часть результатов"),lang::tr(L"Не удалось проверить все папки"),"clock",{{},{},true});
            quick_.front().score=-1;
        }
        rebuild();
    }
}
void Spotlight::addSuggestion(std::wstring title,std::wstring subtitle,std::string symbol,Suggestion value) {
    SearchItem item;
    item.kind=SearchItem::Kind::Action;item.system=true;
    item.title=std::move(title);item.subtitle=std::move(subtitle);item.symbol=std::move(symbol);
    item.detail=L"Действие";
    item.target=L"spot:"+std::to_wstring(token_)+L"-"+std::to_wstring(offers_.size());
    item.score=2500.-double(offers_.size());
    offers_.emplace(item.target,std::move(value));
    quick_.push_back(std::move(item));
}
void Spotlight::command(Plan p) {
    Suggestion offer;
    std::wstring title,sub,blocked;
    const auto op=p.op;
    auto same=[&](const spot::Recipe& r){return r.name==p.name;};
    const auto it=std::find_if(recipes_.begin(),recipes_.end(),same);
    const bool stored=op==Op::SaveRecipe || op==Op::RemoveRecipe || (op==Op::Recipe && p.steps.empty());
    if(stored && (loading_ || saving_ || protectedStorage_ || storage_.empty())) blocked=lang::tr(loading_ || saving_?L"Обновление сценариев…":L"Сценарии недоступны");
    else if(op==Op::SaveRecipe) {
        if(it!=recipes_.end()) blocked=lang::tr(L"Это имя уже занято");
        else if(recipes_.size()>=spot::maxRecipes) blocked=lang::tr(L"Достигнут лимит сценариев");
        title=lang::trf(L"Сохранить «{0}»",{p.name});sub=spot::describe(p.steps);
    } else if(op==Op::RemoveRecipe || (op==Op::Recipe && p.steps.empty())) {
        if(it==recipes_.end()) blocked=lang::tr(L"Сценарий не найден");
        else if(op==Op::RemoveRecipe) {
            title=lang::trf(L"Удалить «{0}»",{p.name});sub=spot::describe(it->steps);offer.confirm=true;
        } else p.steps=it->steps;
    }
    if(op==Op::ClearHistory) {
        title=lang::tr(L"Очистить историю вычислений");
        if(mathHistory_.empty()) blocked=lang::tr(L"История пуста");
        offer.confirm=true;
    } else if(op==Op::Invalid) {
        blocked=lang::tr(L"Проверьте параметры команды");
        title=lang::tr(L"Команда не распознана");
    } else if(!p.steps.empty() && op!=Op::SaveRecipe) {
        if(op==Op::Recipe) title=p.name.empty()?lang::tr(L"Выполнить по порядку"):p.name;
        else title=spot::describe(p.steps.front());
        if(context) offer.snapshot=context();
        auto hint=spot::review(p,offer.snapshot);
        if(!hint.blocked.empty()) blocked=hint.blocked;
        offer.percent=hint.percent;offer.confirm=hint.confirm;
        sub=hint.detail;
        if(offer.percent>=0) {
            const auto before=op==Op::Brightness?offer.snapshot.light:offer.snapshot.volume;
            sub=std::to_wstring(before)+L"%   →   "+std::to_wstring(offer.percent)+L"%";
        }
        if(op==Op::ShowPower && blocked.empty()) {title=sub;sub=lang::tr(L"Отменить выключение");p.op=Op::CancelPower;p.steps={{Op::CancelPower}};}
    }
    if(title.empty()) title=p.name.empty()?lang::tr(L"Сценарии"):p.name;
    if(!blocked.empty()) {sub=blocked;offer.disabled=true;offer.confirm=false;}
    else if(sub.empty()) sub=lang::tr(L"Нажмите Enter для выполнения");
    if(p.op==Op::CancelPower && !offer.disabled && inputWindow()) SetTimer(inputWindow(),kPowerStatusTimer,1000,nullptr);
    offer.plan=std::move(p);
    addSuggestion(std::move(title),std::move(sub),icon(op),std::move(offer));
}
bool Spotlight::localQuery() {
    abortLocal();
    quick_.clear();files_.clear();
    const auto& t=env_.cfg->theme().spotlight;
    const auto& active=env_.cfg->theme().spotlightResults;
    auto q=spot::parse(query_);
    if(q.op==Op::None) {
        if(query_.empty() && context && context().powerLeft) {command({Op::ShowPower,{{Op::ShowPower}}});return true;}
        return false;
    }
    if(q.isSearch()) {
        if(!t.smartFiles || (!active.files && !(active.folders && q.op==Op::Tag))) return false;
        spot::QueryContext run=fixture_;
        run.storage=storage_;
        const auto flag=cancel_=std::make_shared<std::atomic<bool>>(false);
        const auto id=token_;
        bool ok=(!testMode() || run.isolated) && notify_ && localQueries_.submit(notify_,WM_APP_SPOT_QUERY,
            [q,run=std::move(run),flag,id](LocalResult& out) mutable {
                out.kind=LocalResult::Query;out.token=id;
                // Let keystrokes settle before opening a directory.
                for(int i=0;i<8;++i) {if(flag->load()) return;Sleep(10);}
                try {out.found=spot::find(q,std::move(run),[&]{return flag->load();});} catch(...) {out.found.limited=true;}
            });
        addSuggestion(lang::tr(ok?L"Ищу на этом компьютере…":L"Локальный поиск недоступен"),
                      lang::tr(q.op==Op::Tag?L"Теги":L"По дате изменения"),q.op==Op::Tag?"tag":"magnifyingglass",{{},{},true});
        return true;
    }
    if(q.op==Op::History || q.op==Op::ClearHistory) {
        if(!active.calc || !t.activityHistory) return false;
        if(q.op==Op::ClearHistory) command(q);
        else {
            for(auto& old:mathHistory_) quick_.push_back(old);
            if(quick_.empty()) addSuggestion(lang::tr(L"История пуста"),lang::tr(L"Выберите результат вычисления, чтобы он появился здесь"),"clock",{{},{},true});
            else {
                command({Op::ClearHistory});
                quick_.back().score=-10;
            }
        }
        return true;
    }
    if((!active.actions || !t.commands) && q.op!=Op::CancelPower && q.op!=Op::ShowPower) return false;
    auto example=[&](const wchar_t* sample,const wchar_t* info,const char* glyph) {
        auto input=lang::tr(sample);
        addSuggestion(input,lang::tr(info),glyph,{{},input});
    };
    auto workflowSamples=[&] {
        example(L"запомнить работа = фокус 25 мин и громкость 30%",L"Измените имя и действия, затем нажмите Enter","plus");
        example(L"помодоро",L"Фокусирование и таймер на 25 минут","timer");
        example(L"фокус 1 час и громкость 15%",L"Выполнить несколько действий одним запросом","bolt.fill");
    };
    if(q.op==Op::Help) {
        example(L"громкость 35%",L"Изменить громкость. Можно ввести +10 или −10","speaker.wave.3.fill");
        example(L"яркость 60%",L"Установить яркость поддерживаемого экрана","sun.max.fill");
        example(L"таймер 12 мин",L"Запустить таймер в острове","timer");
        example(L"фокус 30 мин",L"Приглушить уведомления TahoeShell","moon.fill");
        example(L"перенести окно на 2 монитор",L"Переместить предыдущее активное окно","display");
        if(t.smartFiles && active.files) {
            example(L"фото вчера",L"По дате изменения","photo");
            example(L"последние загрузки",L"Недавно изменённые файлы в Загрузках","arrow.down.circle");
            example(L"#работа",L"Добавьте тег через меню файла в Spotlight","tag");
        }
        if(active.calc && t.activityHistory) example(L"история вычислений",L"Последние выбранные результаты","clock");
        example(L"сценарии",L"Создание и запуск быстрых команд","bolt.fill");
        example(L"очистить полку",L"Потребуется подтверждение","trash");
        example(L"выключить через 30 мин",L"Потребуется подтверждение","power");
        example(L"отменить выключение",L"Отменить таймер выключения TahoeShell","power");
    } else if(q.op==Op::Recipes || (q.op==Op::Recipe && q.steps.empty() && workflow(spot::normalized(query_)) &&
              std::none_of(recipes_.begin(),recipes_.end(),[&](const auto& r){return q.name==r.name;}))) {
        bool added=false;
        for(const auto& recipe:recipes_) if(q.name.empty() || recipe.name.starts_with(q.name)) {
            command({Op::Recipe,recipe.steps,recipe.name});
            added=true;
        }
        if(q.op==Op::Recipes) {
            workflowSamples();
            if(!recipes_.empty()) {
                auto input=lang::tr(L"удалить сценарий")+L" "+recipes_.front().name;
                addSuggestion(input,lang::tr(L"Введите имя сценария для удаления"),"trash",{{},input});
            }
        } else if(!added) command(q);
    } else command(q);
    return true;
}
void Spotlight::commitRecipe(const Plan& p) {
    if(saving_ || loading_ || protectedStorage_ || storage_.empty()) return;
    auto next=recipes_;
    auto n=std::erase_if(next,[&](const auto& r){return r.name==p.name;});
    if(p.op==Op::SaveRecipe) {
        if(n || !spot::validName(p.name) || !spot::safeRecipe(p.steps) || next.size()>=spot::maxRecipes) return;
        next.push_back({p.name,p.steps});
    } else if(p.op!=Op::RemoveRecipe || n!=1) return;
    saving_=stateJobs_.submit(notify_,WM_APP_SPOT_QUERY,[path=storage_,next=std::move(next)](LocalResult& out) mutable {
        out.kind=LocalResult::Saved;
        try {out.success=spot::writeRecipes(path,next);} catch(...) {out.success=false;}
        out.recipes=std::move(next);
    },8);
    if(!saving_ && feedback) feedback(lang::tr(L"Сохранить сценарий не удалось"));
    if(saving_) {edit_.set(L"");query_.clear();hide(true);}
}
void Spotlight::accept(const std::wstring& key,bool explicitConfirmation) {
    const auto it=offers_.find(key);
    if(it==offers_.end() || it->second.disabled) return;
    auto value=it->second;
    if(!value.text.empty()) {
        edit_.set(value.text);typed();setQuery(value.text);return;
    }
    const auto& p=value.plan;
    if(value.confirm) {
        if(!explicitConfirmation || key!=confirm_) {
            confirm_=key;confirmButton_=false;invalidate();return;
        }
        confirm_.clear();confirmButton_=false;
    }
    if(p.op==Op::ClearHistory) {mathHistory_.clear();refreshQuery();return;}
    if(p.op==Op::SaveRecipe || p.op==Op::RemoveRecipe) {commitRecipe(p);return;}
    if(!perform || !context || !spot::sameTargets(p,value.snapshot,context())) {refreshQuery();return;}
    auto fn=perform;
    edit_.set(L"");query_.clear();
    hide(true);
    if(!fn(p,value.snapshot) && feedback) feedback(lang::tr(L"Команду выполнить не удалось"));
}
void Spotlight::trackMath(const SearchItem& item) {
    if(item.kind!=SearchItem::Kind::Calc || item.target.empty() || !env_.cfg->theme().spotlight.activityHistory ||
       !env_.cfg->theme().spotlightResults.calc || item.subtitle.size()>512) return;
    std::erase_if(mathHistory_,[&](const auto& it){return it.target==item.target && it.subtitle==item.subtitle;});
    mathHistory_.insert(mathHistory_.begin(),item);
    if(mathHistory_.size()>spot::maxHistory) mathHistory_.resize(spot::maxHistory);
    for(size_t i=0;i<mathHistory_.size();++i) mathHistory_[i].score=1000.-i;
}
void Spotlight::requestTags(const std::wstring& path,int index) {
    if(storage_.empty() || !notify_ || (testMode() && !fixture_.isolated)) return;
    if(!stateJobs_.submit(notify_,WM_APP_SPOT_QUERY,[root=storage_,path,index,id=menuToken_](LocalResult& out) {
        filetags::Records rows;
        out.path=path;out.token=id;
        if(index>=-1) {
            out.kind=LocalResult::Tagged;
            out.success=filetags::update(root,path,index,rows);
        } else {
            out.kind=LocalResult::Inspected;
            out.success=filetags::read(root,rows) && filetags::local(path);
            if(out.success) out.tags=filetags::mask(rows,path);
            else out.tags=UINT_MAX;
        }
    },8)) {
        if(index< -1) tagItems(path,UINT_MAX);
        else if(feedback) feedback(lang::tr(L"Изменить теги не удалось"));
    }
}
void Spotlight::tagItems(const std::wstring& path,unsigned mask) {
    auto give=std::move(tagMenu_);
    if(!give) return;
    std::vector<MenuItem> items;
    if(mask==UINT_MAX) {give({MenuItem::section(L"Теги недоступны")});return;}
    for(unsigned i=0;i<std::size(filetags::palette);++i) {
        const auto& t=filetags::palette[i];
        MenuItem o;o.title=t.label;o.checked=(mask&(1u<<i))!=0;
        o.dotColor=Color{float(t.color>>16)/255.f,float((t.color>>8)&255)/255.f,float(t.color&255)/255.f,1.f};
        o.action=[this,path,i]{requestTags(path,int(i));};
        items.push_back(std::move(o));
    }
    items.push_back(MenuItem::sep());
    MenuItem clear;clear.title=L"Снять все теги";clear.enabled=mask!=0;
    clear.action=[this,path]{requestTags(path,-1);};items.push_back(std::move(clear));
    give(std::move(items));
}
void Spotlight::preview(const SearchItem& item) {
    const auto path=locationOf(item);
    if(!onPreview || path.empty() || !env_.cfg->theme().spotlight.resultTools) return;
    hide(true);onPreview(path);
}
void Spotlight::addFileTools(std::vector<MenuItem>& items,const SearchItem& item) {
    if(!env_.cfg->theme().spotlight.resultTools) return;
    const auto path=locationOf(item);
    if(path.empty() || (!onPreview && !onShelf && storage_.empty())) return;
    ++menuToken_;tagMenu_={};
    items.push_back(MenuItem::sep());
    if(onPreview) {
        MenuItem look;look.title=L"Быстрый просмотр";look.icon="eye";look.shortcut=L"F3";
        look.action=[this,item]{preview(item);};
        items.push_back(std::move(look));
    }
    if(onShelf && env_.cfg->theme().island.enabled && env_.cfg->theme().island.shelf) {
        MenuItem keep;keep.title=L"Добавить на полку";keep.icon="tray.and.arrow.down";keep.shortcut=L"Ctrl+S";
        keep.action=[this,path]{hide(true);onShelf(path);};
        items.push_back(std::move(keep));
    }
    if(!storage_.empty() && path.size()>3 && path[1]==L':') {
        MenuItem tags;tags.title=L"Теги";tags.icon="tag";
        tags.populateAsync=[this,path,serial=menuToken_](auto deliver) {
            if(serial!=menuToken_) return;
            tagMenu_=std::move(deliver);requestTags(path,-2);
        };
        items.push_back(std::move(tags));
    }
}
RectF Spotlight::confirmButton(const RectF& panel,int row) const {
    const auto& t=env_.cfg->theme().spotlight;
    const auto y=panel.y+resultsTop()+pt(t.rowHeight)*(row+.5f)-scroll_.value();
    return {panel.right()-pt(176),y-pt(19),pt(146),pt(38)};
}
void Spotlight::onCaptureLost() {
    if(dragLevel_>=0 || confirmButton_) invalidate();
    dragLevel_=-1;
    selectingText_=confirmButton_=previewPressed_=false;
    pressedResult_.clear();contextPressed_.clear();
    pressButton_=pressCell_=copyPressed_=-1;
    pressMenu_=pressEnable_=false;
}
RectF Spotlight::levelTrack(const RectF& panel,int index) const {
    const auto& t=env_.cfg->theme().spotlight;
    const auto y=panel.y+resultsTop()+pt(t.rowHeight)*(index+.5f)-scroll_.value();
    return {panel.right()-pt(t.selectionInsetRight+t.scroller+136),y-pt(3),pt(130),pt(6)};
}
bool Spotlight::changeLevel(UINT msg,POINT p) {
    if(dragLevel_<0 && msg!=WM_LBUTTONDOWN) return false;
    if(msg!=WM_LBUTTONDOWN && msg!=WM_MOUSEMOVE && msg!=WM_LBUTTONUP) {
        if(msg==WM_RBUTTONDOWN || msg==WM_MOUSELEAVE) onCaptureLost();
        return true;
    }
    const auto r=panelRect(1);
    const int i=msg==WM_LBUTTONDOWN?rowAt(p):sel_;
    if(i<0 || i>=int(results_.size())) return false;
    const auto& key=results_[i].target;
    auto it=offers_.find(key);
    if(it==offers_.end() || it->second.disabled || it->second.percent<0) return false;
    const auto line=levelTrack(r,i);
    const bool nearX=p.x>=line.x-pt(11) && p.x<=line.right()+pt(11);
    if(msg==WM_LBUTTONDOWN) {
        if(!nearX || std::abs(line.cy()-p.y)>pt(16)) return false;
        pressedResult_=key;sel_=i;
    }
    if(key!=pressedResult_) {onCaptureLost();return true;}
    dragLevel_=int(std::lround(100*std::clamp((p.x-line.x)/std::max(1.f,line.w),0.f,1.f)));
    invalidate();
    if(msg==WM_LBUTTONUP) {
        const bool inside=p.x>=line.x-pt(32) && p.x<=line.right()+pt(32) && std::abs(p.y-line.cy())<=pt(26);
        const auto value=dragLevel_;
        const auto op=it->second.plan.op;
        onCaptureLost();
        if(inside && (op==Op::Volume || op==Op::Brightness)) {
            std::wstring input=op==Op::Volume?lang::tr(L"Громкость"):lang::tr(L"Яркость");
            setQuery(input+L" "+std::to_wstring(value)+L"%");
            if(!results_.empty() && offers_.contains(results_[0].target)) launch(0);
        }
    }
    return true;
}
bool Spotlight::dragLabels(const SearchItem& item,std::wstring& title,std::wstring& subtitle) const {
    if(dragLevel_<0 || pressedResult_!=item.target) return false;
    auto it=offers_.find(item.target);
    if(it==offers_.end()) return false;
    auto op=it->second.plan.op;
    title=spot::describe(spot::Step{op,dragLevel_});
    auto first=op==Op::Volume?it->second.snapshot.volume:it->second.snapshot.light;
    subtitle=std::to_wstring(first)+L"%   →   "+std::to_wstring(dragLevel_)+L"%";
    return true;
}
RectF Spotlight::previewButton(const RectF& panel,int row) const {
    const auto& t=env_.cfg->theme().spotlight;
    const auto y=panel.y+resultsTop()+pt(t.rowHeight)*(row+.5f)-scroll_.value();
    return {panel.right()-pt(t.selectionInsetRight+t.scroller+130),y-pt(12),pt(128),pt(24)};
}
bool Spotlight::previewAt(POINT p,int row) const {
    return row==sel_ && row>=0 && row<int(results_.size()) && onPreview && env_.cfg->theme().spotlight.resultTools &&
        !locationOf(results_[row]).empty() && previewButton(panelRect(1),row).contains(float(p.x),float(p.y));
}
float Spotlight::drawTools(ID2D1DeviceContext* d,const RectF& r,size_t i,float cy,float right,float a) {
    const auto& pal=env_.cfg->palette();
    const auto& item=results_[i];
    const auto key=offers_.find(item.target);
    const bool selected=int(i)==sel_;
    auto fill=[&](RectF b,D2D1_COLOR_F color) {
        if(b.w<.5f) return;
        blend(d,false);
        const auto radius=.5f*std::min(b.w,b.h);
        brush_->SetColor(color);
        d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b.x,b.y,b.right(),b.bottom()),radius,radius),brush_.Get());
    };
    const auto muted=D2D1::ColorF(pal.label.r,pal.label.g,pal.label.b,a*.1f);
    const auto blue=D2D1::ColorF(.06f,.52f,1.f,a);
    if(key!=offers_.end()) {
        const auto& offer=key->second;
        if(offer.percent>=0 && !offer.disabled) {
            auto line=levelTrack(r,int(i));
            fill(line,muted);
            auto value=line;
            const int amount=dragLevel_>=0 && item.target==pressedResult_?dragLevel_:offer.percent;
            value.w*=amount/100.f;
            fill(value,blue);
            const auto cx=line.x+value.w;
            const auto knob=D2D1::Point2F(cx,cy);
            brush_->SetColor(D2D1::ColorF(0.f,0.f,0.f,a*.13f));
            d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx,cy+pt(1)),pt(7.3f),pt(7.3f)),brush_.Get());
            brush_->SetColor(D2D1::ColorF(1.f,1.f,1.f,a));
            d->FillEllipse(D2D1::Ellipse(knob,pt(7),pt(7)),brush_.Get());
            return line.x-pt(18);
        }
        if(offer.confirm && confirm_==item.target) {
            const auto b=confirmButton(r,int(i));
            fill(b,D2D1::ColorF(.82f,.15f,.16f,a*(confirmButton_?.72f:.95f)));
            textMid(d,lang::tr(L"Подтвердить"),13,DWRITE_FONT_WEIGHT_SEMI_BOLD,b.x,cy-pt(7),b.w,
                    Ink{D2D1::ColorF(1.f,1.f,1.f,a),false},TextAlign::Center,true);
            textMid(d,L"Ctrl+Enter",11,DWRITE_FONT_WEIGHT_REGULAR,b.x,cy+pt(8),b.w,
                    Ink{D2D1::ColorF(1.f,1.f,1.f,a*.89f),false},TextAlign::Center,true);
            return b.x-pt(12);
        }
        if(!selected || offer.disabled) return right;
    } else if(!selected || (item.kind!=SearchItem::Kind::Calc && (!onPreview || !env_.cfg->theme().spotlight.resultTools ||
        locationOf(item).empty()))) return right;
    std::wstring label;
    if(key!=offers_.end()) label=key->second.confirm?lang::tr(L"Проверить"):key->second.text.empty()?L"Enter":lang::tr(L"Подставить");
    else if(item.kind==SearchItem::Kind::Calc) label=lang::tr(L"Скопировать");
    else label=lang::tr(L"Просмотр · F3");
    auto font=design().font(12,scale(),DWRITE_FONT_WEIGHT_MEDIUM);
    const auto w=std::ceil(design().measureRaw(font,label))+pt(20);
    const RectF b=key==offers_.end() && item.kind!=SearchItem::Kind::Calc?previewButton(r,int(i)):
                  RectF{right-w-pt(2),cy-pt(12),w,pt(24)};
    fill(b,muted);
    textMid(d,label,12,DWRITE_FONT_WEIGHT_MEDIUM,b.x,cy,b.w,ink(pal.label,a*.79f),TextAlign::Center,true);
    return b.x-pt(10);
}
} // namespace tahoe
