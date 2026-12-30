#include "platform/ShelfExport.h"
#include "platform/WebpWriter.h"
#include "platform/Zip.h"
#include "core/Lang.h"

#include <shlwapi.h>
#include <shlobj.h>

namespace tahoe::shelfops {
namespace {
constexpr UINT pixelLimit=16*1024*1024;
constexpr unsigned maxSourceBytes=64*1024*1024;
std::wstring leaf(const std::wstring& path) {return path.substr(path.find_last_of(L"\\/")+1);}
std::wstring uniquePath(const std::wstring& dir,std::wstring base,const std::wstring& ext) {
    if(base.empty()) base=L"Tahoe";
    if(base.size()>216) base.resize(216);
    if(base.back()>=0xd800 && base.back()<=0xdbff) base.pop_back();
    for(unsigned i=1;i<=1000;++i) {
        auto name=dir+L"\\"+base+(i==1?L"":L" ("+std::to_wstring(i)+L")")+ext;
        if(GetFileAttributesW(name.c_str())==INVALID_FILE_ATTRIBUTES) return name;
    }
    return {};
}
bool storeNew(const std::wstring& dest,const uint8_t* p,size_t n) {
    if(!n || n>96u*1024*1024 || !p || dest.empty()) return false;
    HANDLE h=CreateFileW(dest.c_str(),GENERIC_WRITE|DELETE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE) return false;
    DWORD written=0;
    bool ok=WriteFile(h,p,DWORD(n),&written,nullptr) && written==n && FlushFileBuffers(h);
    if(!ok) {
        FILE_DISPOSITION_INFO remove{TRUE};
        SetFileInformationByHandle(h,FileDispositionInfo,&remove,sizeof(remove));
    }
    CloseHandle(h);
    return ok;
}
bool encode(IWICImagingFactory* wic,const std::wstring& path,Mode mode,UINT width,UINT height,std::vector<uint8_t>& pixels) {
    if(mode==Mode::Webp) {
        auto data=writeWebp(width,height,pixels);
        return storeNew(path,data.data(),data.size());
    }
    const bool jpeg=mode==Mode::Jpeg;
    if(jpeg) {
        // JPEG has no alpha. Composite the straight-alpha pixels over white in place.
        for(size_t i=0;i<pixels.size()/4;++i) {
            const unsigned alpha=pixels[4*i+3];
            for(unsigned c=0;c<3;++c)
                pixels[3*i+c]=uint8_t((pixels[4*i+c]*alpha+255*(255-alpha)+127)/255);
        }
    }
    ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> bag;
    if(FAILED(CreateStreamOnHGlobal(nullptr,TRUE,&stream)) ||
       FAILED(wic->CreateEncoder(jpeg?GUID_ContainerFormatJpeg:GUID_ContainerFormatPng,nullptr,&encoder)) ||
       FAILED(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache)) ||
       FAILED(encoder->CreateNewFrame(&frame,&bag))) return false;
    if (jpeg && bag) {
        wchar_t prop[]=L"ImageQuality";
        PROPBAG2 option{};option.pstrName=prop;
        VARIANT v{};v.vt=VT_R4;v.fltVal=.93f;
        bag->Write(1,&option,&v);
    }
    auto format=jpeg?GUID_WICPixelFormat24bppBGR:GUID_WICPixelFormat32bppBGRA;
    const auto expected=format;
    UINT stride=width*(jpeg?3:4);
    if(FAILED(frame->Initialize(bag.Get())) || FAILED(frame->SetSize(width,height)) ||
       FAILED(frame->SetPixelFormat(&format)) || format!=expected ||
       FAILED(frame->WritePixels(height,stride,stride*height,pixels.data())) ||
       FAILED(frame->Commit()) || FAILED(encoder->Commit())) return false;
    STATSTG st{};HGLOBAL handle=nullptr;
    if(FAILED(stream->Stat(&st,STATFLAG_NONAME)) || st.cbSize.HighPart ||
       FAILED(GetHGlobalFromStream(stream.Get(),&handle)) || st.cbSize.LowPart>GlobalSize(handle)) return false;
    const auto bytes=static_cast<const uint8_t*>(GlobalLock(handle));
    if(!bytes) return false;
    const bool ok=storeNew(path,bytes,st.cbSize.LowPart);
    GlobalUnlock(handle);
    return ok;
}

std::wstring convert(const std::wstring& path,const std::wstring& dest,Mode mode) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if(!convertible(path) || !GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&info) ||
       info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow>maxSourceBytes ||
       (info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)) return {};
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    UINT w=0,h=0;
    if(FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&wic))) ||
       FAILED(wic->CreateDecoderFromFilename(path.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,&decoder)) ||
       FAILED(decoder->GetFrame(0,&frame)) || FAILED(frame->GetSize(&w,&h)) ||
       !w || !h || w>16384 || h>16384 || uint64_t(w)*h>pixelLimit) return {};
    IWICBitmapSource* source=frame.Get();
    ComPtr<IWICBitmapFlipRotator> rotate;
    ComPtr<IWICMetadataQueryReader> meta;
    if(SUCCEEDED(frame->GetMetadataQueryReader(&meta))) {
        PROPVARIANT v{};
        if(FAILED(meta->GetMetadataByName(L"/app1/ifd/{ushort=274}",&v))) meta->GetMetadataByName(L"/ifd/{ushort=274}",&v);
        const auto rotation=v.vt==VT_UI2?v.uiVal:1;
        PropVariantClear(&v);
        constexpr UINT turns[]={0,0,WICBitmapTransformFlipHorizontal,WICBitmapTransformRotate180,WICBitmapTransformFlipVertical,
            WICBitmapTransformRotate90|WICBitmapTransformFlipHorizontal,WICBitmapTransformRotate90,
            WICBitmapTransformRotate270|WICBitmapTransformFlipHorizontal,WICBitmapTransformRotate270};
        if(rotation>=2 && rotation<=8) {
            if(FAILED(wic->CreateBitmapFlipRotator(&rotate)) ||
               FAILED(rotate->Initialize(frame.Get(),WICBitmapTransformOptions(turns[rotation]))) ||
               FAILED(rotate->GetSize(&w,&h)) || !w || !h || w>16384 || h>16384 || uint64_t(w)*h>pixelLimit) return {};
            source=rotate.Get();
        }
    }
    if(FAILED(wic->CreateFormatConverter(&converter)) ||
       FAILED(converter->Initialize(source,GUID_WICPixelFormat32bppBGRA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom))) return {};
    std::vector<uint8_t> pixels(size_t(w)*h*4);
    if(FAILED(converter->CopyPixels(nullptr,w*4,UINT(pixels.size()),pixels.data()))) return {};
    converter.Reset();rotate.Reset();meta.Reset();frame.Reset();decoder.Reset();
    auto base=leaf(path);
    if(const auto dot=base.rfind(L'.');dot!=base.npos) base.resize(dot);
    const auto next=uniquePath(dest,base,mode==Mode::Png?L".png":mode==Mode::Webp?L".webp":L".jpg");
    if(next.empty() || !encode(wic.Get(),next,mode,w,h,pixels)) return {};
    return next;
}

