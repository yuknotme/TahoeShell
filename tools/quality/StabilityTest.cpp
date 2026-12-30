#include "platform/AsyncRead.h"
#include "platform/CallbackTarget.h"
#include "platform/SerialJobs.h"
#include "platform/ResultJobs.h"
#include "platform/ClipboardBitmap.h"
#include "platform/ClipboardTransfer.h"
#include "platform/NoticeModel.h"
#include "platform/RecordLimits.h"
#include "platform/MemoryWatch.h"
#include "core/Focus.h"
#include <atomic>
#include <cstdio>
#include <random>
#include <limits>
#include <map>
#include <stdexcept>
#include <future>

using namespace tahoe;
using namespace std::chrono_literals;
static int checks;
static void test(bool pass,const char* message) {
    ++checks;
    if (!pass) {
        std::printf("FAIL %s after %d\n",message,checks);
        std::exit(2);
    }
}
static DWORD handles() {
    DWORD h=0; GetProcessHandleCount(GetCurrentProcess(),&h); return h;
}
static Notice makeNotice(uint32_t id,int64_t ts=0) {
    Notice n;
    n.id=id;
    n.time=ts?ts:id;
    n.aumid=L"fake";
    n.title=L"entry";
    return n;
}
static void noticeStorm() {
    NewestNotices<uint32_t> chosen;
    std::mt19937 rng(111);
    std::map<uint32_t,int64_t> expected;
    for(int i=0;i<100000;++i) {
        uint32_t id=rng()%731;
        int64_t ts=rng()%1000000;
        chosen.offer({id,ts},id);
        expected[id]=std::max(ts,expected[id]);
        test(chosen.items.size()<=20,"bounded preselection");
    }
    std::vector<NoticeStamp> stamps;
    for(auto [id,t]:expected) stamps.push_back({id,t});
    std::sort(stamps.rbegin(),stamps.rend());
    for(int i=0;i<20;++i) test(stamps[i]==chosen.items[i].first,"most recent unique ids");
    test(!reasonableImage(UINT_MAX,UINT_MAX) && !reasonableImage(0,12) && reasonableImage(8000,6000) &&
         !reasonableImage(8001,6000) && !reasonableImage(65536,1),"dimension arithmetic");
    NoticeInbox q;
    std::vector<Notice> batch;
    for (uint32_t id=20;id>0;--id) {
        auto n=makeNotice(id);
        n.picture=NoticePixels::Bytes(1u<<20,43);
        n.pictureW=n.pictureH=512;
        n.photo=NoticePixels::Bytes(256u*256*4,91);
        n.photoSide=256;
        n.logo=NoticePixels::Bytes(32u*32*4,113);
        n.logoSide=32;
        batch.push_back(std::move(n));
    }
    test(q.publish(batch,true),"initial delivery");
    q.posted(false);
    test(q.publish(batch,false),"retry failed post");
    q.posted(true);
    test(!q.publish(batch,false),"pending post coalesced");
    auto first=q.take();
    test(first && first->reset && first->arrived.empty() && first->history.size()==20 && !q.take(),"baseline consumed once");
    size_t bytes=0;
    for(auto& n:first->history) bytes+=n.bytes();
    test(bytes<=kNoticeBytes && first->history.front().picture.get().data()==batch.front().picture.get().data(),"byte cap and shared image");
    test(!q.publish(batch,false),"identical read does not wake UI");
    batch.erase(batch.begin());
    batch.push_back(makeNotice(0,-1));
    q.publish(batch,false);
    test(q.take()->arrived.empty(),"older revealed after delete is silent");
    batch.clear();
    q.clear();
    q.publish({makeNotice(2)},true);
    q.posted(true);
    q.publish({makeNotice(3),makeNotice(2)},false);
    q.publish({makeNotice(3,4),makeNotice(2)},false);
    auto recycled=q.take();
    test(recycled && recycled->reset && recycled->arrived.size()==1 && recycled->isNew(makeNotice(3,4)) &&
         !recycled->isNew(makeNotice(3)),"only current replacement survives");
    q.publish({makeNotice(8)},false);
    q.posted(true);
    q.publish({},false);
    test(q.take()->arrived.empty(),"recalled before delivery");
    q.clear();
    q.publish({},true);
    q.take();
    int posts=0;
    auto start=GetTickCount64();
    for (uint32_t i=1;i<=100000;++i) {
        batch.insert(batch.begin(),makeNotice(i));
        if (batch.size()>kNoticeCount) batch.pop_back();
        if (q.publish(batch,false)) { ++posts; q.posted(true); }
        test(q.current().size()<=20,"bounded live snapshot");
    }
    auto end=q.take();
    test(posts==1 && end && end->history.size()==20 && end->arrived.size()==20 && end->history.front().id==100000 &&
         end->history.back().id==99981,"coalesced storm, only live survive");
    for (auto& n:end->history) test(end->isNew(n),"new visible notices accounted for");
    test(!q.take(),"late duplicate event ignored");
    q.publish({makeNotice(91)},true);
    q.clear();
    test(!q.take() && q.current().empty(),"access revoked drops pending result");
    std::printf("NOTIFY: 100000 arrivals -> %d UI post, 20 live, %zu bytes of images max sample, %llums; 100000 out-of-order IDs\n",posts,bytes,GetTickCount64()-start);
}
struct FakeOp {
    struct State {
        std::function<void()> callback;
        int cancelled=0;
        bool ready=false,fail=false;
    };
    std::shared_ptr<State> s=std::make_shared<State>();
    explicit operator bool() const {return !!s;}
    void Cancel() const { ++s->cancelled; }
    int GetResults() const {
        if (s->fail) throw winrt::hresult_error(E_FAIL);
        return 42;
    }
    template<class T> void Completed(T callback) const {
        s->callback=[callback]{callback(0,0);};
        if (s->ready) s->callback();
    }
};
static void asyncSafety() {
    std::atomic<bool> stop=false;
    FakeOp fast;
    fast.s->ready=true;
    test(readAsync(fast,stop)==42 && !fast.s->cancelled,"synchronous completion");
    try {fast.s->fail=true;readAsync(fast,stop);test(false,"failed result propagated");}
    catch (const winrt::hresult_error& e) {test(e.code()==E_FAIL,"asynchronous error");}
    FakeOp empty;
    empty.s.reset();
    try { readAsync(empty,stop); test(false,"empty op"); }
    catch (const winrt::hresult_error& e) {test(e.code()==E_POINTER,"null WinRT object");}
    FakeOp delayed;
    auto start=GetTickCount64();
    auto stopper=std::thread([&]{Sleep(8);stop=true;});
    try { readAsync(delayed,stop,3000); test(false,"cancellation"); }
    catch (const winrt::hresult_error& e) {test(e.code()==E_ABORT,"abort not timeout");}
    stopper.join();
    test(GetTickCount64()-start<500 && delayed.s->cancelled==1,"stop observes hung provider");
    delayed.s->callback();
    FakeOp pre;
    try { readAsync(pre,stop); test(false,"pre-cancel"); } catch (...) {}
    test(pre.s->cancelled==1 && !pre.s->callback,"no callback registered for pre-cancel");
    stop=false;
    auto before=handles();
    for (int k=0;k<3000;k++) {
        FakeOp op;
        try {readAsync(op,stop,0);test(false,"timeout");}
        catch (const winrt::hresult_error& e) {test(e.code()==HRESULT_FROM_WIN32(ERROR_TIMEOUT),"provider timeout code");}
        test(op.s->cancelled==1,"cancel once");
        op.s->callback();
    }
    const auto after=handles();
    test(after<=before+2,"no pending event handles");
    std::printf("ASYNC: 3000 timeouts + late completion, handles %lu -> %lu\n",before,after);
}
static void callbackLife() {
    std::atomic<uint32_t> count{0};
    CallbackTarget guard(&count);
    auto work=[g=guard] {for(int i=0;i<30000;++i) g.signal([](auto& n){++n;});};
    std::thread a(work),b(work),c(work);
    while(!count) SwitchToThread();
    guard.disconnect();
    auto finalValue=count.load();
    a.join(); b.join(); c.join();
    work();
    test(count.load()==finalValue,"callbacks queued before unsubscription cannot access destroyed service");
    CallbackTarget again(&count);
    guard.signal([](auto& n){++n;});
    again.signal([](auto& n){++n;});
    test(count==finalValue+1,"old registrations cannot signal new service");
    again.disconnect();
}

