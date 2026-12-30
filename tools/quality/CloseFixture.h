#pragma once
// Only our own offscreen windows and loopback gate. Never address the desktop shell.
#include <thread>
namespace closelab {
inline HWND gate = nullptr;
inline HWND localGate(HWND, HWND, LPCWSTR, LPCWSTR) { return gate; }
inline UINT transitionMsg;
inline std::atomic<HWND> subject = nullptr;
inline WindowTransition* receiver = nullptr;
inline int asks = 0;
inline LRESULT answer = -1;
inline double elapsed = 0;
inline LRESULT CALLBACK proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if (msg==transitionMsg && receiver && (HWND)wp==subject.load()) {
        if (lp==tahoehook::kMaximizing || lp==tahoehook::kRestoring) return receiver->resizing((HWND)wp,lp==tahoehook::kMaximizing);
        if (lp==tahoehook::kOpening && IsWindowEnabled(hwnd) && GetPropW(hwnd,L"QA.Open")) return receiver->opening((HWND)wp);
    }
    if (msg == transitionMsg && (HWND)wp == subject.load() && lp == tahoehook::kClosing) {
        ++asks;
        auto t = Clock::now();
        answer = receiver->closing((HWND)wp);
        elapsed = ms(t);
        return answer;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
}
#define FindWindowExW closelab::localGate
#include "../../hook/MinimizeHook.cpp"
#undef FindWindowExW
namespace closelab {
enum class How { Destroy, Close, Hide, NoChanging, SystemClose, Cancel, Minimize, Reopen };
inline const char* name(How how) {
    switch(how) {
        case How::Destroy: return "destroy";
        case How::Close: return "wm_close";
        case How::SystemClose: return "sc_close";
        case How::Hide: return "hide";
        case How::NoChanging: return "position_nochanging";
        case How::Cancel: return "veto";
        case How::Minimize: return "minimize";
        default: return "reopen";
    }
}
// Keep the test on its private off-screen rectangle, including real SC_MAXIMIZE.
inline UINT realCommands=0;
inline LRESULT CALLBACK noFocus(int code,WPARAM wp,LPARAM lp) {
    if (reinterpret_cast<HWND>(wp)==subject.load()) {
        if (code==HCBT_ACTIVATE || code==HCBT_SETFOCUS) return 1;
        if (code==HCBT_MINMAX) ++realCommands;
    }
    return CallNextHookEx(nullptr,code,wp,lp);
}
inline LRESULT CALLBACK ownProc(HWND h,UINT msg,WPARAM wp,LPARAM lp) {
    if (GetPropW(h,L"QA.Bounded")) {
        const int x=GetSystemMetrics(SM_XVIRTUALSCREEN)-4800;
        if (msg==WM_GETMINMAXINFO) {
            auto& m=*reinterpret_cast<MINMAXINFO*>(lp);
            m.ptMaxPosition={x-18,2};
            m.ptMaxSize={756,521};
            m.ptMaxTrackSize={756,521};
            return 0;
        }
        if (msg==WM_WINDOWPOSCHANGING) {
            auto& p=*reinterpret_cast<WINDOWPOS*>(lp);
            p.x=std::clamp<int>(p.x,x-18,x);
            p.y=std::clamp<int>(p.y,2,20);
            p.cx=std::min(p.cx,756);
            p.cy=std::min(p.cy,521);
            return 0;
        }
    }
    if(msg==WM_CLOSE && GetPropW(h,L"QA.Veto")) return 0;
    return DefWindowProcW(h,msg,wp,lp);
}
inline void run(WindowTransition& tr,const std::function<void(const std::string&)>& pick,
                const std::function<void()>& tick,bool strict) {
    WNDCLASSW wc{};
    wc.hInstance=GetModuleHandleW(nullptr);wc.lpfnWndProc=proc;wc.lpszClassName=L"TahoeShell.QA.CloseGate";
    check(RegisterClassW(&wc)!=0,"local gate class");
    transitionMsg=RegisterWindowMessageW(tahoehook::kTransitionMessage);
    gate=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,wc.lpszClassName,L"",WS_POPUP,0,0,0,0,HWND_MESSAGE,nullptr,wc.hInstance,nullptr);
    check(gate!=nullptr,"loopback gate");
    wc.lpfnWndProc=ownProc;wc.hbrBackground=(HBRUSH)(COLOR_WINDOW+1);wc.lpszClassName=L"TahoeShell.QA.PrivateOwned";
    check(RegisterClassW(&wc)!=0,"fixture class");
    receiver=&tr;
    for (auto style : {"depth","tube","none"}) {
        pick(style);
        for (How how:{How::Destroy,How::Close,How::SystemClose,How::Hide,How::NoChanging,How::Cancel,How::Minimize,How::Reopen}) {
            asks=0;answer=-1;elapsed=0;
            std::atomic<bool> done=false;
            std::atomic<int> error=0;
            std::atomic<ULONGLONG> life=0;
            DWORD ownerThread=GetCurrentThreadId();
            std::thread source([&]{
                const int x=GetSystemMetrics(SM_XVIRTUALSCREEN)-4800;
                auto owner=CreateWindowExW(WS_EX_TOOLWINDOW,wc.lpszClassName,L"",WS_POPUP,x,50,1,1,nullptr,nullptr,wc.hInstance,nullptr);
                auto styleW=how==How::Hide || how==How::Reopen ? WS_POPUP|WS_THICKFRAME|WS_MINIMIZEBOX : WS_OVERLAPPEDWINDOW;
                auto self=CreateWindowExW(0,wc.lpszClassName,L"Local test",styleW,x,20,720,485,owner,nullptr,wc.hInstance,nullptr);
                subject=self;
                if(!owner || !self || GetWindow(self,GW_OWNER)!=owner || GetCurrentThreadId()==ownerThread) {error=1;done=true;return;}
                ShowWindow(self,SW_SHOWNOACTIVATE);
                UpdateWindow(self); DwmFlush();
                const DWORD tid=GetCurrentThreadId();
                HHOOK cbt=SetWindowsHookExW(WH_CBT,tahoeCbt,nullptr,tid);
                HHOOK call=SetWindowsHookExW(WH_CALLWNDPROC,tahoeCallWnd,nullptr,tid);
                if(!cbt || !call) error=2;
                const auto begin=GetTickCount64();
                switch(how) {
                    case How::Destroy: DestroyWindow(self);break;
                    case How::Cancel: SetPropW(self,L"QA.Veto",(HANDLE)1); [[fallthrough]];
                    case How::Close: SendMessageW(self,WM_CLOSE,0,0);break;
                    case How::SystemClose: SendMessageW(self,WM_SYSCOMMAND,SC_CLOSE,0);break;
                    case How::Hide: ShowWindow(self,SW_HIDE);break;
                    case How::Reopen: ShowWindow(self,SW_HIDE);ShowWindow(self,SW_SHOWNOACTIVATE);break;
                    case How::NoChanging: SetWindowPos(self,nullptr,0,0,0,0,SWP_HIDEWINDOW|SWP_NOACTIVATE|SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOSENDCHANGING);break;
                    case How::Minimize: ShowWindow(self,SW_SHOWMINNOACTIVE);break;
                }
                life=GetTickCount64()-begin;
                if(cbt) UnhookWindowsHookEx(cbt);
                if(call) UnhookWindowsHookEx(call);
                if (how==How::Cancel && !IsWindowVisible(self)) error=3;
                if (how==How::Reopen) {
                    Sleep(75);
                    DWORD cloak=0; DwmGetWindowAttribute(self,DWMWA_CLOAKED,&cloak,sizeof(cloak));
                    if (!IsWindowVisible(self) || cloak) error=4;
                }
                if(IsWindow(self)) DestroyWindow(self);
                DestroyWindow(owner);
                done=true;
            });
            int frames=0,cloaked=0;
            auto started=Clock::now();
            while(!done && ms(started)<3500.) {
                tick();
                if(tr.active()) {
                    ++frames;
                    DWORD cloak=0;
                    if(SUCCEEDED(DwmGetWindowAttribute(subject.load(),DWMWA_CLOAKED,&cloak,sizeof(cloak))) && cloak) ++cloaked;
                }
                Sleep(1);
            }
            check(done,"no timeout in private fixture");
            source.join();
            tick();
            subject=nullptr;
            std::printf("CLOSE %s %s asks=%d reply=%lld ack=%.2fms frames=%d cloaked=%d ms=%llu error=%d\n",
                style,name(how),asks,(long long)answer,elapsed,frames,cloaked,life.load(),error.load());
            std::fflush(stdout);
            const bool skip=how==How::Cancel || how==How::Minimize;
            if(strict) {
                check(!error,"fixture completed with visible reopen, veto respected");
                if(skip) check(asks==0 && !frames,"no phantom close");
                else if(how==How::NoChanging && !asks) check(!frames,"no phantom for suppressed messages");
                else if(std::string(style)=="none") check(asks==1 && answer==1 && !frames,"instant close");
                else check(asks==1 && answer>1 && frames>=2 && cloaked>=1,"actual close reached DWM before disappearance");
            }
            check(!tr.active(),"no orphan after private close");
        }
    }
    receiver=nullptr;DestroyWindow(gate);gate=nullptr;
}
}
