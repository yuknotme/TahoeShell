// Боковая панель Finder: известные папки и диски (finder/Places.h)
#include "finder/Places.h"
#include "finder/FolderModel.h"

#include <thread>

namespace tahoe::finder {

void loadPlacesAsync(SerialJobs& jobs, PlacesInbox::Ticket ticket) {
    jobs.submit([ticket] {
        if(!ticket.current()) return;
        std::vector<Place> places;
        // «Избранное» [≈ Finder Tahoe]: подписи — как у Mac на языке TahoeShell, а не имена папок Windows
        struct Fav {
            const KNOWNFOLDERID* id;
            const wchar_t* title;
            const char* symbol;
            const wchar_t* mac;
        };
        static const Fav kFav[] = {
            {&FOLDERID_Desktop, L"Рабочий стол", "menubar.dock.rectangle", L"SidebarDesktopFolder"},
            {&FOLDERID_Documents, L"Документы", "doc", L"SidebarDocumentsFolder"},
            {&FOLDERID_Downloads, L"Загрузки", "arrow.down.circle", L"SidebarDownloadsFolder"},
            {&FOLDERID_Pictures, L"Изображения", "photo", L"SidebarPicturesFolder"},
            {&FOLDERID_Music, L"Музыка", "music.note", L"SidebarMusicFolder"},
            {&FOLDERID_Videos, L"Видео", "film", L"SidebarMoviesFolder"},
            {&FOLDERID_Profile, nullptr, "house", L"SidebarHomeFolder"},
        };
        for (const Fav& f : kFav) {
            PWSTR p = nullptr;
            if (FAILED(SHGetKnownFolderPath(*f.id, KF_FLAG_DONT_VERIFY, nullptr, &p)) || !p) {
                CoTaskMemFree(p);
                continue;
            }
            Place pl;
            pl.path = normalizeFolder(p);
            CoTaskMemFree(p);
            if (f.title) {
                pl.title = f.title;
                pl.uiString = true;
            } else {
                pl.title = leafOf(pl.path); // домашняя — именем пользователя, как у Mac
            }
            pl.symbol = f.symbol;
            pl.macIcon = f.mac;
            places.push_back(std::move(pl));
        }
        // «Места»: диски. Сначала — буквами (сразу), потом — с именами томов (сетевой диск может отвечать долго)
        std::vector<size_t> drives;
        const DWORD mask = GetLogicalDrives();
        for (int i = 0; i < 26; ++i) {
            if (!(mask & (1u << i))) continue;
            const std::wstring root = std::wstring(1, wchar_t(L'A' + i)) + L":\\";
            const UINT type = GetDriveTypeW(root.c_str());
            if (type == DRIVE_NO_ROOT_DIR || type == DRIVE_UNKNOWN) continue;
            Place pl;
            pl.path = root;
            pl.title = root.substr(0, 2);
            pl.section = 1;
            pl.symbol = type == DRIVE_REMOTE ? "network" : type == DRIVE_REMOVABLE ? "externaldrive" : type == DRIVE_CDROM ? "opticaldiscdrive"
                                                                                                                          : "internaldrive";
            pl.macIcon = type == DRIVE_REMOTE ? L"SidebarServerDrive" : type == DRIVE_REMOVABLE ? L"SidebarRemovableDisk" : L"SidebarInternalDisk";
            drives.push_back(places.size());
            places.push_back(std::move(pl));
        }
        if(!ticket.send({places,false})) return;
        for (size_t i : drives) {
            if(!ticket.current()) return;
            if(places[i].symbol=="network" || places[i].symbol=="opticaldiscdrive") continue;
            // Имя тома, как его показывает Windows («Локальный диск (C:)», «Data (D:)»); пустой дисковод — без имени
            SHFILEINFOW sfi{};
            if (SHGetFileInfoW(places[i].path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) && sfi.szDisplayName[0])
                places[i].title = sfi.szDisplayName;
        }
        // Второй ответ — всегда (wParam 1): снимок окна ждёт имён дисков
        ticket.send({std::move(places),true});
    });
}

} // namespace tahoe::finder
