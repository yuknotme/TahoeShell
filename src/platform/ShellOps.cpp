#include "platform/ShellOps.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/UiSounds.h"
#include "platform/Zip.h"

#include <shlwapi.h>

namespace tahoe::shellops {

namespace {

bool isDir(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

std::wstring parentOf(const std::wstring& p) {
    const size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? std::wstring() : p.substr(0, s);
}

std::wstring nameOf(const std::wstring& p) {
    const size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

// Имя без расширения и расширение (у папки — всё имя, расширения нет)
void splitName(const std::wstring& path, std::wstring& stem, std::wstring& ext) {
    stem = nameOf(path);
    ext.clear();
    if (isDir(path)) return;
    const size_t dot = stem.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) {
        ext = stem.substr(dot);
        stem = stem.substr(0, dot);
    }
}

// «X suffix», «X suffix 2»… — первое свободное имя в папке dir
std::wstring uniqueName(const std::wstring& dir, const std::wstring& stem, const std::wstring& suffix, const std::wstring& ext) {
    for (int i = 1; i < 10000; ++i) {
        std::wstring name = stem + suffix + (i > 1 ? L" " + std::to_wstring(i) : L"") + ext;
        if (!exists(dir + L"\\" + name)) return name;
    }
    return stem + suffix + ext;
}

ComPtr<IShellItem> itemOf(const std::wstring& parsing) {
    ComPtr<IShellItem> si;
    SHCreateItemFromParsingName(parsing.c_str(), nullptr, IID_PPV_ARGS(&si));
    return si;
}

ComPtr<IShellItemArray> arrayOf(const std::vector<std::wstring>& paths) {
    std::vector<PIDLIST_ABSOLUTE> pidls;
    for (const auto& p : paths) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (SUCCEEDED(SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, nullptr))) pidls.push_back(pidl);
    }
    ComPtr<IShellItemArray> arr;
    if (!pidls.empty()) SHCreateShellItemArrayFromIDLists((UINT)pidls.size(), const_cast<PCIDLIST_ABSOLUTE_ARRAY>(pidls.data()), &arr);
    for (auto p : pidls) CoTaskMemFree(p);
    return arr;
}

ComPtr<IFileOperation> fileOp(HWND owner, DWORD flags) {
    ComPtr<IFileOperation> op;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) return nullptr;
    op->SetOperationFlags(flags);
    if (owner) op->SetOwnerWindow(owner);
    return op;
}

bool shellExecute(const wchar_t* verb, const std::wstring& file, const std::wstring& params = {}, const std::wstring& dir = {}) {
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOASYNC;
    sei.lpVerb = verb;
    sei.lpFile = file.c_str();
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
    sei.lpDirectory = dir.empty() ? nullptr : dir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

std::wstring lowerExt(const std::wstring& path) {
    std::wstring e = PathFindExtensionW(path.c_str());
    CharLowerBuffW(e.data(), (DWORD)e.size());
    return e;
}

} // namespace

bool open(const std::vector<std::wstring>& parsing) {
    bool ok = true;
    for (const auto& p : parsing) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, nullptr))) {
            ok = false;
            continue;
        }
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_NOASYNC;
        sei.lpIDList = pidl;
        sei.nShow = SW_SHOWNORMAL;
        ok &= ShellExecuteExW(&sei) != FALSE;
        CoTaskMemFree(pidl);
    }
    return ok;
}

bool trash(const std::vector<std::wstring>& paths, HWND owner) {
    DWORD flags = FOF_ALLOWUNDO | FOFX_ADDUNDORECORD | FOFX_RECYCLEONDELETE;
    // Подтверждение — как у Проводника: по настройке «Запрашивать подтверждение удаления» (свойства Корзины)
    SHELLSTATEW ss{};
    SHGetSetSettings(&ss, SSF_NOCONFIRMRECYCLE, FALSE);
    if (ss.fNoConfirmRecycle) flags |= FOF_NOCONFIRMATION;
    ComPtr<IFileOperation> op = fileOp(owner, flags);
    ComPtr<IShellItemArray> arr = arrayOf(paths);
    if (!op || !arr || FAILED(op->DeleteItems(arr.Get()))) return false;
    return SUCCEEDED(op->PerformOperations());
}

