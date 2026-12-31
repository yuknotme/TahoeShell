#pragma once
#include "core/SpotCommand.h"
#include "platform/SearchService.h"

namespace tahoe::filetags {
struct Tag {
    const wchar_t* key;
    const wchar_t* label;
    unsigned color;
};
inline constexpr Tag palette[]={
    {L"red",L"Красный",0xff453a}, {L"orange",L"Оранжевый",0xff9f0a}, {L"yellow",L"Жёлтый",0xffcc00},
    {L"green",L"Зелёный",0x30d158}, {L"blue",L"Синий",0x0a84ff}, {L"purple",L"Фиолетовый",0xbf5af2},
    {L"gray",L"Серый",0x8e8e93}, {L"work",L"Работа",0x5e5ce6}, {L"personal",L"Личное",0xff375f}
};
struct Record {std::wstring path,key;unsigned mask=0;};
using Records=std::vector<Record>;
constexpr size_t limit=4096;
bool local(const std::wstring& path);
std::wstring identity(const std::wstring& path);
bool read(const std::wstring& root,Records& records);
unsigned mask(const Records& rows,const std::wstring& path);
unsigned matching(std::wstring_view filter);
bool update(const std::wstring& root,const std::wstring& path,int index,Records& result);
struct Moved {std::wstring from,to;};
bool followMoves(const std::wstring& root,const std::vector<Moved>& moves);
bool follow(const std::wstring& root,const std::wstring& oldPath,const std::wstring& newPath);
}
namespace tahoe::spot {
struct QueryContext {
    std::wstring storage;
    std::vector<std::wstring> roots;
    SYSTEMTIME local{};
    bool isolated=false;
};
struct Found {
    std::vector<SearchItem> files;
    bool limited=false,unavailable=false;
};
Found find(const Plan& plan,QueryContext context,const std::function<bool()>& cancel);
bool loadRecipes(const std::wstring& root,std::vector<Recipe>& recipes);
bool writeRecipes(const std::wstring& root,const std::vector<Recipe>& recipes);
} // namespace tahoe::spot
