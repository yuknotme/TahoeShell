#include "platform/ClipboardHistory.h"
#include "core/Log.h"

#include <shlwapi.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>

namespace tahoe {

namespace dt = winrt::Windows::ApplicationModel::DataTransfer;
namespace streams = winrt::Windows::Storage::Streams;

namespace {

constexpr size_t kMaxItems = 50;          // столько записей держит и сама Windows (журнал Win+V — до 25 без закреплённых)
constexpr size_t kMaxText = 400;          // текста для строки и поиска хватит
constexpr uint32_t kMaxImage = 8u << 20;  // картинку больше 8 МБ (закодированную) не читаем — будет значком
constexpr size_t kImagesWithPreview = 20; // картинок с превью — первые (остальные — значком)
constexpr UINT kThumbPx = 128;            // превью — не больше 128 px по большей стороне (строка списка — 30 pt)

std::vector<uint8_t> readStream(const streams::RandomAccessStreamReference& ref) {
    std::vector<uint8_t> out;
    if (!ref) return out;
    // Пустой объект C++/WinRT — не исключение, а обращение по нулевому адресу (см. MediaService): проверяем каждый
    auto stream = ref.OpenReadAsync().get();
    if (!stream || stream.Size() > kMaxImage) return out;
    const uint32_t size = (uint32_t)stream.Size();
    streams::Buffer buf(size);
    if (auto read = stream.ReadAsync(buf, size, streams::InputStreamOptions::None).get()) out.assign(read.data(), read.data() + read.Length());
    return out;
}

// Картинка из буфера → маленькое превью (WIC) и имя формата
void decodeThumb(const std::vector<uint8_t>& bytes, ClipItem& c) {
    if (bytes.empty()) return;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return;
    ComPtr<IStream> mem;
    mem.Attach(SHCreateMemStream(bytes.data(), (UINT)bytes.size()));
    ComPtr<IWICBitmapDecoder> dec;
    if (!mem || FAILED(wic->CreateDecoderFromStream(mem.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec))) return;
    GUID fmt{};
    if (SUCCEEDED(dec->GetContainerFormat(&fmt))) {
        if (fmt == GUID_ContainerFormatPng) c.format = L"PNG";
        else if (fmt == GUID_ContainerFormatJpeg) c.format = L"JPEG";
        else if (fmt == GUID_ContainerFormatGif) c.format = L"GIF";
        else if (fmt == GUID_ContainerFormatTiff) c.format = L"TIFF";
        else if (fmt == GUID_ContainerFormatHeif) c.format = L"HEIF";
        else if (fmt == GUID_ContainerFormatWebp) c.format = L"WebP";
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame))) return;
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (!w || !h) return;
    const double k = std::min(1.0, (double)kThumbPx / std::max(w, h));
    const UINT tw = std::max(1u, (UINT)std::lround(w * k)), th = std::max(1u, (UINT)std::lround(h * k));
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(frame.Get(), tw, th, WICBitmapInterpolationModeFant)) ||
        FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return;
    std::vector<uint8_t> px((size_t)tw * th * 4);
    if (FAILED(conv->CopyPixels(nullptr, tw * 4, (UINT)px.size(), px.data()))) return;
    c.thumbW = (int)tw;
    c.thumbH = (int)th;
    c.thumb = std::move(px);
}

bool looksLikeLink(const std::wstring& s) {
    return s.find(L'\n') == std::wstring::npos && s.find(L' ') == std::wstring::npos &&
           (s.rfind(L"http://", 0) == 0 || s.rfind(L"https://", 0) == 0);
}

} // namespace

void ClipboardHistory::start(HWND notify) {
    notify_ = notify;
    thread_ = std::thread([this] { worker(); });
}

void ClipboardHistory::stop() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void ClipboardHistory::refresh() {
    std::lock_guard lock(mutex_);
    refresh_ = true;
    cv_.notify_one();
}