std::vector<std::wstring> duplicate(const std::vector<std::wstring>& paths, HWND owner) {
    std::vector<std::wstring> out;
    ComPtr<IFileOperation> op = fileOp(owner, FOF_ALLOWUNDO | FOFX_ADDUNDORECORD | FOF_NOCONFIRMMKDIR);
    if (!op) return out;
    for (const auto& p : paths) {
        ComPtr<IShellItem> src = itemOf(p), dst = itemOf(parentOf(p));
        if (!src || !dst) continue;
        std::wstring stem, ext;
        splitName(p, stem, ext);
        const std::wstring name = uniqueName(parentOf(p), stem, L" " + lang::tr(L"копия"), ext);
        if (SUCCEEDED(op->CopyItem(src.Get(), dst.Get(), name.c_str(), nullptr))) out.push_back(parentOf(p) + L"\\" + name);
    }
    if (out.empty() || FAILED(op->PerformOperations())) out.clear();
    return out;
}

std::vector<std::wstring> makeAliases(const std::vector<std::wstring>& paths) {
    std::vector<std::wstring> out;
    for (const auto& p : paths) {
        ComPtr<IShellLinkW> link;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) continue;
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, nullptr))) continue;
        link->SetIDList(pidl);
        CoTaskMemFree(pidl);
        link->SetWorkingDirectory(parentOf(p).c_str());
        // Подпись — всё имя, как его видно («отчёт.pdf псевдоним»); .lnk Windows не показывает
        const std::wstring name = uniqueName(parentOf(p), nameOf(p), L" " + lang::tr(L"псевдоним"), L".lnk");
        const std::wstring lnk = parentOf(p) + L"\\" + name;
        ComPtr<IPersistFile> file;
        if (SUCCEEDED(link.As(&file)) && SUCCEEDED(file->Save(lnk.c_str(), TRUE))) {
            SHChangeNotify(SHCNE_CREATE, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, lnk.c_str(), nullptr);
            out.push_back(lnk);
        }
    }
    return out;
}