static void jobs() {
    SerialJobs latest;
    std::promise<void> first,release;
    auto go=release.get_future().share();
    std::atomic<int> count=0,last=-1;
    test(latest.submit([&]{first.set_value();go.wait();++count;}),"start job");
    first.get_future().wait();
    for(int i=0;i<10000;++i) test(latest.submit([&,i]{++count;last=i;}),"latest admitted");
    release.set_value();
    test(latest.waitIdle(2s) && count==2 && last==9999,"10k reduced to final request");
    std::promise<void> entered,leave;
    auto resume=leave.get_future().share();
    std::vector<int> order;
    latest.submit([&]{entered.set_value();resume.wait();});
    entered.get_future().wait();
    for(int i=0;i<4;++i) test(latest.submit([&,i]{order.push_back(i);},4,false),"FIFO job accepted");
    test(!latest.submit([]{},4,false),"FIFO full");
    leave.set_value();
    test(latest.waitIdle(2s) && order==std::vector<int>({0,1,2,3}),"strict action order");
    test(latest.submit([]{throw std::runtime_error("fake shell extension");}) && latest.waitIdle(2s),"worker survives exception");
    latest.close();
    test(!latest.submit([]{}),"no resurrection after close");
    auto unblock=std::make_shared<std::promise<void>>();
    auto slow=unblock->get_future().share();
    auto finished=std::make_shared<std::promise<void>>();
    auto done=finished->get_future();
    auto started=std::make_shared<std::promise<void>>();
    SerialJobs hung;
    hung.submit([slow,started,finished]{started->set_value();slow.wait();finished->set_value();});
    started->get_future().wait();
    auto start=GetTickCount64();
    hung.close();
    auto elapsed=GetTickCount64()-start;
    unblock->set_value();
    test(done.wait_for(2s)==std::future_status::ready && elapsed<800,"bounded stop even if shell doesn't return");
    std::printf("WORKER: latest, FIFO, saturation, recovery, blocked extension released owner in %llums\n",elapsed);
}
static void resultQueues() {
    auto handle=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
    test(handle,"message-only owner");
    ResultJobs<int> q;
    constexpr UINT m=WM_APP+836;
    std::promise<void> started,gate;
    auto ready=gate.get_future().share();
    test(q.submit(handle,m,[&](int& v){started.set_value();ready.wait();v=11;},2,65,100),"admission");
    started.get_future().wait();
    test(!q.submit(handle,m,[](int&){},2,36,100),"byte limit includes active job");
    test(q.submit(handle,m,[](int& v){v=22;},2,35,100),"exact byte limit");
    test(!q.submit(handle,m,[](int&){},2),"unread limit");
    for (int i=0;i<3000;++i) {
        q.discard();
        test(q.submit(handle,m,[i](int& v){v=i;}),"supersede");
    }
    gate.set_value();
    test(q.wait(2s) && q.busy(),"worker idle while result still owned");
    auto last=q.take();
    test(last && *last==2999 && !q.take() && !q.busy(),"old reply cannot consume latest generation");
    MSG msg{};
    test(PeekMessageW(&msg,handle,m,m,PM_REMOVE) && !msg.wParam && !msg.lParam && !PeekMessageW(&msg,handle,m,m,PM_REMOVE),"one wake, no raw pointers");
    test(q.submit(handle,m,[](int& v){v=3;throw 1;}) && q.wait(2s),"exception");
    last=q.take();
    test(last && *last==0 && !q.busy(),"no partial result on failure");
    test(q.submit(handle,m,[](int& v){v=4;}) && q.wait(2s) && q.busy(),"outstanding reply held");
    q.discard();
    test(!q.busy() && !q.take(),"dropped notifications cannot retain results");
    DestroyWindow(handle);
    test(q.submit(handle,m,[](int& v){v=5;}) && q.wait(2s) && !q.busy() && !q.take(),"destroyed receiver");
    q.close();
    test(!q.submit(handle,m,[](int&){}),"no submissions after close");
    std::printf("RESULTS: 3000 superseded jobs, byte + count limits, discarded reply, destroyed receiver OK\n");
}
static void bitmaps() {
    UINT w=0,h=0;
    std::vector<uint8_t> out;
    for (auto bits:{24,32}) for (auto sign:{-1,1}) for (auto fmt:{BI_RGB,BI_BITFIELDS}) {
        BITMAPINFOHEADER bi{};
        bi.biSize=sizeof(bi);bi.biWidth=3;bi.biHeight=2*sign;bi.biBitCount=WORD(bits);bi.biPlanes=1;bi.biCompression=fmt;
        const size_t stride=12; // 3 x BGR plus padding, or 3 x BGRA
        const size_t off=sizeof(bi)+(fmt==BI_BITFIELDS?12:0);
        std::vector<uint8_t> data(off+stride*2);
        memcpy(data.data(),&bi,sizeof(bi));
        DWORD masks[]{0xff0000,0x00ff00,0xff};
        if (fmt==BI_BITFIELDS) memcpy(data.data()+sizeof(bi),masks,12);
        data[off]=19;data[off+stride]=42;
        test(readClipboardBitmap(data.data(),data.size(),w,h,out) && w==3 && h==2 && out[0]==(sign<0?19:42) &&
             out[12]==(sign<0?42:19) && out[3]==255,"BGR stride and orientation");
        for(size_t i=0;i<data.size();i++) test(!readClipboardBitmap(data.data(),i,w,h,out),"truncated DIB");
        for (LONG size:{0L,LONG_MIN,LONG_MAX}) {
            bi.biHeight=size;memcpy(data.data(),&bi,sizeof(bi));
            test(!readClipboardBitmap(data.data(),data.size(),w,h,out),"invalid DIB height");
        }
        bi.biWidth=bi.biHeight=16384;memcpy(data.data(),&bi,sizeof(bi));
        test(!readClipboardBitmap(data.data(),data.size(),w,h,out),"pixel budget");
    }
    std::printf("DIB: padded 24/32bpp, orientations, masks, invalid sizes and all truncations OK\n");
}
static void clipTransfers() {
    using R=ClipboardTransfer::Result;
    struct Fake {
        unsigned count=0,emptied=0,closed=0,puts=0,busy=0;
        DWORD seq=10;
        bool failed=false,emptyFail=false,copyDuringOpen=false;
        DWORD sequence(){return seq;}
        bool open(HWND){if(copyDuringOpen)++seq;return ++count>busy;}
        bool empty(){++emptied;return !emptyFail;}
        UINT png(){return 1024;}
        void close(){++closed;}
        bool put(UINT fmt,HGLOBAL data){
            if(failed) return false;
            ++puts;
            auto* p=static_cast<BYTE*>(GlobalLock(data));
            test(p!=nullptr,"transfer locked");
            if(fmt==CF_DIB) {
                auto* h=reinterpret_cast<BITMAPINFOHEADER*>(p);
                test(h->biWidth==3 && h->biHeight==2 && p[sizeof(*h)]==12 && p[sizeof(*h)+12]==0,"bottom-up DIB");
            } else if(fmt==CF_HDROP) {
                auto* df=reinterpret_cast<DROPFILES*>(p);
                auto* paths=reinterpret_cast<const wchar_t*>(p+df->pFiles);
                test(df->fWide && std::wstring(paths)==L"abc" && std::wstring(paths+4)==L"тест" && !paths[9],"file list terminators");
            } else test(fmt==1024 && *p==88,"PNG copy");
            GlobalUnlock(data);
            GlobalFree(data); // test receiver owns accepted handles
            return true;
        }
    };
    HWND owner=reinterpret_cast<HWND>(1);
    for(int mode=0;mode<9;++mode) {
        Fake api;
        ClipboardTransfer x;
        if(mode==0) {
            std::vector<uint8_t> image(24);
            for(unsigned i=0;i<image.size();++i) image[i]=uint8_t(i);
            x.image(std::move(image),3,2,{88});
            api.busy=7;
            for(int i=0;i<7;++i) test(x.write(owner,api)==R::Retry && !api.emptied,"busy retry");
            test(x.write(owner,api)==R::Copied && api.puts==2 && api.closed==1,"image delivered");
        } else if(mode==1) {
            x.image({0},2,2,{1});
            test(x.write(owner,api)==R::Failed && !api.count,"invalid image never clears clipboard");
        } else {
            x.files({L"abc",L"тест"});
            if(mode==2) test(x.write(owner,api)==R::Copied && api.closed==1 && api.puts==1,"file publish");
            if(mode==3) {
                api.busy=1;
                test(x.write(owner,api)==R::Retry,"file retry");
                ++api.seq;
                test(x.write(owner,api)==R::Failed && !api.emptied,"newer copy wins");
            }
            if(mode==4) {api.emptyFail=true;test(x.write(owner,api)==R::Failed && !api.puts && api.closed==1,"denied");}
            if(mode==5) {api.failed=true;test(x.write(owner,api)==R::Failed && api.closed==1,"set failed");}
            if(mode==6) {api.copyDuringOpen=true;test(x.write(owner,api)==R::Failed && !api.emptied && api.closed==1,"race");}
            if(mode==7) {
                api.busy=99;
                for(int i=0;i<7;++i) test(x.write(owner,api)==R::Retry,"bounded retries");
                test(x.write(owner,api)==R::Failed && !api.emptied,"bounded failure");
            }
            if(mode==8) test(x.write(nullptr,api)==R::Failed && !api.count,"owner required");
        }
    }
    std::puts("Transfers: DIB + PNG, multiple paths, busy/denied, newer copy wins; fake clipboard only");
}

