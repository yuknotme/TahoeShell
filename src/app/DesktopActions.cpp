#include "app/App.h"
#include "platform/Launcher.h"
#include "platform/ExplorerSelection.h"
#include "platform/ShellFileDrag.h"
#include "core/Lang.h"

namespace tahoe {
void App::bindBoard() {
    DesktopBoard::Env e;
    e.dev=&dev_;e.cfg=&cfg_;e.app=wnd_;e.media=&media_;e.icons=&icons_;
    e.wallpaper=[this](int index)->ID3D11Texture2D* {
        if(index<0 || index>=int(backdrops_.size()) || displayUpdating_) return nullptr;
        return backdrops_[index]->wallpaperTexture();
    };
    e.menu=[this](std::vector<MenuItem> items,POINT pos) {
        MonitorInfo m;Backdrop* bg=nullptr;
        if(!sessionLocked_ && menuPlaceAt(pos,m,bg)) menus_.openAt(std::move(items),pos,m,bg);
    };
    e.settings=[this](const std::wstring& key){if(!sessionLocked_) showSettings(key);};
    e.preview=[this](const std::wstring& path) {
        if(!sessionLocked_ && desktopMenu_.onQuickLook) desktopMenu_.onQuickLook({path});
    };
    e.file=[this](const board::File& f,bool reveal) {
        if(!systemTouchAllowed() || sessionLocked_ || quitting_ || f.path.empty()) return;
        if(!f.special && reveal) selectInFolder(f.path);
        else openShellPath(f.path);
    };
    e.shelf=[this](const std::wstring& path) {
        if(!systemTouchAllowed() || !ready_ || sessionLocked_ || quitting_) return;
        if(!island_.acceptSearchFile(path)) searchFeedback(lang::tr(L"Не удалось добавить на полку"));
    };
    e.drag=[this](const std::wstring& path) {
        if(!systemTouchAllowed() || !ready_ || sessionLocked_ || quitting_) return;
        filedrag::copy(path);
    };
    e.openFolder=[this] {
        if(systemTouchAllowed() && !sessionLocked_ && !quitting_) openShellPath(desk::desktopPath());
    };
    e.wallpaperClick=[this](POINT) {
        if(!systemTouchAllowed() || !cfg_.theme().revealDesktopOnClick || sessionLocked_ || quitting_) return;
        bool any=false;
        for(auto& w:tracker_.windows()) if(!w.minimized && IsWindowVisible(w.hwnd) && !IsIconic(w.hwnd)) {any=true;break;}
        if(any || desktopRevealed_) {desktopRevealed_=any;showDesktop('D');}
    };
    e.save=[this](const std::string& key,Json value) {
        if(!systemTouchAllowed() || !ready_ || sessionLocked_ || quitting_ || !key.starts_with("theme.board.")) return;
        for(auto& [name,v]:boardPending_) if(name==key) {v=std::move(value);return;}
        if(boardPending_.empty() && !PostMessageW(wnd_,WM_APP_BOARD_SETTINGS,0,0)) return;
        boardPending_.emplace_back(key,std::move(value));
    };
    board_.init(std::move(e));
    desktopMenu_.boardOptions=[this]{return board_.menuForDesktop();};
}
void App::syncBoard() {
    if(!ready_ || sessionLocked_ || quitting_ || displayUpdating_ || !systemTouchAllowed() || opts_.noUser) {
        board_.stop();return;
    }
    board_.configure(monitors_,memory_.constrained());
}
} // namespace tahoe