std::wstring compress(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return {};
    // Finder: один объект — «Имя.zip» (у файла — с его расширением: «отчёт.pdf.zip»), несколько — «Архив.zip»
    const std::wstring base = paths.size() == 1 ? nameOf(paths.front()) : lang::tr(L"Архив");
    // Рядом с первым объектом. Значки «общего» рабочего стола (для всех пользователей) лежат там, куда пишет только
    // администратор, — тогда архив на свой рабочий стол
    std::vector<std::wstring> dirs{parentOf(paths.front())};
    PWSTR desktop = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop))) dirs.push_back(desktop);
    CoTaskMemFree(desktop);
    std::wstring zipPath;
    for (const std::wstring& dir : dirs) {
        const std::wstring p = dir + L"\\" + uniqueName(dir, base, L"", L".zip");
        HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr); // занять имя
        if (h == INVALID_HANDLE_VALUE) continue;
        CloseHandle(h);
        zipPath = p;
        break;
    }
    if (zipPath.empty()) {
        MessageBoxW(nullptr, lang::trf(L"Не удалось создать архив рядом с {0}.", {lang::quoted(nameOf(paths.front()))}).c_str(), lang::tr(L"Сжатие").c_str(),
                    MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
        return {};
    }
    // Ход — окно Windows с «Отмена»: только если сжатие идёт дольше секунды (мелочь, как у Finder, — сразу).
    // Владельца нет: окно рабочего стола — чужой процесс, его нельзя ни блокировать, ни связывать с нашим вводом
    ComPtr<IProgressDialog> dlg;
    const ULONGLONG start = GetTickCount64();
    zip::Progress progress;
    progress.update = [&](uint64_t done, uint64_t total, const std::wstring& name) {
        if (!dlg && GetTickCount64() - start > 1000 &&
            SUCCEEDED(CoCreateInstance(CLSID_ProgressDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
            dlg->SetTitle(lang::tr(L"Сжатие").c_str());
            dlg->SetLine(1, lang::trf(L"Сжатие в {0}", {lang::quoted(nameOf(zipPath))}).c_str(), FALSE, nullptr);
            dlg->StartProgressDialog(nullptr, nullptr, PROGDLG_NORMAL | PROGDLG_AUTOTIME | PROGDLG_NOMINIMIZE, nullptr);
        }
        if (!dlg) return;
        dlg->SetProgress64(done, std::max<uint64_t>(total, 1));
        if (!name.empty()) dlg->SetLine(2, name.c_str(), TRUE, nullptr);
    };
    progress.cancelled = [&] { return dlg && dlg->HasUserCancelled(); };
    std::wstring error;
    const bool ok = zip::create(zipPath, paths, progress, error);
    if (dlg) dlg->StopProgressDialog();
    if (!ok) {
        DeleteFileW(zipPath.c_str());
        TLOG("compress: %s", error.empty() ? "cancelled" : narrow(error).c_str());
        if (!error.empty())
            MessageBoxW(nullptr, lang::trf(L"Не удалось сжать: {0}", {error}).c_str(), lang::tr(L"Сжатие").c_str(), MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
        return {};
    }
    SHChangeNotify(SHCNE_CREATE, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, zipPath.c_str(), nullptr);
    return zipPath;
}

std::wstring newFolder(const std::wstring& parent) {
    const std::wstring name = uniqueName(parent, lang::trc(L"имя", L"Новая папка"), L"", L"");
    const std::wstring path = parent + L"\\" + name;
    if (!CreateDirectoryW(path.c_str(), nullptr)) return {};
    // Сразу сообщить Проводнику — значок появится на рабочем столе без задержки
    SHChangeNotify(SHCNE_MKDIR, SHCNF_PATHW | SHCNF_FLUSH, path.c_str(), nullptr);
    return path;
}

ComPtr<IDataObject> fileData(const std::vector<std::wstring>& paths,bool cut) {
    ComPtr<IShellItemArray> arr=arrayOf(paths);
    ComPtr<IDataObject> data;
    DWORD count=0;
    if(!arr || FAILED(arr->GetCount(&count)) || count!=paths.size() ||
       FAILED(arr->BindToHandler(nullptr,BHID_DataObject,IID_PPV_ARGS(&data)))) return {};
    FORMATETC fe{(CLIPFORMAT)RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT),nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};
    STGMEDIUM stg{TYMED_HGLOBAL};
    stg.hGlobal=GlobalAlloc(GMEM_MOVEABLE,sizeof(DWORD));
    if(!stg.hGlobal) return {};
    auto ptr=static_cast<DWORD*>(GlobalLock(stg.hGlobal));
    if(!ptr) {ReleaseStgMedium(&stg);return {};}
    *ptr=cut?DROPEFFECT_MOVE:DROPEFFECT_COPY;
    GlobalUnlock(stg.hGlobal);
    if(FAILED(data->SetData(&fe,&stg,TRUE))) {ReleaseStgMedium(&stg);return {};}
    return data;
}

bool copyToClipboard(const std::vector<std::wstring>& paths, bool cut) {
    auto data=fileData(paths,cut);
    if(!data || FAILED(OleSetClipboard(data.Get()))) return false;
    return SUCCEEDED(OleFlushClipboard());
}

bool copyText(const std::wstring& text, HWND owner) {
    if (text.empty()) return false;
    const size_t bytes = (text.size()+1)*sizeof(wchar_t);
    HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE,bytes);
    if (!data) return false;
    void* out = GlobalLock(data);
    if (!out) { GlobalFree(data); return false; }
    memcpy(out,text.c_str(),bytes);
    GlobalUnlock(data);
    // В worker STA нет активного окна. Для передачи владения нужен HWND.
    HWND temp = nullptr;
    if (!owner) owner = GetActiveWindow();
    if (!owner) owner = temp = CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
    bool ok = false;
    if (owner && OpenClipboard(owner)) {
        ok = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT,data) != nullptr;
        CloseClipboard();
    }
    if (temp) DestroyWindow(temp);
    if (!ok) GlobalFree(data);
    return ok;
}

