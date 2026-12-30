#pragma once
#include "core/Config.h"
#include "core/MissionLayout.h"
#include "render/Device.h"
#include "platform/IconLoader.h"
#include <dwmapi.h>

namespace tahoe {
class MissionControl {
    using Key=overview::Key;
    using Button=overview::Button;
    using Zone=overview::Zone;
    using Hit=overview::Hit;
    using Source=overview::Source;
public:
    struct Command {
        Button action=Button::None;
        Source source;
        int screen=-1;
        Zone zone=Zone::None;
    };
    struct Env {
        Device* dev=nullptr;
        Config* cfg=nullptr;
        IconLoader* icons=nullptr;
        std::function<std::vector<Source>()> list;
        std::function<bool(const Command&)> perform;
        std::function<bool(Button)> available;
        std::function<void()> request;
        std::function<void(bool)> onOpen;
    };
    void init(Env env){env_=std::move(env);}
    bool open(std::vector<MonitorInfo> monitors,int active,HWND previous);
    void reset();
    void cancel(bool restore=true);
    void changed();
    bool tick(double dt);
    void render();
    bool isOpen() const {return open_;}
    bool needsRender() const {return open_ && dirty_;}
    bool owns(HWND h) const;
    void refreshPreferences();
    bool iconReady(uint64_t id,const IconImage& image);

private:
    friend struct MissionTestPeer;
    struct Live {
        HTHUMBNAIL thumb=nullptr;
        SIZE natural{};
        RECT last{};
        int alpha=-1;
        Live()=default;
        Live(const Live&)=delete;
        ~Live(){if(thumb) DwmUnregisterThumbnail(thumb);}
    };
    struct Icon {uint64_t request=0;ComPtr<ID2D1Bitmap> bitmap;};
    struct Page {
        MissionControl* owner=nullptr;
        HWND hwnd=nullptr;
        int slot=0,screen=0;
        overview::Layout layout;
        std::vector<overview::Group> groups;
        ComPtr<ID2D1HwndRenderTarget> target;
        ComPtr<ID2D1SolidColorBrush> brush;
        std::unordered_map<Key,std::unique_ptr<Live>> thumbs;
        std::unordered_map<std::wstring,ComPtr<IDWriteTextLayout>> text;
        std::unordered_map<std::wstring,Icon> icons;
        int opacity=-1;
        bool dirty=true;
    };
    struct Drag {
        Key id=0;
        int target=-1;
        Zone zone=Zone::None;
        POINT screen{};
    };
    static LRESULT CALLBACK windowProc(HWND,UINT,WPARAM,LPARAM);
    LRESULT message(Page&,UINT,WPARAM,LPARAM);
    void invalidate(int slot=-1);
    bool create(Page& page);
    bool canvas(Page& page);
    void release();
    void end();
    void closeWith(Command command,bool restore);
    bool execute(const Command& command);
    void feedback(std::wstring text);
    void rebuild(bool keep,bool reload);
    void relayout(Page& p,int page);
    void refreshThumbs(Page& p);
    void positionThumbs(Page& p,float intro);
    void paint(Page& p,ID2D1RenderTarget* target,float progress,bool snapshot=false);
    void choose(Hit what);
    void select(int slot,int cell);
    void goPage(int slot,int delta);
    void focusScreen(int screen);
    void back();
    void key(UINT vk,bool ctrl,bool shift,bool repeat);
    void type(wchar_t c);
    int atScreen(POINT p) const;
    Hit hit(POINT screen) const;
    Hit cellAt(int page,int i) const;
    const Source* find(Key key) const;
    bool multiple(const Hit& what) const;
    bool canClose(const Hit& what) const;
    void pointer(UINT msg,POINT screen,int wheel=0);
    void dropAt(POINT screen);
    void clearDrag();
    void syncSelection(Key id);
    void move(const Hit& hit,int screen,Zone zone);
    Env env_;
    Theme::Mission preferences_;
    std::vector<std::unique_ptr<Page>> pages_;
    std::vector<MonitorInfo> monitors_;
    std::vector<Source> windows_;
    overview::Filter filter_;
    Hit selection_,hover_,pressed_;
    POINT pressPoint_{},lastPoint_{LONG_MIN,LONG_MIN};
    Drag drag_;
    int focus_=0,wheel_=0;
    std::wstring status_;
    double t_=0,notice_=0,refresh_=0,focusTime_=0;
    ULONGLONG closeAfter_=0;
    HWND previous_=nullptr;
    DWORD previousPid_=0;
    Command pending_;
    bool open_=false,closing_=false,dirty_=false,shown_=false,animate_=true,restore_=false;
    bool test_=false,refreshPending_=false,searchFocus_=false,rebuilding_=false;
};
} // namespace tahoe
