#pragma once
#include "platform/InputHooks.h"
#include "ui/MenuController.h"
#include "ui/Dock.h"
#include "settings/PrefsWindow.h"

// Exercises the actual low-level-event dispatcher using in-memory packets and
// a private message target. No input is dispatched to the desktop, no hook is
// installed and every real command in the Dock menu is replaced before use.
namespace tahoe::prefs {
struct PointerTestPeer {
    static void open(MenuController& menu,const MonitorInfo& monitor,std::string& result,
                     PrefsWindow& panel,POINT point) {
        panel.monitor_=monitor;
        panel.env_.menus=&menu;
        panel.popupMenu({{"a",L"Стандартная"},{"b",L"В глубину"},{"c",L"Кинескоп"}},"a",
                        [&result](auto key){result=key;},point);
        menu.armPressRelease(point);
    }
};
}
namespace tahoe {
struct PointerTestPeer {
    static void run(Device& dev,Config& cfg) {
        design().init(&dev,&cfg);
        auto& hooks=InputHooks::get();
        check(!hooks.target_ && !hooks.threadId_ && !hooks.mouse_ && !hooks.key_,"no system hooks or live target");
        auto sink=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"STATIC",L"",WS_POPUP,
                                 0,0,1,1,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
        check(sink!=nullptr,"private menu sink");
        hooks.target_=sink;
        GlassRenderer glass;
        check(glass.init(dev,L""),"menu renderer");
        MenuController menu;
        menu.init({&dev,&cfg,&glass,[]{}});
        int messages=0,pops=0;
        auto drain=[&] {
            MSG msg{};
            while(PeekMessageW(&msg,sink,WM_APP_MENU_POINTER,WM_APP_MENU_POINTER,PM_REMOVE)) {
                ++messages;
                auto p=hooks.takeMenuPointer(msg.wParam,msg.lParam);
                if(p.popup) ++pops;
                else if(p.message) menu.onHookMouse(p.message,p.point,p.opener);
            }
        };
        auto settle=[&] {
            drain();
            for(int n=0;n<60;++n) menu.tick(1./60);
            menu.render();dev.flushCommit();
        };
        auto mouse=[&](UINT message,POINT pos,DWORD flags=LLMHF_INJECTED,ULONG_PTR extra=0) {
            MSLLHOOKSTRUCT m{};
            m.pt=pos;m.flags=flags;m.time=GetTickCount();m.dwExtraInfo=extra;
            return hooks.handleMouse(message,m);
        };
        auto center=[&](int i,int level=0) {
            auto panel=menu.panelAt(level);
            check(panel && i<panel->count(),"requested menu item exists");
            auto rect=panel->itemScreenRect(i);
            POINT pt{(rect.left+rect.right)/2,(rect.top+rect.bottom)/2};
            check(panel->itemAt(pt)==i,"menu geometry and hit test");
            return pt;
        };
        auto select=[&](POINT p,UINT down=WM_LBUTTONDOWN,UINT up=WM_LBUTTONUP) {
            check(mouse(down,p) && mouse(up,p),"paired software click consumed once");
            settle();
        };
        auto prefs=std::make_unique<prefs::PrefsWindow>();
        std::string choice;
        unsigned trash=0;
        for(int dpi:{100,125,150,175,200,250}) {
            MonitorInfo monitor;
            const auto x=GetSystemMetrics(SM_XVIRTUALSCREEN)-6000;
            monitor.rect=monitor.work={x,-700,x+3200,1460};
            monitor.scale=dpi*.01f;monitor.dpi=UINT(96*monitor.scale);
            const POINT a{x+240,-522},outside{x+2500,610};
            choice.clear();
            check(!mouse(WM_LBUTTONDOWN,a),"opening press goes to Settings");
            prefs::PointerTestPeer::open(menu,monitor,choice,*prefs,a);
            check(!mouse(WM_LBUTTONUP,a),"opening release also reaches Settings");
            settle();
            check(menu.tracking() && choice.empty(),"opening click cannot accidentally select first option");
            auto first=center(0),last=center(2);
            const int start=messages;
            for(int i=0;i<3000;++i) mouse(WM_MOUSEMOVE,i==2999?last:first);
            drain();
            check(messages==start+1 && menu.panelAt(0)->highlight()==2,"coalesce rapid hover using latest point");
            for(auto flags:{DWORD(LLMHF_INJECTED|LLMHF_LOWER_IL_INJECTED),DWORD(LLMHF_LOWER_IL_INJECTED)}) {
                check(!mouse(WM_LBUTTONDOWN,first,flags) && !mouse(WM_LBUTTONUP,first,flags),"lower integrity ignored");
            }
            check(!mouse(WM_RBUTTONDOWN,last,LLMHF_INJECTED,kTahoePointerReplay) &&
                  !mouse(WM_RBUTTONUP,last,LLMHF_INJECTED,kTahoePointerReplay),"do not replay shell events");
            settle();
            check(menu.tracking() && messages==start+1 && choice.empty(),"no response to ignored input");
            select(last);
            check(choice=="c" && !menu.tracking(),"Settings selected requested option only");
            check(!mouse(WM_RBUTTONDOWN,a) && !mouse(WM_RBUTTONUP,a),"ordinary right click reaches Dock");
            auto dock=std::make_unique<Dock>();
            dock->env_.menus=&menu;dock->env_.cfg=&cfg;dock->monitor_=monitor;
            dock->scale_=monitor.scale;
            dock->testMode_=true;
            auto bin=std::make_unique<DockItem>();bin->kind=PinnedEntry::Kind::Trash;bin->centerU=800;
            dock->items_.push_back(std::move(bin));
            dock->showContextMenu(0,a);
            auto panel=menu.panelAt(0);
            check(panel && panel->count()==3 && panel->item(1).separator,"real Dock trash menu");
            for(int i=0;i<panel->count();++i) panel->item(i).action={};
            panel->item(2).action=[&]{++trash;};
            const auto before=trash;
            auto empty=center(2);
            mouse(WM_MOUSEMOVE,empty);settle();
            check(panel->highlight()==2,"remote pointer targets Trash menu row");
            select(empty);
            check(!menu.tracking() && trash==before+1,"Trash item safely reached counter once");
            wchar_t windows[MAX_PATH]{};
            check(GetWindowsDirectoryW(windows,MAX_PATH)>0,"finder Windows root");
            auto pin=std::make_unique<DockItem>();
            pin->entry.exe=toLower(std::wstring(windows)+L"\\explorer.exe");
            pin->kind=PinnedEntry::Kind::App;pin->pinned=true;pin->centerU=790;
            auto tile=pin.get();dock->items_.push_back(std::move(pin));
            AppIdentity app{L"x:\\tahoeshell.exe",L"TahoeShell.Finder",901};
            check(dock->findItemForApp(app)==tile && dock->findItemForApp({tile->entry.exe,{},902})==tile,
                "Finder and Explorer use one Dock tile");
            app.aumid=L"TahoeShell.Settings";
            check(dock->findItemForApp(app)==nullptr,"finder tile excludes shell preferences");
            dock->showContextMenu(1,a);
            panel=menu.panelAt(0);
            check(panel && panel->count()>=4 && panel->item(0).title==L"Открыть Finder" && panel->item(0).action &&
                  panel->item(1).title==L"Открыть Проводник" && panel->item(1).action,"finder chooser in real Dock menu");
            for(int i=0;i<panel->count();++i) panel->item(i).action={};
            panel->item(0).action=[&]{choice="finder";};
            select(center(0));
            check(choice=="finder" && !menu.tracking(),"remote pointer selects Finder once");
            MenuItem parent;
            parent.title=L"Меню";
            MenuItem option;option.title=L"Тест";
            option.action=[&]{choice="nested";};parent.children.push_back(option);
            menu.openAt({parent},a,monitor,nullptr);
            mouse(WM_MOUSEMOVE,center(0));settle();
            check(menu.depth()==2,"hover opens submenu");
            select(center(0,1),WM_RBUTTONDOWN,WM_RBUTTONUP);
            check(choice=="nested" && !menu.tracking(),"choose submenu with right button");
            menu.openAt({option},a,monitor,nullptr);
            check(mouse(WM_LBUTTONDOWN,outside),"outside press dismisses menu");drain();
            check(!menu.tracking() && mouse(WM_LBUTTONUP,outside),"outside release never clicks through");
            check(!mouse(WM_LBUTTONDOWN,a) && !mouse(WM_LBUTTONUP,a),"next click unblocked");
            menu.openAt({option},a,monitor,nullptr);
            auto where=center(0);
            check(mouse(WM_LBUTTONDOWN,where),"capture for stale test");drain();
            menu.closeAll(false);
            choice.clear();
            menu.openAt({option},a,monitor,nullptr);
            check(mouse(WM_LBUTTONUP,where),"stale up consumed");settle();
            check(choice.empty() && menu.tracking(),"late release cannot act on new menu");
            hooks.oldestUnacked_=GetTickCount64()-3000;
            check(!mouse(WM_LBUTTONDOWN,where) && !mouse(WM_LBUTTONUP,where),"stalled UI releases mouse");
            hooks.acknowledge();settle();
            check(choice.empty(),"no delayed menu action after stall");
            menu.closeAll(false);
            hooks.setPopupWatch(true);
            const auto old=pops;
            check(!mouse(WM_RBUTTONDOWN,a) && !mouse(WM_RBUTTONUP,a),"outside notification only for ordinary popup");
            drain();check(pops==old+1,"popup gets one dismissal");
            hooks.setPopupWatch(false);
            choice.clear();
            check(!mouse(WM_LBUTTONDOWN,a),"drag selection begins outside");
            prefs::PointerTestPeer::open(menu,monitor,choice,*prefs,a);
            auto point=center(1);
            mouse(WM_MOUSEMOVE,point);
            check(!mouse(WM_LBUTTONUP,point),"passed press keeps release on drag");
            settle();
            check(choice=="b" && !menu.tracking(),"press-drag-release selects setting once");
        }
        menu.destroy();
        hooks.target_=nullptr;DestroyWindow(sink);
        check(!hooks.threadId_ && !hooks.mouse_ && !hooks.key_ && !hooks.menuTracking(),"no hooks installed in QA");
        std::printf("REMOTE MENUS OK real Settings and Dock, harmless Trash action x%u, 6 DPI, 18000 moves, submenus, press/release, no system injection\n",trash);
        std::fflush(stdout);
    }
};
} // namespace tahoe