bool copyPathsAsText(const std::vector<std::wstring>& paths) {
    std::wstring text;
    for (const auto& p : paths) text += (text.empty() ? L"" : L"\r\n") + (L"\"" + p + L"\"");
    return copyText(text);
}

bool clipboardHasFiles() {
    return IsClipboardFormatAvailable(CF_HDROP) || IsClipboardFormatAvailable(RegisterClipboardFormatW(CFSTR_SHELLIDLIST));
}

bool paste(const std::wstring& folder, HWND owner) {
    ComPtr<IDataObject> data;
    if (FAILED(OleGetClipboard(&data)) || !data) return false;
    ComPtr<IShellItemArray> arr;
    if (FAILED(SHCreateShellItemArrayFromDataObject(data.Get(), IID_PPV_ARGS(&arr)))) return false;
    DWORD effect = DROPEFFECT_COPY;
    FORMATETC fe{(CLIPFORMAT)RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM stg{};
    if (SUCCEEDED(data->GetData(&fe, &stg))) {
        if(stg.tymed==TYMED_HGLOBAL && stg.hGlobal && GlobalSize(stg.hGlobal)>=sizeof(DWORD))
        if (const void* p = GlobalLock(stg.hGlobal)) {
            effect = *static_cast<const DWORD*>(p);
            GlobalUnlock(stg.hGlobal);
        }
        ReleaseStgMedium(&stg);
    }
    ComPtr<IShellItem> dest = itemOf(folder);
    ComPtr<IFileOperation> op = fileOp(owner, FOF_ALLOWUNDO | FOFX_ADDUNDORECORD | FOF_NOCONFIRMMKDIR);
    if (!dest || !op) return false;
    const bool move = (effect & DROPEFFECT_MOVE) != 0;
    if (FAILED(move ? op->MoveItems(arr.Get(), dest.Get()) : op->CopyItems(arr.Get(), dest.Get())) || FAILED(op->PerformOperations()))
        return false;
    if (move) OleSetClipboard(nullptr); // вырезанное вставлено — в буфере его больше нет (как в Проводнике)
    return true;
}

void properties(const std::wstring& parsing, HWND owner, const wchar_t* page) {
    if (exists(parsing)) {
        SHObjectProperties(owner, SHOP_FILEPATH, parsing.c_str(), page);
        return;
    }
    // «Корзина», «Этот компьютер» и прочее, чего нет на диске, — действие «Свойства» самого объекта
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHParseDisplayName(parsing.c_str(), nullptr, &pidl, 0, nullptr))) return;
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_NOASYNC;
    sei.lpVerb = L"properties";
    sei.lpIDList = pidl;
    sei.hwnd = owner;
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
    CoTaskMemFree(pidl);
}

std::vector<OpenWithApp> openWithApps(const std::wstring& path) {
    std::vector<OpenWithApp> out;
    const std::wstring ext = PathFindExtensionW(path.c_str());
    if (ext.empty()) return out;
    wchar_t def[260]{};
    DWORD n = (DWORD)std::size(def);
    AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_FRIENDLYAPPNAME, ext.c_str(), nullptr, def, &n);
    ComPtr<IEnumAssocHandlers> handlers;
    if (FAILED(SHAssocEnumHandlers(ext.c_str(), ASSOC_FILTER_RECOMMENDED, &handlers)) || !handlers) return out;
    ComPtr<IAssocHandler> h;
    ULONG got = 0;
    while (handlers->Next(1, &h, &got) == S_OK && got == 1) {
        PWSTR name = nullptr;
        if (SUCCEEDED(h->GetUIName(&name)) && name) {
            out.push_back(OpenWithApp{name, def[0] && _wcsicmp(name, def) == 0});
            CoTaskMemFree(name);
        }
        h.Reset();
    }
    return out;
}

