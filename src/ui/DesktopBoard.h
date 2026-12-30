#pragma once
#include "core/Config.h"
#include "platform/DesktopFeed.h"
#include "platform/MediaService.h"
#include "platform/IconLoader.h"
#include "render/Surface.h"
#include "ui/MenuModel.h"

namespace tahoe {
class DesktopBoard {
    using W=board::Widget;
    using K=board::Kind;
    using Options=board::Options;
public:
    struct Env {
        Device* dev=nullptr;
        Config* cfg=nullptr;
        HWND app=nullptr;
        MediaService* media=nullptr;
        IconLoader* icons=nullptr;
        std::function<ID3D11Texture2D*(int)> wallpaper;
        std::function<void(std::vector<MenuItem>,POINT)> menu;
        std::function<void(const std::string&,Json)> save;
        std::function<void(const std::wstring&)> settings;
        std::function<void(const board::File&,bool)> file;
        std::function<void(const std::wstring&)> preview,shelf,drag;
        std::function<void()> openFolder;
        std::function<void(POINT)> wallpaperClick;
    };
    void init(Env env){env_=std::move(env);}
    void configure(std::vector<MonitorInfo> monitors,bool constrained=false);
    void stop();
    void service();
    void refreshFiles();
    void wake(){if(running_) setTimer(36);}
    void updateMedia();
    void wallpaperChanged();
    bool iconReady(uint64_t id,const IconImage& image);
    std::vector<MenuItem> menuForDesktop();
    static constexpr UINT_PTR timer=0x78d;
private:
    friend struct DesktopTestPeer;
    enum class Action {None,Stack,File,Back,Next,Prev,Folder,Settings,Mode,Widget,Play,Previous,Forward,LastMonth,NextMonth};
    struct Hit {Action type=Action::None;int index=-1;bool operator==(const Hit&) const=default;};
    struct Host {
        DesktopBoard* owner=nullptr;
        HWND window=nullptr;
        Surface buffer;
        int display=0;
        W widget=W::Count;
        RECT rect{};
        float scale=1;
        bool wide=false,dirty=true,shown=false;
        bool board() const {return widget==W::Count;}
        ULONGLONG covered=0,retryAt=0;
        int failures=0;
        std::vector<board::Stack> groups;
        std::optional<K> expanded;
        int page=0,rootPage=0,month=0;
        board::Layout layout;
        Hit hover{};
        std::wstring selected;
        ULONGLONG doubleUntil=0;
        int wheel=0;
        struct Icon {uint64_t request=0,write=0;bool photo=false;ComPtr<ID2D1Bitmap1> pixels;};
        std::unordered_map<std::wstring,Icon> icons;
        std::vector<std::pair<Hit,RectF>> targets;
    };
    struct Press {
        HWND window=nullptr;
        Hit hit{};
        POINT point{},offset{};
        bool drag=false;
    } press_;
    static LRESULT CALLBACK proc(HWND,UINT,WPARAM,LPARAM);
    LRESULT message(Host&,UINT,WPARAM,LPARAM);
    bool create(Host&);
    void remove(Host&);
    void reset();
    void sync();
    Host* find(HWND h);
    Host* panel(int display);
    bool obscured(Host&);
    void order(Host&);
    void paint(Host&);
    void draw(Host&,ID2D1DeviceContext* d);
    void arrange(Host&);
    void refreshIcons(Host&);
    void dropIcons(Host&);
    void changePage(Host&,int);
    const board::Stack* group(const Host&) const;
    const board::File* entry(const Host&,int) const;
    void invoke(Host&,Hit,POINT);
    Hit hit(const Host&,POINT);
    void pointer(Host&,UINT,POINT,int wheel=0);
    void track(POINT);
    void cancel();
    void context(Host&,Hit,POINT);
    void save(const std::string&,Json);
    void setTimer(UINT ms);
    void subscribe();
    void poll();
    void refresh(W);
    void accept(board::Folder folder);
    Env env_;
    std::vector<std::unique_ptr<Host>> hosts_;
    std::vector<MonitorInfo> monitors_;
    std::vector<board::File> files_;
    board::Job<board::Folder> scan_;
    board::Job<board::Weather> forecast_;
    board::Weather weather_;
    board::Load load_;
    Options options_;
    MediaState media_;
    SYSTEMTIME local_{};
    HWND desk_=nullptr,testForeground_=nullptr;
    ULONG subscription_=0;
    int day_=0,minute_=-1;
    ULONGLONG scanAt_=0,checkAt_=0,weatherAt_=0,loadAt_=0,retry_=0;
    UINT delay_=0;
    uint64_t revision_=0;
    bool running_=false,ready_=false,test_=false,updating_=false;
};
} // namespace tahoe
