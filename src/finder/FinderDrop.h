#pragma once
#include "finder/FileWork.h"

namespace tahoe::finder::files {
struct Receiver {
    std::function<bool(POINT,bool)> hover;
    std::function<void()> leave;
    std::function<bool(POINT,std::vector<Source>,DWORD)> receive;
    ComPtr<IDropTarget> target;
    std::shared_ptr<std::atomic_bool> live;
    HWND window=nullptr;
    Receiver()=default;
    Receiver(const Receiver&)=delete;
    ~Receiver() {detach();}
    bool attach(HWND hwnd);
    void detach();
};
bool offered(IDataObject* data);
bool crossesDrives(const std::vector<Source>& items,const std::wstring& destination);
bool transferData(IDataObject* data,std::vector<Source>& items,bool& cut);
} // namespace tahoe::finder::files
