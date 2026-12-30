#pragma once
#include "common.h"
#include <shlobj.h>

namespace tahoe {

// Prepare large images off the UI thread. On the owner thread only transfer
// the handles, with a short timer retry if another app owns the clipboard.
// Ownership passes to Windows per format and only on successful SetClipboardData.
class ClipboardTransfer final {
    struct Payload {
        HGLOBAL data=nullptr;
        ~Payload() { if (data) GlobalFree(data); }
        template<class Fill> bool init(size_t n,Fill fill) {
            if (data || !n || n>(256ull<<20)) return false;
            auto h=GlobalAlloc(GMEM_MOVEABLE|GMEM_ZEROINIT,n);
            if (!h) return false;
            auto p=static_cast<uint8_t*>(GlobalLock(h));
            if (!p) { GlobalFree(h);return false; }
            fill(p);
            SetLastError(ERROR_SUCCESS);
            if (GlobalUnlock(h) || GetLastError()!=ERROR_SUCCESS) { GlobalFree(h);return false; }
            data=h;
            return true;
        }
        template<class Api> bool send(Api& api,UINT fmt) {
            if (!data || !fmt || !api.put(fmt,data)) return false;
            data=nullptr;
            return true;
        }
    };
    struct Windows {
        DWORD sequence() { return GetClipboardSequenceNumber(); }
        bool open(HWND owner) { return OpenClipboard(owner)!=FALSE; }
        bool empty() { return EmptyClipboard()!=FALSE; }
        bool put(UINT fmt,HGLOBAL h) {return SetClipboardData(fmt,h)!=nullptr;}
        UINT png() { return RegisterClipboardFormatW(L"PNG"); }
        void close() {CloseClipboard();}
    };
    Payload dib_,png_,files_;
    DWORD sequence_=0;
    unsigned attempts_=0;
    bool requested_=false;
public:
    enum class Result { Skip, Retry, Failed, Copied };
    ClipboardTransfer()=default;
    ClipboardTransfer(const ClipboardTransfer&)=delete;
    ClipboardTransfer& operator=(const ClipboardTransfer&)=delete;

    void image(std::vector<uint8_t>&& bgra,UINT w,UINT h,const std::vector<uint8_t>& png) {
        requested_=true;
        if (!w || !h || w>65535 || h>65535 || uint64_t(w)*h>64'000'000 || size_t(w)*h*4>bgra.size()) return;
        const size_t stride=size_t(w)*4;
        dib_.init(sizeof(BITMAPINFOHEADER)+stride*h,[&](uint8_t* p) {
            BITMAPINFOHEADER bi{sizeof(BITMAPINFOHEADER),LONG(w),LONG(h),1,32,BI_RGB,DWORD(stride*h)};
            memcpy(p,&bi,sizeof(bi));
            for (UINT y=0;y<h;++y) memcpy(p+sizeof(bi)+stride*(h-1-y),bgra.data()+stride*y,stride);
        });
        std::vector<uint8_t>().swap(bgra);
        png_.init(png.size(),[&](uint8_t* p) { memcpy(p,png.data(),png.size()); });
    }
    void files(const std::vector<std::wstring>& paths) {
        requested_=true;
        if (paths.empty()) return;
        size_t n=1;
        for (auto& path:paths) {
            if (path.empty() || path.size()>32767 || path.find(L'\0')!=std::wstring::npos) return;
            n+=path.size()+1;
            if (n>(4u<<20)) return;
        }
        files_.init(sizeof(DROPFILES)+n*sizeof(wchar_t),[&](uint8_t* p) {
            auto df=reinterpret_cast<DROPFILES*>(p);
            df->pFiles=sizeof(DROPFILES);
            df->fWide=TRUE;
            p+=sizeof(DROPFILES);
            for (auto& path:paths) {
                const auto bytes=(path.size()+1)*sizeof(wchar_t);
                memcpy(p,path.c_str(),bytes);
                p+=bytes;
            }
        });
    }
    template<class Api> Result write(HWND owner,Api& api) {
        if (!requested_) return Result::Skip;
        if (!owner || (!dib_.data && !png_.data && !files_.data)) return Result::Failed;
        const auto seq=api.sequence();
        if (!attempts_) sequence_=seq;
        if (sequence_ && seq!=sequence_) return Result::Failed; // newer copy won
        if (!api.open(owner)) return ++attempts_<8?Result::Retry:Result::Failed;
        bool ok=false;
        const auto fmt=png_.data?api.png():0;
        if ((!sequence_ || api.sequence()==sequence_) && (dib_.data || files_.data || fmt) && api.empty()) {
            ok=files_.send(api,CF_HDROP);
            if (dib_.send(api,CF_DIB)) ok=true;
            if (png_.send(api,fmt)) ok=true;
        }
        api.close();
        return ok?Result::Copied:Result::Failed;
    }
    Result write(HWND owner) {Windows api;return write(owner,api);}
};
} // namespace tahoe
