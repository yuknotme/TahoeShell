#pragma once
// Own HWND only. The real hook entry is invoked with a controlled command and the fixture
// sets its post-command style/bounds manually so SW_MAXIMIZE cannot steal foreground.
namespace tahoe {
struct GeometryTestPeer {
    static void run(WindowTransition& tr, Config& cfg, const std::wstring& config, const std::function<void()>& tick) {
        using Stage=WindowTransition::Stage;
        using namespace closelab;
        const auto instance=GetModuleHandleW(nullptr);
        gate=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"TahoeShell.QA.CloseGate",L"",WS_POPUP,0,0,0,0,HWND_MESSAGE,nullptr,instance,nullptr);
        check(gate!=nullptr,"geometry loopback");
        const int x=GetSystemMetrics(SM_XVIRTUALSCREEN)-4800;
        auto owner=CreateWindowExW(WS_EX_TOOLWINDOW,L"TahoeShell.QA.PrivateOwned",L"",WS_POPUP,x,50,1,1,nullptr,nullptr,instance,nullptr);
        auto w=CreateWindowExW(0,L"TahoeShell.QA.PrivateOwned",L"Layout fixture",WS_OVERLAPPEDWINDOW,x,20,720,485,owner,nullptr,instance,nullptr);
        check(owner && w && GetWindow(w,GW_OWNER)==owner,"own frame");
        check(tahoehook::desktopRoot(w) && !tahoehook::desktopRoot(gate),"exclude message-only helper");
        subject=w;
        receiver=&tr;
        SetPropW(gate,L"QA.Open",reinterpret_cast<HANDLE>(1));
        const auto alive=[&] {
            DWORD state=1;
            return IsWindowVisible(w) && SUCCEEDED(DwmGetWindowAttribute(w,DWMWA_CLOAKED,&state,sizeof(state))) &&
                !state && !GetPropW(w,tahoehook::kOwnedCloak) && GetForegroundWindow()!=w;
        };
        int phase=-1;
        auto end=[&] {
            const auto start=Clock::now();
            while ((tr.active() || !alive()) && ms(start)<950) tick();
            if(tr.active() || !alive()) {
                DWORD mask=0;
                HRESULT hr=DwmGetWindowAttribute(w,DWMWA_CLOAKED,&mask,sizeof(mask));
                std::printf("REVEAL phase=%d active=%d hwnd=%d visible=%d fg=%d mask=0x%lx hr=%08lx owner=%p reveal=%p\n",
                    phase,tr.active(),IsWindow(w),IsWindowVisible(w),GetForegroundWindow()==w,mask,hr,
                    GetPropW(w,tahoehook::kOwnedCloak),GetPropW(w,tahoehook::kRevealProp));
            }
            check(!tr.active() && alive(),"original visible after transition");
            for (auto& s:tr.slots_) check(s->stage==Stage::Free && !s->resizing && !s->thumb && !s->first &&
                !IsWindowVisible(s->hwnd) && (!s->surface.hwnd() || s->surface.width()==1),"fully freed overlay");
        };
        auto style=[&](const std::string& key,std::string value) {
            cfg.setUser("motion.windowTransition."+key,Json(value));
            check(cfg.load(config),"reload motion config");
        };
        for(auto key:{"soft","rise","none","classic"}) {
            style("openStyle",key);
            // The compositor can still report the previous hide for one frame.
            const auto untilUncloaked=GetTickCount64()+450;
            DWORD cloakedBefore=0;
            do {
                DwmFlush();
                DwmGetWindowAttribute(w,DWMWA_CLOAKED,&cloakedBefore,sizeof(cloakedBefore));
            } while(cloakedBefore && GetTickCount64()<untilUncloaked);
            check(!cloakedBefore && !GetPropW(w,tahoehook::kOwnedCloak),"clean start, no third-party cloak");
            transition(w,tahoehook::kOpening);
            ShowWindow(w,SW_SHOWNOACTIVATE);
            UpdateWindow(w);
            if (std::string_view(key)=="none") {
                check(!tr.active() && !GetPropW(w,tahoehook::kOwnedCloak),"instant appearance");
                end();
            }
            else {
                if (!tr.active() || !GetPropW(w,tahoehook::kOwnedCloak))
                    std::printf("opening %s active=%d cloak=%p marker=%p\n",key,tr.active(),GetPropW(w,tahoehook::kOwnedCloak),GetPropW(w,tahoehook::kRevealProp));
                check(tr.active() && GetPropW(w,tahoehook::kOwnedCloak),"appearance started");
                auto until=Clock::now();
                int frames=0;
                bool seenAlpha=false,seenLift=false;
                while(tr.active() && ms(until)<800) {
                    tick();
                    for (auto& s:tr.slots_) if(s->stage==Stage::Playing && s->window==w) {
                        ++frames;
                        if(s->opacity<.98f) seenAlpha=true;
                        if(s->offsetY>.25f) seenLift=true;
                    }
                }
                std::printf("OPEN %s frames=%d fade=%d lift=%d\n",key,frames,seenAlpha,seenLift);
                check(frames>=2 && seenAlpha==(std::string_view(key)!="classic") && seenLift==(std::string_view(key)=="rise"),
                      "actual DWM pose follows selection");
                end();
            }
            ShowWindow(w,SW_HIDE);
        }
        ShowWindow(w,SW_SHOWNOACTIVATE);
        DwmFlush();
        end();
        // Separate rapid repeats from the clean-start cases above. DWM may still
        // own a cloak right after SW_HIDE. The app must remain usable either way.
        int own=0,prior=0;
        const auto rapidStart=Clock::now();
        DWORD transient=0;
        const int repeats=GetEnvironmentVariableW(L"TAHOE_TEST_GEOMETRY_LONG",nullptr,0)?384:32;
        for(int i=0;i<repeats;++i) {
            phase=i;
            ShowWindow(w,SW_HIDE);
            DWORD mask=0;
            DwmGetWindowAttribute(w,DWMWA_CLOAKED,&mask,sizeof(mask));
            if (mask) {++prior;transient|=mask;}
            transition(w,tahoehook::kOpening);
            ShowWindow(w,SW_SHOWNOACTIVATE);
            if(tr.active()) {
                ++own;
                tick();
                tr.cancel();
            }
            end();
            check(!GetPropW(w,tahoehook::kRevealProp),"no stale operation token");
        }
        std::printf("RAPID %d opening repeats, %d transitions, %d pending DWM (mask 0x%lx), all originals visible\n",repeats,own,prior,transient);
        std::printf("RAPID elapsed %.0fms external=%d\n",ms(rapidStart),GetModuleHandleW(L"TahoeHook.dll")!=nullptr);
        std::fflush(stdout);
        phase=-2;
        check(tr.resizing(w,true)==tahoehook::kTransitionLeave && !tr.active(),"system path untouched");
        style("resizeStyle","smooth");
        auto command=[&](bool maximize) {
            tahoeCbt(HCBT_MINMAX,reinterpret_cast<WPARAM>(w),maximize?SW_MAXIMIZE:SW_RESTORE);
        };
        command(true);
        check(!tr.active() && alive(),"disabled gate untouched");
        check(SetPropW(gate,tahoehook::kResizeEnabled,reinterpret_cast<HANDLE>(1))!=FALSE,"opt into resizing");
        auto setBounds=[&](bool maximize) {
            auto flags=GetWindowLongPtrW(w,GWL_STYLE);
            SetWindowLongPtrW(w,GWL_STYLE,maximize ? (flags|WS_MAXIMIZE) : (flags&~LONG_PTR(WS_MAXIMIZE)));
            const int a=maximize?16:0;
            check(SetWindowPos(w,nullptr,x-a,20-a,720+2*a,485+2*a,SWP_NOZORDER|SWP_NOACTIVATE|SWP_FRAMECHANGED)!=FALSE,"fixture bounds");
            check((IsZoomed(w)!=FALSE)==maximize,"fixture zoom bit");
            UpdateWindow(w);
            DwmFlush();
        };
        for(auto key:{"smooth","quick"}) {
            style("resizeStyle",key);
            for (bool maximize:{true,false}) {
                check(alive(),"initial visible state");
                command(maximize);
                auto overlay=tr.overlayOf(w);
                check(overlay && IsWindowVisible(overlay) && GetPropW(w,tahoehook::kOwnedCloak),"resize DWM started");
                command(maximize);
                check(tr.overlayOf(w)==overlay,"same command does not stack");
                setBounds(maximize);
                auto start=Clock::now();
                int inMotion=0;
                bool endpoint=false;
                while (tr.active() && ms(start)<700) {
                    tick();
                    for(auto& s:tr.slots_) if (s->window==w && s->resizing && s->started) {
                        if (s->stage==Stage::Holding) endpoint=EqualRect(&s->vis,&s->layout.to)!=FALSE;
                        else if (!EqualRect(&s->vis,&s->layout.from) && !EqualRect(&s->vis,&s->layout.to)) ++inMotion;
                    }
                }
                std::printf("LAYOUT %s %s intermediate=%d end=%d duration=%.2fms\n",key,maximize?"maximize":"restore",inMotion,endpoint,ms(start));
                std::fflush(stdout);
                check(inMotion>=2 && endpoint,"resize traverses real intermediate positions and exact target");
                end();
            }
        }
        check(SetPropW(w,L"QA.Bounded",reinterpret_cast<HANDLE>(1))!=FALSE,"fixture limit");
        HHOOK local=SetWindowsHookExW(WH_CBT,tahoeCbt,nullptr,GetCurrentThreadId());
        HHOOK guard=SetWindowsHookExW(WH_CBT,noFocus,nullptr,GetCurrentThreadId());
        check(local && guard,"private QA thread only");
        for (bool maximize:{true,false}) {
            const auto n=realCommands;
            SendMessageW(w,WM_SYSCOMMAND,maximize?SC_MAXIMIZE:SC_RESTORE,0);
            RECT area{};
            check(GetWindowRect(w,&area) && area.right<GetSystemMetrics(SM_XVIRTUALSCREEN)-1200 && GetForegroundWindow()!=w,
                "bounded SC command offscreen, never activated");
            std::printf("WINDOWS %s CBT=%u state=%d active=%d rect=%ld x %ld\n",maximize?"SC_MAXIMIZE":"SC_RESTORE",realCommands-n,IsZoomed(w),
                tr.active(),area.right-area.left,area.bottom-area.top);
            check(realCommands>n && tr.active() && (IsZoomed(w)!=FALSE)==maximize,"real command reaches overlay");
            int played=tr.played();
            end();
            check(tr.played()>played,"real command finished");
        }
        UnhookWindowsHookEx(guard);
        UnhookWindowsHookEx(local);
        RemovePropW(w,L"QA.Bounded");
        const auto delay=tr.resizing(w,true);
        check(delay>100,"geometry first tick race");
        tick();
        check(tr.active() && !GetPropW(w,tahoehook::kOwnedCloak),"wait for acknowledgement");
        check(hideFor(w,DWORD(delay),false),"delayed reply confirmed");
        setBounds(true);
        const int initial=tr.played();
        end();
        check(tr.played()==initial+1,"delayed transition completes once");
        setBounds(false);
        tr.resizing(w,true);
        end();
        check(tr.played()==initial+1,"missing confirmation does not animate");
        command(true);
        check(tr.active(),"veto fixture");
        end();
        command(true);
        setBounds(true);
        tick();
        tr.cancel();
        end();
        command(false);
        setBounds(false);
        tick();
        SetWindowPos(w,nullptr,x-2,10,704,465,SWP_NOZORDER|SWP_NOACTIVATE);
        DwmFlush();tick();
        end();
        style("resizeStyle","system");
        RemovePropW(gate,tahoehook::kResizeEnabled);
        receiver=nullptr;
        subject=nullptr;
        DestroyWindow(w);DestroyWindow(owner);DestroyWindow(gate);gate=nullptr;
        std::puts("GEOMETRY OK local DWM, real and simulated resize, delayed and missing acknowledgment, veto, cancel and interruption");
    }
};
}