static void recordLimits() {
    using namespace tahoe::recording;
    constexpr int64_t day=24*3600*rate;
    for (int64_t base : {0LL,day,day*7}) {
        auto normal=place(base,base+rate/100,480,480);
        test(!normal.reset && !normal.silence && !normal.skip,"small WASAPI jitter");
        auto gap=place(base,base+rate/4,480,480);
        test(!gap.reset && gap.silence==rate/4 && !gap.skip,"short gap");
        auto late=place(base,base-rate,480,480);
        test(!late.reset && late.skip==480 && !late.silence,"late audio");
        auto resume=place(base,base+day/3,480,480);
        test(resume.reset && !resume.silence && !resume.skip,"8 hour suspend");
        test(place(base,base+1,maxSource,480).reset,"source backlog");
    }
    test(!acceptsAudio(-1,0) && acceptsAudio(maxAudio,1535) && !acceptsAudio(maxAudio+1,1) &&
         !acceptsAudio(1,1536) && !acceptsAudio(day,0),"encoder queue caps");
    test(validFrame(7680,4320) && !validFrame(16385,1) && !validFrame(1,0) &&
         !validFrame(-1,1) && !validFrame(10000,5000),"frame bounds");
    test(videoQueue(false,1920,1080)==3 && videoQueue(true,1920,1080)==2 &&
         videoQueue(false,5120,2880)==1 && videoQueue(false,7680,4320)==1,"video budget");
    std::puts("Recorder: jitter/overlap, 8h gap, 7d timestamps, blocked writer, 1080p to 8K");
}

