#pragma once
#include "common.h"
namespace tahoe::finder {
// The native menu bar is in the shell process. Only view and navigation
// requests cross this boundary. No path, executable, or file operation.
inline constexpr UINT kBrowserCommand=WM_APP+0x341;
inline constexpr wchar_t kBrowserFlags[]=L"TahoeShell.Finder.Commands.289";
enum class Command : UINT {
    NewWindow=1, NewTab, ReopenTab, Next, Previous, CloseTab, Preview,
    Icons, List, Columns, Gallery, Hidden, Refresh, Back, Forward, Up, Recent, Address, Search, Explorer, Folder, Rename, Pack, Inspect, Trash, Properties, Transfer
};
enum Flags : UINT {
    ViewMask=3, HasPreview=4, ShowHidden=8, CanBack=16, CanForward=32, CanUp=64,
    CanSelect=128, CanReopen=256, Several=512, FileSystem=1024, Active=2048,
    LocalFolder=4096, LocalSelection=8192, Single=16384, HasZip=32768, Working=65536
};
inline bool enabled(Command command,UINT flags) {
    if(!(flags&Active)) return false;
    switch(command) {
        case Command::Next:case Command::Previous:return flags&Several;
        case Command::ReopenTab:return flags&CanReopen;
        case Command::Preview:return flags&CanSelect;
        case Command::Up:return flags&CanUp;
        case Command::Back:return flags&CanBack;
        case Command::Forward:return flags&CanForward;
        case Command::Explorer:return flags&FileSystem;
    case Command::Folder:return !(flags&Working) && (flags&LocalFolder);
    case Command::Pack:case Command::Trash:return !(flags&Working) && (flags&LocalSelection);
    case Command::Rename:case Command::Properties:return !(flags&Working) && (flags&Single);
    case Command::Inspect:return !(flags&Working) && (flags&HasZip);
    case Command::Transfer:return flags&Working;
        default:return command>=Command::NewWindow && command<=Command::Explorer;
    }
}
inline bool checked(Command command,UINT flags) {
    if(command==Command::Hidden) return flags&ShowHidden;
    if(command==Command::Preview) return flags&HasPreview;
    return command>=Command::Icons && command<=Command::Gallery &&
           (flags&ViewMask)==UINT(command)-UINT(Command::Icons);
}
} // namespace tahoe::finder