std::wstring choose(bool& cancelled) {
    cancelled=false;
    ComPtr<IFileOpenDialog> dlg;
    FILEOPENDIALOGOPTIONS opts{};
    if(FAILED(CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dlg))) ||
       FAILED(dlg->GetOptions(&opts)) || FAILED(dlg->SetOptions(opts|FOS_PICKFOLDERS|FOS_PATHMUSTEXIST|
       FOS_FORCEFILESYSTEM|FOS_NOCHANGEDIR|FOS_DONTADDTORECENT))) return {};
    dlg->SetTitle(lang::tr(L"Куда сохранить с полки?").c_str());
    const auto r=dlg->Show(nullptr);
    if(r==HRESULT_FROM_WIN32(ERROR_CANCELLED)) cancelled=true;
    if(FAILED(r)) return {};
    ComPtr<IShellItem> folder;
    PWSTR raw=nullptr;
    if(FAILED(dlg->GetResult(&folder)) || FAILED(folder->GetDisplayName(SIGDN_FILESYSPATH,&raw)) || !raw) return {};
    std::wstring result=raw;
    CoTaskMemFree(raw);
    return result;
}
bool copyAll(const std::wstring& folder,const std::vector<std::wstring>& paths,bool interactive) {
    ComPtr<IFileOperation> files;
    ComPtr<IShellItem> to;
    if(FAILED(SHCreateItemFromParsingName(folder.c_str(),nullptr,IID_PPV_ARGS(&to))) ||
       FAILED(CoCreateInstance(CLSID_FileOperation,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&files)))) return false;
    const DWORD flags=FOF_RENAMEONCOLLISION|FOFX_PRESERVEFILEEXTENSIONS|
                      FOFX_EARLYFAILURE|FOF_NOCONFIRMMKDIR|FOF_NOERRORUI|(interactive?0:FOF_SILENT|FOF_NOCONFIRMATION);
    if(FAILED(files->SetOperationFlags(flags))) return false;
    for(const auto& p:paths) {
        ComPtr<IShellItem> src;
        if(FAILED(SHCreateItemFromParsingName(p.c_str(),nullptr,IID_PPV_ARGS(&src))) ||
           FAILED(files->CopyItem(src.Get(),to.Get(),nullptr,nullptr))) return false;
    }
    const auto result=files->PerformOperations();
    BOOL aborted=TRUE;
    return SUCCEEDED(files->GetAnyOperationsAborted(&aborted)) && !aborted && SUCCEEDED(result);
}
} // namespace