int main() {
    winrt::init_apartment();
    test(focus::parse(-1)==-1 && focus::parse(1.99)==0 && focus::parse(NAN)==0 && focus::parse(INFINITY)==0 &&
         !focus::active(0,100) && focus::active(-1,100) && focus::parse(253402300800.)==0,"Focus parser");
    for(int mins: {15,30,60,120}) {
        auto end=focus::afterMinutes(mins,100);
        test(end==100+60*mins && focus::active(end,end-1) && !focus::active(end,end),"Focus expiry exact");
    }
    {
        MemoryWatch memory;
        test(!memory.next() && !memory.signaled(nullptr),"stopped watcher");
        DWORD before=0,after=0;
        GetProcessHandleCount(GetCurrentProcess(),&before);
        for(int i=0;i<500;++i) {
            memory.start();
            auto low=memory.next();
            test(low && !memory.constrained() && memory.signaled(low) && memory.constrained(),"pressure enters");
            auto high=memory.next();
            test(high && high!=low && !memory.signaled(low) && memory.signaled(high) && !memory.constrained() &&
                 memory.next()==low,"no signaled-handle loop");
        }
        memory.stop();
        GetProcessHandleCount(GetCurrentProcess(),&after);
        test(after<=before+2 && !memory.next(),"notification handles released");
        std::printf("MEMORY: 500 simulated low/high cycles, system handles %lu -> %lu\n",before,after);
    }
    clipTransfers();
    recordLimits();
    noticeStorm();
    asyncSafety();
    callbackLife();
    jobs();
    resultQueues();
    bitmaps();
    winrt::uninit_apartment();
    std::printf("PASS %d stability assertions\n",checks);
}
