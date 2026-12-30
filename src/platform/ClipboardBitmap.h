#pragma once
#include "common.h"

namespace tahoe {
// Parse only the 24/32-bit BGR layouts used by Snipping Tool. Read the
// clipboard while it is locked and keep just the validated pixel rectangle.
inline bool readClipboardBitmap(const void* data,size_t len,UINT& width,UINT& height,std::vector<uint8_t>& bgra) {
    if (!data || len<sizeof(BITMAPINFOHEADER)) return false;
    BITMAPINFOHEADER bi{};
    memcpy(&bi,data,sizeof(bi));
    if ((bi.biSize!=sizeof(BITMAPINFOHEADER) && bi.biSize!=sizeof(BITMAPV4HEADER) && bi.biSize!=sizeof(BITMAPV5HEADER)) ||
        bi.biWidth<=0 || bi.biWidth>32768 || bi.biHeight==0 || bi.biHeight<-32768 || bi.biHeight>32768 || bi.biPlanes!=1 ||
        (bi.biBitCount!=24 && bi.biBitCount!=32) || (bi.biCompression!=BI_RGB && bi.biCompression!=BI_BITFIELDS) ||
        bi.biClrUsed>256) return false;
    const auto* p=static_cast<const uint8_t*>(data);
    const UINT w=UINT(bi.biWidth),h=UINT(std::abs(bi.biHeight)),step=bi.biBitCount/8;
    if (uint64_t(w)*h>48'000'000) return false;
    size_t off=bi.biSize+size_t(bi.biClrUsed)*4;
    if (bi.biCompression==BI_BITFIELDS) {
        DWORD masks[3]{};
        if (len<sizeof(bi)+sizeof(masks)) return false;
        memcpy(masks,p+sizeof(bi),sizeof(masks));
        if (masks[0]!=0x00ff0000 || masks[1]!=0x0000ff00 || masks[2]!=0x000000ff) return false;
        if (bi.biSize==sizeof(bi)) off+=sizeof(masks);
    }
    const size_t stride=(size_t(w)*step+3)&~size_t(3);
    if (off>len || stride*h>len-off) return false;
    bgra.resize(size_t(w)*h*4);
    for (UINT y=0;y<h;++y) {
        auto row=p+off+stride*(bi.biHeight>0?h-1-y:y);
        auto out=bgra.data()+size_t(y)*w*4;
        for (UINT x=0;x<w;++x) {
            out[x*4]=row[x*step];out[x*4+1]=row[x*step+1];out[x*4+2]=row[x*step+2];out[x*4+3]=255;
        }
    }
    width=w;height=h;
    return true;
}
} // namespace tahoe
