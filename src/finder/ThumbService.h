#pragma once
#include "finder/FolderModel.h"
#include "platform/IconLoader.h"
#include <map>
#include <set>

namespace tahoe::finder {
void prepareTypeIcons(const std::vector<Item>& items,int px,const std::string& folderColor,std::vector<IconPixels>& out,uint64_t epoch);
uint64_t typeIconEpoch();
std::wstring typeIconKey(const Item& it,int px);
std::wstring ownIconKey(const Item& it,int px);

class ThumbService {
public:
    ThumbService()=default;
    ThumbService(const ThumbService&)=delete;
    ~ThumbService(){stop();}
    void start(HWND notify,ID2D1DeviceContext* d2d);
    void stop();
    ID2D1Bitmap* iconFor(const Item& it,int px,const void* owner,uint64_t generation);
    ID2D1Bitmap* imageFor(const Item& it,int px,const void* owner,uint64_t generation);
    void cancel(const void* owner,uint64_t keepGeneration);
    void deliver();
    void addPrepared(std::vector<IconPixels>& icons);
    size_t pending() const {return requests_.size();}
    void releaseAll();
    size_t bitmaps() const {return bitmaps_.size();}
    size_t bytes() const {return bytes_;}
    void listen(const void* who,std::function<void(const std::wstring&)> fn);
    void unlisten(const void* who);
    static constexpr size_t budget=32ull<<20, limit=512, maxPending=160;

private:
    friend struct FinderTestPeer;
    struct Request {
        std::wstring key;
        std::map<const void*,uint64_t> subscribers;
    };
    struct Entry {
        ComPtr<ID2D1Bitmap> value;
        size_t bytes=0;
        uint64_t used=0;
    };
    ID2D1Bitmap* bitmap(const std::wstring& key);
    void add(const std::wstring& key,int w,int h,const std::vector<uint8_t>& pixels,bool type=false);
    void request(std::wstring key,std::wstring source,int px,const void* owner,uint64_t generation);
    ID2D1DeviceContext* d2d_=nullptr;
    std::map<std::wstring,Entry> bitmaps_;
    std::map<uint64_t,Request> requests_;
    std::map<std::wstring,uint64_t> pending_,failed_;
    size_t bytes_=0;
    uint64_t age_=0;
    IconLoader loader_;
    std::vector<std::pair<const void*,std::function<void(const std::wstring&)>>> listeners_;
};
} // namespace tahoe::finder
