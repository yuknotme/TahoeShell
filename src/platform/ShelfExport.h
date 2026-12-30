#pragma once
#include "common.h"

namespace tahoe::shelfops {
enum class Mode {Copy,Zip,Png,Jpeg,Webp};
struct Exported {
    unsigned board=0;
    uint64_t generation=0;
    Mode mode=Mode::Copy;
    size_t requested=0,completed=0;
    bool cancelled=false;
    std::vector<std::wstring> written;
};
bool convertible(const std::wstring& path);
void run(Exported& out,const std::vector<std::wstring>& paths,std::wstring folder={},bool interactive=true);
}