bool openWith(const std::wstring& path, int index) {
    const std::wstring ext = PathFindExtensionW(path.c_str());
    ComPtr<IEnumAssocHandlers> handlers;
    if (ext.empty() || FAILED(SHAssocEnumHandlers(ext.c_str(), ASSOC_FILTER_RECOMMENDED, &handlers)) || !handlers) return false;
    ComPtr<IAssocHandler> h;
    ULONG got = 0;
    for (int i = 0; handlers->Next(1, &h, &got) == S_OK && got == 1; ++i, h.Reset()) {
        if (i != index) continue;
        ComPtr<IShellItem> item = itemOf(path);
        ComPtr<IDataObject> data;
        if (!item || FAILED(item->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)))) return false;
        return SUCCEEDED(h->Invoke(data.Get()));
    }
    return false;
}

void openWithDialog(const std::wstring& path, HWND owner) {
    OPENASINFO oi{path.c_str(), nullptr, OAIF_EXEC | OAIF_ALLOW_REGISTRATION};
    SHOpenWithDialog(owner, &oi);
}

void terminal(const std::wstring& folder, bool newTab) {
    // Путь с «\» на конце в кавычках ломает разбор аргументов: «C:\» → «C:\.»
    std::wstring dir = folder;
    if (!dir.empty() && dir.back() == L'\\') dir += L'.';
    wchar_t wt[MAX_PATH]{};
    if (SearchPathW(nullptr, L"wt.exe", nullptr, MAX_PATH, wt, nullptr) ||
        (ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\Microsoft\\WindowsApps\\wt.exe", wt, MAX_PATH) && exists(wt))) {
        // Новая вкладка — в последнем открытом окне терминала (-w 0), иначе — новое окно
        const std::wstring args = newTab ? L"-w 0 nt -d \"" + dir + L"\"" : L"-w new -d \"" + dir + L"\"";
        if (shellExecute(L"open", wt, args, folder)) return;
    }
    shellExecute(L"open", L"powershell.exe", L"-NoExit", folder);
}

bool setWallpaper(const std::wstring& image) {
    ComPtr<IDesktopWallpaper> wp;
    if (FAILED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&wp)))) return false;
    return SUCCEEDED(wp->SetWallpaper(nullptr, image.c_str()));
}

void runAsAdmin(const std::wstring& path) { shellExecute(L"runas", path, {}, parentOf(path)); }

void showOriginal(const std::wstring& linkPath) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || FAILED(link.As(&file)) ||
        FAILED(file->Load(linkPath.c_str(), STGM_READ)))
        return;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (SUCCEEDED(link->GetIDList(&pidl)) && pidl) {
        SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        CoTaskMemFree(pidl);
    }
}

bool zipFoldersEnabled() {
    wchar_t progId[128];
    DWORD n = ARRAYSIZE(progId);
    return SUCCEEDED(AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_PROGID, L".zip", nullptr, progId, &n)) && _wcsicmp(progId, L"CompressedFolder") == 0;
}

bool emptyRecycleBin(HWND owner) {
    // Свой звук вместо звука схемы Windows — по «Звуковым эффектам интерфейса» (у Windows 11 звук очистки обычно пуст)
    const bool ok = SHEmptyRecycleBinW(owner, nullptr, SHERB_NOSOUND) == S_OK;
    if (ok) uisound::trash();
    return ok;
}

bool isImage(const std::wstring& path) {
    PERCEIVED type = PERCEIVED_TYPE_UNSPECIFIED;
    PERCEIVEDFLAG flags = 0;
    return SUCCEEDED(AssocGetPerceivedType(PathFindExtensionW(path.c_str()), &type, &flags, nullptr)) && type == PERCEIVED_TYPE_IMAGE;
}

bool isExecutable(const std::wstring& path) {
    const std::wstring e = lowerExt(path);
    return e == L".exe" || e == L".msi" || e == L".bat" || e == L".cmd" || e == L".com";
}

bool isZip(const std::wstring& path) { return lowerExt(path) == L".zip"; }

std::wstring uiPageName(const wchar_t* english) {
    if (PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_RUSSIAN) return english;
    const std::wstring e = english;
    if (e == L"Customize") return L"Настройка";
    if (e == L"Security") return L"Безопасность";
    if (e == L"General") return L"Общие";
    if (e == L"Sharing") return L"Доступ";
    return e;
}

} // namespace tahoe::shellops
