#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tahoe::spot {
enum class Op {
    None, Volume, Brightness, Focus, Timer, Watch, Move, Mute, Unmute, ClearShelf,
    Power, CancelPower, ShowPower, Recipe, SaveRecipe, RemoveRecipe, Recipes, Help, History,
    ClearHistory, LastDownloads, Files, Tag, Invalid
};
enum class Kind {Any, Images, Video, Documents, Archive, Audio};
enum class When {Recent, Today, Yesterday, Week};
struct Step {
    Op op=Op::None;
    int amount=0;
    bool relative=false;
    bool operator==(const Step&) const =default;
};
struct Plan {
    Op op=Op::None;
    std::vector<Step> steps;
    std::wstring name;  // custom shortcut, tag or file name filter
    Kind kind=Kind::Any;
    When when=When::Recent;
    bool downloads=false;
    bool isSearch() const {return op==Op::LastDownloads || op==Op::Files || op==Op::Tag;}
    bool destructive() const {return op==Op::Power || op==Op::ClearShelf || op==Op::RemoveRecipe;}
    bool operator==(const Plan&) const = default;
};
struct Recipe {
    std::wstring name;
    std::vector<Step> steps;
};
inline constexpr unsigned maxRecipes=24,maxSteps=4,maxHistory=20;
std::wstring normalized(std::wstring_view text);
Plan parse(std::wstring_view text);
bool validName(std::wstring_view name);
bool valid(const Step& step);
bool safeRecipe(const std::vector<Step>& steps);
bool matchesKind(std::wstring_view filename,Kind kind);
std::wstring duration(int seconds);
std::wstring describe(const Step& step);
std::wstring describe(const std::vector<Step>& steps);
struct Snapshot {
    bool sound=false,brightness=false,timer=false,shelf=false,usingTimer=false,busy=false,canMove=false;
    int volume=0,light=0;
    uint64_t shelfToken=0,windowToken=0,displayToken=0;
    unsigned unpinned=0;
    std::wstring shelfName;
    std::vector<std::wstring> displays;
    uint64_t powerLeft=0;
};
struct Hint {
    std::wstring blocked,detail;
    int percent=-1;
    bool confirm=false;
};
Hint review(const Plan& p,const Snapshot& state);
bool sameTargets(const Plan& p,const Snapshot& shown,const Snapshot& actual);
struct Countdown {
    uint64_t due=0;
    void cancel(){due=0;}
    bool start(int seconds,uint64_t now) {
        if(due || seconds<1 || seconds>86400 || now>UINT64_MAX-uint64_t(seconds)*1000) return false;
        due=now+uint64_t(seconds)*1000;return true;
    }
    uint64_t remaining(uint64_t now) const {return now<due ? due-now : 0;}
    bool consume(uint64_t now) {if(!due || now<due) return false;cancel();return true;}
};
} // namespace tahoe::spot
