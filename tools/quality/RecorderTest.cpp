// Encoder and publication test. No monitor, microphone, speakers or desktop.
#include "platform/ScreenRecorder.cpp"
#include <filesystem>
#include <cstdio>
#include <fstream>

namespace {
using namespace tahoe;
namespace fs=std::filesystem;
int checks=0;
void verify(bool ok, const char* what) {
    ++checks;
    if (!ok) { std::fprintf(stderr,"FAIL recorder %s\n",what); std::exit(1); }
}
void must(HRESULT hr,const char* what) {
    if (FAILED(hr)) std::fprintf(stderr,"%s 0x%08x\n",what,unsigned(hr));
    verify(SUCCEEDED(hr),what);
}

void decodeGif(const fs::path& file) {
    ComPtr<IWICImagingFactory> factory;
    must(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)),"wic");
    ComPtr<IWICBitmapDecoder> dec;
    must(factory->CreateDecoderFromFilename(file.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnLoad,&dec),"decode gif");
    UINT count=0;
    must(dec->GetFrameCount(&count),"GIF count");
    verify(count==8,"GIF frame count");
    for (UINT i=0;i<count;++i) {
        ComPtr<IWICBitmapFrameDecode> f;
        must(dec->GetFrame(i,&f),"GIF frame");
        UINT w=0,h=0;
        must(f->GetSize(&w,&h),"GIF size");
        verify(w==160 && h==90,"GIF scaled");
        ComPtr<IWICMetadataQueryReader> r;
        must(f->GetMetadataQueryReader(&r),"metadata");
        PROPVARIANT v{};
        must(r->GetMetadataByName(L"/grctlext/Delay",&v),"delay");
        verify(v.vt==VT_UI2 && v.uiVal==10,"GIF delay 100ms");
        PropVariantClear(&v);
        std::vector<BYTE> row(w);
        WICRect sample{0,0,int(w),1};
        must(f->CopyPixels(&sample,w,w,row.data()),"read GIF");
    }
}
void decodeMp4(const fs::path& file) {
    ComPtr<IMFSourceReader> reader;
    must(MFCreateSourceReaderFromURL(file.c_str(),nullptr,&reader),"read MP4");
    PROPVARIANT value{};
    must(reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE,MF_PD_DURATION,&value),"duration");
    verify(value.vt==VT_UI8 && value.uhVal.QuadPart>=7'000'000 && value.uhVal.QuadPart<=10'000'000,"MP4 duration");
    PropVariantClear(&value);
    ComPtr<IMFMediaType> t;
    must(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM,0,&t),"audio stream");
    GUID type{};
    must(t->GetGUID(MF_MT_SUBTYPE,&type),"AAC");
    verify(type==MFAudioFormat_AAC,"silence encoded");
    t.Reset();
    must(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,0,&t),"video stream");
    UINT32 w=0,h=0;
    must(MFGetAttributeSize(t.Get(),MF_MT_FRAME_SIZE,&w,&h),"size");
    verify(w==320 && h==180,"MP4 size");
    must(t->GetGUID(MF_MT_SUBTYPE,&type),"video type");
    verify(type==MFVideoFormat_H264,"H264");
    t.Reset();
    must(MFCreateMediaType(&t),"type");
    must(t->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video),"video");
    must(t->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_NV12),"NV12");
    must(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,nullptr,t.Get()),"decoder");
    unsigned count=0;
    for (unsigned i=0;i<32;++i) {
        DWORD flags=0;
        ComPtr<IMFSample> sample;
        must(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM,0,nullptr,&flags,nullptr,&sample),"decode H264");
        if (sample) ++count;
        if (flags&MF_SOURCE_READERF_ENDOFSTREAM) break;
    }
    verify(count==8,"MP4 frame count");
}