void ClipboardHistory::copy(const std::wstring& id) {
    std::lock_guard lock(mutex_);
    copyId_ = id;
    cv_.notify_one();
}

ClipboardHistory::Status ClipboardHistory::status() const {
    std::lock_guard lock(mutex_);
    return status_;
}

std::vector<ClipItem> ClipboardHistory::items() const {
    std::lock_guard lock(mutex_);
    return items_;
}

int ClipboardHistory::generation() const {
    std::lock_guard lock(mutex_);
    return generation_;
}

void ClipboardHistory::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Clipboard");
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    for (;;) {
        bool reread = false;
        std::wstring copyId;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return quit_ || refresh_ || !copyId_.empty(); });
            if (quit_) break;
            reread = refresh_;
            refresh_ = false;
            copyId.swap(copyId_);
        }
        Status st = Status::Ok;
        std::vector<ClipItem> out;
        try {
            if (!copyId.empty()) {
                auto result = dt::Clipboard::GetHistoryItemsAsync().get();
                if (result.Status() == dt::ClipboardHistoryItemsResultStatus::Success)
                    for (auto&& item : result.Items())
                        if (std::wstring(item.Id().c_str()) == copyId) {
                            dt::Clipboard::SetHistoryItemAsContent(item);
                            break;
                        }
            }
            if (!reread) continue;
            if (!dt::Clipboard::IsHistoryEnabled()) {
                st = Status::Disabled;
            } else {
                auto result = dt::Clipboard::GetHistoryItemsAsync().get();
                if (result.Status() == dt::ClipboardHistoryItemsResultStatus::AccessDenied) st = Status::Denied;
                else if (result.Status() == dt::ClipboardHistoryItemsResultStatus::ClipboardHistoryDisabled) st = Status::Disabled;
                else {
                    size_t images = 0;
                    for (auto&& item : result.Items()) {
                        if (out.size() >= kMaxItems) break;
                        ClipItem c;
                        c.id = item.Id().c_str();
                        c.time = (uint64_t)winrt::clock::to_file_time(item.Timestamp()).value;
                        auto content = item.Content();
                        if (content.Contains(dt::StandardDataFormats::StorageItems())) {
                            c.kind = ClipItem::Kind::Files;
                            for (auto&& f : content.GetStorageItemsAsync().get()) {
                                if (c.path.empty()) c.path = f.Path().c_str();
                                ++c.files;
                                if (c.text.size() > kMaxText) continue;
                                if (!c.text.empty()) c.text += L", ";
                                c.text += f.Name().c_str();
                            }
                        } else if (content.Contains(dt::StandardDataFormats::Bitmap())) {
                            c.kind = ClipItem::Kind::Image;
                            if (images++ < kImagesWithPreview) decodeThumb(readStream(content.GetBitmapAsync().get()), c);
                        } else if (content.Contains(dt::StandardDataFormats::Text())) {
                            c.text = content.GetTextAsync().get().c_str();
                            if (c.text.size() > kMaxText) c.text.resize(kMaxText);
                            c.kind = looksLikeLink(c.text) ? ClipItem::Kind::Link : ClipItem::Kind::Text;
                        } else {
                            continue; // форматы, которые Spotlight не покажет (свои данные программ)
                        }
                        out.push_back(std::move(c));
                    }
                }
            }
        } catch (const winrt::hresult_error& e) {
            TLOG("clipboard: history failed 0x%08x", (unsigned)e.code());
            st = Status::Denied;
            out.clear();
        }
        // Только счёт — содержимое буфера в журнал не пишем
        TLOG("clipboard: history status %d, %zu items", (int)st, out.size());
        {
            std::lock_guard lock(mutex_);
            status_ = st;
            items_ = std::move(out);
            ++generation_;
        }
        PostMessageW(notify_, WM_APP_CLIPBOARD, 0, 0);
    }
    winrt::uninit_apartment();
}

} // namespace tahoe