bool convertible(const std::wstring& path) {
    auto pos=path.rfind(L'.');
    if(pos==path.npos) return false;
    const auto ext=toLower(path.substr(pos));
    for(auto value:{L".bmp",L".jpg",L".jpeg",L".png",L".gif",L".webp",L".heic",L".heif",L".avif",L".tif",L".tiff",L".jfif"})
        if(ext==value) return true;
    return false;
}

void run(Exported& out,const std::vector<std::wstring>& paths,std::wstring folder,bool interactive) {
    out.requested=paths.size();
    out.completed=0;out.cancelled=false;out.written.clear();
    if(paths.empty() || paths.size()>200) return;
    if(folder.empty() && interactive) folder=choose(out.cancelled);
    if(folder.empty()) return;
    const auto attr=GetFileAttributesW(folder.c_str());
    if(attr==INVALID_FILE_ATTRIBUTES || !(attr&FILE_ATTRIBUTE_DIRECTORY)) return;
    if(out.mode==Mode::Copy) {
        if(copyAll(folder,paths,interactive)) out.completed=out.requested;
        return;
    }
    struct Progress {
        ULONGLONG start=GetTickCount64();
        ComPtr<IProgressDialog> dialog;
        bool tried=false;
        ~Progress(){if(dialog)dialog->StopProgressDialog();}
        bool stopped() const {return dialog && dialog->HasUserCancelled();}
        void report(uint64_t done,uint64_t total,const std::wstring& name) {
            if(!tried && GetTickCount64()-start>650) {
                tried=true;
                if(SUCCEEDED(CoCreateInstance(CLSID_ProgressDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dialog)))) {
                    dialog->SetTitle(lang::tr(L"Сохранение с полки").c_str());
                    dialog->StartProgressDialog(nullptr,nullptr,PROGDLG_NORMAL|PROGDLG_AUTOTIME,nullptr);
                }
            }
            if(!dialog) return;
            dialog->SetProgress64(done,std::max<uint64_t>(total,1));
            if(!name.empty()) dialog->SetLine(1,name.c_str(),TRUE,nullptr);
        }
    } meter;
    if(out.mode==Mode::Zip) {
        const auto dest=uniquePath(folder,paths.size()==1?leaf(paths.front()):lang::tr(L"Архив"),L".zip");
        if(dest.empty()) return;
        std::wstring error;
        zip::Progress progress;
        progress.requireNew=true;
        if(interactive) {
            progress.update=[&](auto done,auto total,const auto& name){meter.report(done,total,name);};
            progress.cancelled=[&]{return out.cancelled=meter.stopped();};
        }
        if(zip::create(dest,paths,progress,error)) {out.written.push_back(dest);out.completed=out.requested;}
        return;
    }
    size_t done=0;
    for (const auto& path:paths) {
        if(interactive) meter.report(done++,paths.size(),leaf(path));
        if(meter.stopped()){out.cancelled=true;break;}
        auto file=convert(path,folder,out.mode);
        if(file.empty()) continue;
        out.written.push_back(std::move(file));
        ++out.completed;
    }
}
} // namespace tahoe::shelfops