void encode(const fs::path& root,bool gif) {
    Session s;
    s.result=std::make_unique<RecordResult>();
    const auto part=root/(gif?L"record.part.gif":L"record.part.mp4");
    const auto dest=root/(gif?L"result.gif":L"result.mp4");
    const std::string original="previous data";
    if (gif) std::ofstream(dest,std::ios::binary)<<original; // collision during export
    s.destination=dest.wstring();
    s.req.path=part.wstring();
    s.req.gif=gif;
    s.req.fps=10;
    s.cropW=320; s.cropH=180;
    s.outW=gif?160:320; s.outH=gif?90:180;
    s.t0=now100ns();
    s.requestStop(s.t0+8*kSecond/10);
    s.videoDone=s.audioDone=true;
    std::vector<BYTE> pixels(s.cropW*s.cropH*4);
    for (int i=0;i<8;++i) {
        for (UINT y=0;y<s.cropH;++y) for (UINT x=0;x<s.cropW;++x) {
            auto* p=pixels.data()+(y*s.cropW+x)*4;
            p[0]=BYTE(x%256);p[1]=BYTE(y);p[2]=BYTE(24*i);p[3]=255;
        }
        VideoFrame f;
        f.t=i*kSecond/10;
        if (gif) f.bgra=pixels;
        else {
            BYTE* p=nullptr;
            must(MFCreateMemoryBuffer(DWORD(pixels.size()),&f.buffer),"MF buffer");
            must(f.buffer->Lock(&p,nullptr,nullptr),"lock");
            std::memcpy(p,pixels.data(),pixels.size());
            must(f.buffer->Unlock(),"unlock");
            must(f.buffer->SetCurrentLength(DWORD(pixels.size())),"length");
            s.audio.push_back(AudioChunk{i*kRate/10,std::vector<int16_t>(2*kRate/10,0)});
        }
        s.video.push_back(std::move(f)); // isolated prefilled encoder input
    }
    bool finalized=false;
    std::thread encoder(encoderThread,&s,!gif,&finalized);
    encoder.join();
    publishRecording(&s,finalized,L"",8);
    if (!s.error.empty()) std::fprintf(stderr,"encoder: %s\n",narrow(s.error).c_str());
    verify(finalized && s.result->ok && s.result->seconds==.8,"published");
    verify(fs::file_size(s.result->path)>128,"result nonempty");
    if (gif) {
        verify(s.result->path==part && fs::file_size(dest)==original.size(),"destination preserved");
        decodeGif(s.result->path);
    } else {
        verify(s.result->path==dest && !fs::exists(part),"renamed");
        decodeMp4(s.result->path);
    }
    ScreenRecorder recorder;
    RecordRequest req;
    req.path=dest.wstring();
    req.systemAudio=req.microphone=false;
    std::wstring error;
    verify(!recorder.start(req,nullptr,&error) && error==L"файл уже существует" &&
           !recorder.busy() && !recorder.takeResult(),"reject existing before access");
    std::printf("Encoded and read back %s, 8 frames, 800ms, no overwrite OK\n",gif?"GIF":"H.264 + silent AAC");
    fs::remove(dest);
    if (gif) fs::remove(part);
}
}

int main() {
    winrt::init_apartment();
    must(MFStartup(MF_VERSION,MFSTARTUP_FULL),"MF");
    const auto root=fs::current_path()/(L"recorder-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    verify(fs::create_directory(root),"fresh folder");
    {
        Session s;
        s.cropW=7680; s.cropH=4320;
        for (int i=0;i<100000;++i) pushFrame(&s,VideoFrame{i});
        verify(s.video.size()==1 && s.droppedFrames==99999 && s.video.front().t==99999,"slow encoder");
        AudioSource src;
        src.tmpOut.assign(960,.125f);
        for (int i=0;i<10000;++i) {
            src.place(int64_t(i)*480);
            verify(src.avail()<=recording::maxSource,"live fifo");
        }
        const auto resume=8LL*3600*kRate;
        src.place(resume);
        verify(src.avail()==480 && src.pos==resume && src.fifo.size()==960,"8h resume");
        std::vector<float> mix(960);
        src.take(resume,480,mix.data());
        verify(mix.front()==.125f && mix.back()==.125f && !src.avail(),"resumed packet");
        s.req.path=(root/L"failed.part.mp4").wstring();
        std::ofstream(fs::path(s.req.path))<<"test";
        s.result=std::make_unique<RecordResult>();
        publishRecording(&s,false,L"test failure",0);
        verify(!s.result->ok && !fs::exists(s.req.path),"remove failed work file");
    }
    encode(root,true);
    encode(root,false);
    verify(fs::remove(root),"no leftovers");
    MFShutdown();
    winrt::uninit_apartment();
    std::printf("PASS %d recorder assertions\n",checks);
}
