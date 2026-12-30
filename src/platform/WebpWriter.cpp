#include "platform/WebpWriter.h"

#include <algorithm>
#include <array>
#include <queue>
#include <utility>

// Single-frame lossless VP8L, documented by
// https://developers.google.com/speed/webp/docs/webp_lossless_bitstream_specification
// No system WebP encoder, DLL search, network service or shell extension required.
namespace tahoe::shelfops {
namespace {
struct Bits {
    std::vector<uint8_t> out{'R','I','F','F',0,0,0,0,'W','E','B','P','V','P','8','L',0,0,0,0,0x2f};
    unsigned data=0,used=0;
    void put(unsigned v,unsigned n) {
        data|=v<<used;used+=n;
        while(used>=8) {out.push_back(uint8_t(data));data>>=8;used-=8;}
    }
    void patch(unsigned pos,size_t n) {
        for(unsigned i=0;i<4;++i) {out[pos+i]=uint8_t(n);n>>=8;}
    }
    void single(unsigned symbol) {
        put(1,1);put(0,1);put(symbol>1,1);put(symbol,symbol>1?8:1);
    }
};
unsigned reversed(unsigned v,unsigned n) {
    unsigned result=0;
    for(unsigned i=0;i<n;++i) {result=2*result+(v&1);v>>=1;}
    return result;
}
struct Plane {
    std::array<unsigned,256> histogram{},length{},code{};
    void header(Bits& bits,bool green) {
        using Node=std::pair<unsigned,unsigned>;
        std::array<int,511> parent;
        unsigned deepest=0;
        for(unsigned minimum=1;;minimum*=2) {
            parent.fill(-1);
            std::priority_queue<Node,std::vector<Node>,std::greater<Node>> q;
            for(unsigned i=0;i<256;++i) if(histogram[i]) q.emplace(std::max(minimum,histogram[i]),i);
            if(q.size()==1) {bits.single(q.top().second);return;}
            unsigned id=256;
            while(q.size()>1) {
                const auto a=q.top();q.pop();
                const auto b=q.top();q.pop();
                parent[a.second]=parent[b.second]=int(id);
                q.emplace(a.first+b.first,id++);
            }
            deepest=0;
            for(unsigned i=0;i<256;++i) {
                unsigned n=0;
                for(int j=parent[i];j>=0;j=parent[j]) ++n;
                length[i]=n;
                deepest=std::max(deepest,n);
            }
            if(deepest<=15) break;
        }
        unsigned next=0;
        for(unsigned n=1;n<=deepest;++n) {
            next<<=1;
            for(unsigned i=0;i<256;++i) if(length[i]==n) code[i]=reversed(next++,n);
        }
        // Use the complete 4-bit tree for literal lengths 0..15.
        bits.put(0,1);bits.put(15,4);
        for(unsigned i=0;i<19;++i) bits.put(i==0 || i==1 || i==8?0:4,3);
        bits.put(0,1);
        for(auto n:length) bits.put(reversed(n,4),4);
        if(green) for(unsigned i=0;i<24;++i) bits.put(0,4);
    }
    void emit(Bits& bits,uint8_t symbol) const {bits.put(code[symbol],length[symbol]);}
};
} // namespace

std::vector<uint8_t> writeWebp(unsigned width,unsigned height,std::span<const uint8_t> bgra) {
    if(!width || !height || width>16384 || height>16384 || uint64_t(width)*height>16u*1024*1024 ||
       size_t(width)*height*4!=bgra.size()) return {};
    std::array<Plane,4> planes{};
    bool transparent=false;
    // Subtract green, then predict from the pixel on the left, except on the first column.
    auto scan=[&](auto emit) {
        const uint8_t black[4]={0,0,0,255};
        const uint8_t* p=bgra.data();
        for(unsigned y=0;y<height;++y) for(unsigned x=0;x<width;++x,p+=4) {
            const auto* prev=x?p-4:y?p-4*width:black;
            const int dg=p[1]-prev[1];
            emit(uint8_t(dg),uint8_t(p[2]-prev[2]-dg),uint8_t(p[0]-prev[0]-dg),uint8_t(p[3]-prev[3]),p[3]);
        }
    };
    scan([&](uint8_t g,uint8_t r,uint8_t b,uint8_t a,uint8_t rawA) {
        transparent|=rawA!=255;
        ++planes[0].histogram[g];++planes[1].histogram[r];++planes[2].histogram[b];++planes[3].histogram[a];
    });
    Bits bits;
    size_t estimate=1024;
    bits.put(width-1,14);bits.put(height-1,14);bits.put(transparent?1:0,1);bits.put(0,3);
    bits.put(1,1);bits.put(2,2);
    bits.put(1,1);bits.put(0,2);bits.put(7,3);
    bits.put(0,1);
    // Constant predictor image, one-symbol alphabets -> no pixel payload.
    for(unsigned symbol:{1u,0u,0u,255u,0u}) bits.single(symbol);
    bits.put(0,1);bits.put(0,1);bits.put(0,1);
    for(unsigned i=0;i<4;++i) {
        auto& plane=planes[i];
        plane.header(bits,i==0);
        for(unsigned j=0;j<256;++j) estimate+=size_t(plane.histogram[j])*plane.length[j];
    }
    bits.single(0);
    bits.out.reserve(bits.out.size()+estimate/8);
    scan([&](uint8_t g,uint8_t r,uint8_t b,uint8_t a,uint8_t) {
        planes[0].emit(bits,g);planes[1].emit(bits,r);planes[2].emit(bits,b);planes[3].emit(bits,a);
    });
    if(bits.used) bits.put(0,8-bits.used);
    bits.patch(16,bits.out.size()-20);
    if(bits.out.size()&1) bits.out.push_back(0);
    bits.patch(4,bits.out.size()-8);
    return std::move(bits.out);
}
} // namespace tahoe::shelfops
