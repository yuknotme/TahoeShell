#include "platform/ShelfImage.h"
#include "platform/IconLoader.h"

#include <thread>
#include <shldisp.h>

namespace tahoe::shelfimage {
namespace {
constexpr size_t maxPixels = 32 * 1024 * 1024;
constexpr ULONGLONG maxStorage = 512ull * 1024 * 1024;

// Расширение даёт декодер, не сайт, URL либо имя виртуального файла. Проверяем и содержимое кадра.
Error validate(std::vector<uint8_t>& bytes, std::wstring& ext, IconImage* output = nullptr, int size = 128) {
    if (bytes.size() > kMaxBytes) return Error::TooLarge;
    if (bytes.size() < 12) return Error::Unsupported;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    GUID fmt{};
    UINT w = 0, h = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(bytes.data(), (DWORD)bytes.size())) ||
        FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec)) ||
        FAILED(dec->GetContainerFormat(&fmt)) || FAILED(dec->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h)) ||
        !w || !h) return Error::Unsupported;
    if (w > 16384 || h > 16384 || (size_t)w * h > maxPixels) return Error::TooLarge;
    if (fmt == GUID_ContainerFormatPng) ext = L".png";
    else if (fmt == GUID_ContainerFormatJpeg) ext = L".jpg";
    else if (fmt == GUID_ContainerFormatWebp) ext = L".webp";
    else if (fmt == GUID_ContainerFormatGif) ext = L".gif";
    else if (fmt == GUID_ContainerFormatBmp) ext = L".bmp";
    else if (fmt == GUID_ContainerFormatHeif) ext = !memcmp(bytes.data() + 8, "avif", 4) ? L".avif" : L".heic";
    else return Error::Unsupported;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> conv;
    const auto limit = (UINT)std::clamp(size, 1, 2048);
    const UINT tw = std::max(1u, limit * w / std::max({w, h, limit}));
    const UINT th = std::max(1u, limit * h / std::max({w, h, limit}));
    if (FAILED(wic->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(frame.Get(), tw, th, WICBitmapInterpolationModeFant)))
        return Error::Unsupported;
    IWICBitmapSource* source = scaler.Get();
    // Поворот EXIF применяем к уменьшенной копии. На диске остаются исходные байты.
    ComPtr<IWICBitmapFlipRotator> rotate;
    ComPtr<IWICMetadataQueryReader> meta;
    if (output && SUCCEEDED(frame->GetMetadataQueryReader(&meta))) {
        PROPVARIANT v{};
        if (FAILED(meta->GetMetadataByName(L"/app1/ifd/{ushort=274}", &v))) meta->GetMetadataByName(L"/ifd/{ushort=274}", &v);
        const UINT orientation = v.vt == VT_UI2 ? v.uiVal : 1;
        PropVariantClear(&v);
        static constexpr UINT turns[] = {0, 0, WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180,
            WICBitmapTransformFlipVertical, WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal,
            WICBitmapTransformRotate90, WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate270};
        if (orientation >= 2 && orientation < std::size(turns) && SUCCEEDED(wic->CreateBitmapFlipRotator(&rotate)) &&
            SUCCEEDED(rotate->Initialize(scaler.Get(), (WICBitmapTransformOptions)turns[orientation]))) source = rotate.Get();
    }
    UINT ow = 0, oh = 0;
    if (FAILED(source->GetSize(&ow, &oh)) || !ow || !oh || ow > limit || oh > limit) return Error::Unsupported;
    std::vector<BYTE> thumb(ow * oh * 4);
    if (FAILED(wic->CreateFormatConverter(&conv)) || FAILED(conv->Initialize(source, GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(conv->CopyPixels(nullptr, ow * 4, (UINT)thumb.size(), thumb.data()))) return Error::Unsupported;
    if (output) *output = IconImage{(int)ow, (int)oh, std::move(thumb), false};
    return Error::None;
}

struct File {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~File() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};

bool localFolder(const std::wstring& dir) {
    if (dir.size() < 4 || dir[1] != L':' || dir[2] != L'\\') return false;
    const DWORD attr = GetFileAttributesW(dir.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
}

std::wstring fileIdentity(HANDLE h) {
    BY_HANDLE_FILE_INFORMATION i{};
    if (!GetFileInformationByHandle(h, &i) || (i.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        i.nNumberOfLinks != 1 || i.nFileSizeHigh || i.nFileSizeLow > kMaxBytes) return {};
    wchar_t token[64]{};
    swprintf_s(token, L"%08X%08X%08X%08X%08X%08X", i.dwVolumeSerialNumber, i.nFileIndexHigh, i.nFileIndexLow,
               i.ftCreationTime.dwHighDateTime, i.ftCreationTime.dwLowDateTime, i.nFileSizeLow);
    return token;
}

bool roomFor(const std::wstring& dir, size_t size) {
    WIN32_FIND_DATAW data{};
    HANDLE list = FindFirstFileW((dir + L"\\Tahoe-*").c_str(), &data);
    if (list == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    ULONGLONG total = size;
    do {
        total += ((ULONGLONG)data.nFileSizeHigh << 32) + data.nFileSizeLow;
        if (total > maxStorage) break;
    } while (FindNextFileW(list, &data));
    FindClose(list);
    return total <= maxStorage;
}

Result save(const std::wstring& dir, const std::vector<uint8_t>& bytes, const std::wstring& ext) {
    Result error{{}, {}, Error::Storage};
    GUID id{};
    if (FAILED(CoCreateGuid(&id))) return error;
    SYSTEMTIME t{};
    GetLocalTime(&t);
    wchar_t name[80]{};
    swprintf_s(name, L"\\Tahoe-%04u%02u%02u-%02u%02u%02u-%08X", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, id.Data1);
    const std::wstring path = dir + name + ext;
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return error;
    static std::mutex saveLock;
    const std::lock_guard guard(saveLock); // две почти одновременные загрузки не выйдут вместе за квоту
    if (!localFolder(dir) || !roomFor(dir, bytes.size())) return error;
    File file{CreateFileW(path.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES | DELETE, 0, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NOT_CONTENT_INDEXED, nullptr)};
    if (file.h == INVALID_HANDLE_VALUE) return error;
    DWORD n = 0;
    if (WriteFile(file.h, bytes.data(), (DWORD)bytes.size(), &n, nullptr) && n == bytes.size()) {
        auto token = fileIdentity(file.h);
        if (!token.empty()) return {path, token, Error::None};
    }
    FILE_DISPOSITION_INFO remove{TRUE};
    SetFileInformationByHandle(file.h, FileDispositionInfo, &remove, sizeof(remove));
    return error;
}

Result storeImage(const std::wstring& dir, Source& src, const std::atomic<bool>& cancel) {
    if(!src.note.empty()) {
        auto utf8=narrow(src.note);
        if(utf8.empty() || widen(utf8)!=src.note || cancel) return {};
        if(utf8.size()>128*1024) return {{},{},Error::TooLarge};
        std::vector<uint8_t> data{0xef,0xbb,0xbf};
        data.insert(data.end(),utf8.begin(),utf8.end());
        auto result=save(dir,data,L".txt");
        result.link=src.link;
        auto label=src.note.substr(src.link?8:0,120);
        if(src.link) label.resize(std::min(label.size(),label.find_first_of(L"/?#")));
        for(auto& c:label) if(c<32 || (c>=0x2028 && c<=0x202e) || (c>=0x2066 && c<=0x2069)) c=L' ';
        if(!label.empty() && label.back()>=0xd800 && label.back()<=0xdbff) label.pop_back();
        result.label=std::move(label);
        return result;
    }
    std::wstring ext;
    Error e = validate(src.bytes, ext);
    if (e != Error::None && !src.url.empty() && !cancel) {
        e = fetchImage(src.url, src.bytes, cancel);
        if (e == Error::None) e = validate(src.bytes, ext);
    }
    if (e != Error::None || cancel) return {{}, {}, e};
    return save(dir, src.bytes, ext);
}
} // namespace

IconImage preview(const std::wstring& path, int maxSide) {
    // Не оставляем блокировку файла на время просмотра или декодирования.
    std::vector<uint8_t> bytes;
    {
        File file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
        LARGE_INTEGER size{};
        if (file.h == INVALID_HANDLE_VALUE || !GetFileSizeEx(file.h, &size) || size.QuadPart <= 0 ||
            size.QuadPart > (LONGLONG)kMaxBytes) return {};
        bytes.resize((size_t)size.QuadPart);
        DWORD n = 0;
        if (!ReadFile(file.h, bytes.data(), (DWORD)bytes.size(), &n, nullptr) || n != bytes.size()) return {};
    }
    IconImage image;
    std::wstring ext;
    validate(bytes, ext, &image, maxSide);
    return image;
}

static bool managed(const std::wstring& dir,const std::wstring& path,const std::wstring& identity) {
    if(identity.empty() || !path.starts_with(dir+L"\\Tahoe-") || !localFolder(dir)) return false;
    const auto name=path.substr(dir.size()+1);
    if(name.size()<34 || name.size()>35 || name[14]!=L'-' || name[21]!=L'-' || name[30]!=L'.') return false;
    for(int i=6;i<30;++i) {
        if(i==14 || i==21) continue;
        if(name[i]>=L'0' && name[i]<=L'9') continue;
        if(i>21 && name[i]>=L'A' && name[i]<=L'F') continue;
        return false;
    }
    const auto ext=name.substr(30);
    return ext==L".png" || ext==L".jpg" || ext==L".webp" || ext==L".gif" || ext==L".bmp" ||
        ext==L".heic" || ext==L".avif" || ext==L".txt";
}
bool ownsCopy(const std::wstring& dir,const std::wstring& path,const std::wstring& identity) {
    if(!managed(dir,path,identity)) return false;
    File file{CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                          nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
    return file.h!=INVALID_HANDLE_VALUE && fileIdentity(file.h)==identity;
}
std::wstring readNote(const std::wstring& dir,const std::wstring& path,const std::wstring& identity) {
    if(!path.ends_with(L".txt") || !ownsCopy(dir,path,identity)) return {};
    File file{CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
    if(file.h==INVALID_HANDLE_VALUE || fileIdentity(file.h)!=identity) return {};
    DWORD length=GetFileSize(file.h,nullptr);
    if(length>128*1024+3 || length<=3) return {};
    std::string bytes(length,'\0');
    DWORD read=0;
    if(!ReadFile(file.h,bytes.data(),length,&read,nullptr) || read!=length || !bytes.starts_with("\xef\xbb\xbf") ||
       bytes.find('\0')!=bytes.npos) return {};
    return widen(std::string_view(bytes).substr(3));
}
bool discard(const std::wstring& dir, const std::wstring& path, const std::wstring& identity) {
    // Ни чужой путь из JSON, ни подмена файла/папки после добавления не должны удалить пользовательский оригинал.
    if(!managed(dir,path,identity)) return false;
    File file{CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    if (file.h == INVALID_HANDLE_VALUE || fileIdentity(file.h) != identity) return false;
    FILE_DISPOSITION_INFO remove{TRUE};
    return SetFileInformationByHandle(file.h, FileDispositionInfo, &remove, sizeof(remove)) != FALSE;
}

struct Importer::State {
    std::wstring directory;
    std::atomic<bool> cancelled{false};
    std::atomic<int> active{0};
    std::mutex mutex;
    std::vector<std::pair<unsigned, Result>> done;
};

Importer::~Importer() { cancel(); }

Error Importer::start(HWND notify, const std::wstring& dir, IDataObject* data, DWORD effect,unsigned board,uint64_t generation,bool allowNotes) {
    if (!notify || dir.empty() || !data) return Error::Storage;
    if (effect != DROPEFFECT_COPY && effect != DROPEFFECT_LINK) return Error::Unsupported;
    if (!state_) {
        state_ = std::make_shared<State>();
        state_->directory = dir;
    }
    auto state = state_;
    // Даже если подряд бросить много больших фото, число декодеров и удерживаемых OLE-объектов ограничено.
    if (state->active >= 2) return Error::Busy;
    ++state->active;
    Source src = read(data);
    if(!allowNotes) src.note.clear();
    ComPtr<IStream> marshal;
    ComPtr<IDataObjectAsyncCapability> operation;
    const unsigned id = ++serial_;
    if (src.virtualFile && !state->cancelled) {
        BOOL async = FALSE;
        if (SUCCEEDED(data->QueryInterface(IID_PPV_ARGS(&operation))) && SUCCEEDED(operation->GetAsyncMode(&async)) && async &&
            SUCCEEDED(operation->StartOperation(nullptr))) {
            if (SUCCEEDED(CoMarshalInterThreadInterfaceInStream(IID_IDataObject, data, &marshal))) {
                operations_[id] = [operation, effect](bool ok) {
                    operation->EndOperation(ok ? S_OK : E_ABORT, nullptr, ok ? effect : DROPEFFECT_NONE);
                };
            } else operation->EndOperation(E_FAIL, nullptr, DROPEFFECT_NONE);
        }
        // Без async источник вправе освободить файл при выходе из Drop. Для <img> достаточно URL,
        // чтобы не ждать сетевой загрузки в GetData в потоке окон.
        if (!marshal && src.url.empty()) src.bytes = virtualContents(data);
    }
    if ((!marshal && src.bytes.empty() && src.url.empty() && src.note.empty()) || state->cancelled) {
        if (marshal) CoReleaseMarshalData(marshal.Get());
        if (auto op = operations_.extract(id)) op.mapped()(false);
        --state->active;
        return Error::Unsupported;
    }
    try {
        std::thread([state, notify, id, board, generation, src = std::move(src), marshal]() mutable {
            const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            Result result;
            if (SUCCEEDED(co)) {
                try {
                if (marshal) {
                    ComPtr<IDataObject> obj;
                    if (SUCCEEDED(CoGetInterfaceAndReleaseStream(marshal.Detach(), IID_PPV_ARGS(&obj))) && !state->cancelled)
                        src.bytes = virtualContents(obj.Get());
                }
                if (!state->cancelled) result = storeImage(state->directory, src, state->cancelled);
                } catch (...) {result.error=Error::Storage;}
                CoUninitialize();
            }
            result.board=board;
            result.generation=generation;
            {
                std::lock_guard lock(state->mutex);
                if (!state->cancelled && PostMessageW(notify, WM_APP_SHELF_IMAGE, 0, 0)) {
                    state->done.emplace_back(id, std::move(result)); // still in-flight until the UI receives it
                    return;
                }
            }
            if (!result.path.empty()) discard(state->directory, result.path, result.identity);
            --state->active;
        }).detach();
    } catch (const std::system_error&) {
        if (marshal) CoReleaseMarshalData(marshal.Get());
        if (auto op = operations_.extract(id)) op.mapped()(false);
        --state->active;
        return Error::Busy;
    }
    return Error::None;
}

bool Importer::busy() const { return state_ && state_->active > 0; }

std::vector<Result> Importer::take() {
    if (!state_) return {};
    std::vector<std::pair<unsigned, Result>> done;
    {
        std::lock_guard lock(state_->mutex);
        done.swap(state_->done);
        state_->active-=int(done.size());
    }
    std::vector<Result> results;
    for (auto& [id, result] : done) {
        if (auto op = operations_.extract(id)) op.mapped()(result.error == Error::None);
        results.push_back(std::move(result));
    }
    return results;
}

void Importer::cancel() {
    if (!state_) return;
    auto state = std::move(state_);
    state->cancelled = true;
    auto pending = std::move(operations_);
    for (auto& op : pending) op.second(false);
    {
        std::lock_guard lock(state->mutex);
        for (const auto& item : state->done) discard(state->directory, item.second.path, item.second.identity);
    }
}

} // namespace tahoe::shelfimage
