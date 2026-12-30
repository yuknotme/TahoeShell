#include "platform/ClipboardHistory.h"
#include "core/Log.h"
#include "platform/AsyncRead.h"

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

std::vector<uint8_t> readStream(const streams::RandomAccessStreamReference& ref, const std::atomic<bool>& stop) {
    std::vector<uint8_t> out;
    if (!ref) return out;
    // Пустой объект C++/WinRT — не исключение, а обращение по нулевому адресу (см. MediaService): проверяем каждый
    auto stream = readAsync(ref.OpenReadAsync(),stop,250);
    if (!stream) return out;
    auto n = stream.Size();
    if (!n || n > kMaxImage) return out;
    const auto size = (uint32_t)n;
    streams::Buffer buf(size);
    if (auto read = readAsync(stream.ReadAsync(buf,size,streams::InputStreamOptions::None),stop,250); read && read.Length() == size) out.assign(read.data(), read.data() + read.Length());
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
    if (!w || !h || uint64_t(w)*h > 48'000'000 || std::max(w,h) > 32768) return;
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
    discard();
    std::lock_guard lock(state_->mutex);
    state_->notify = notify;
}

void ClipboardHistory::discard() {
    jobs_.cancelPending();
    std::lock_guard lock(state_->mutex);
    if (state_->cancel) *state_->cancel = true;
    state_->cancel.reset();
    state_->result.reset();
}

void ClipboardHistory::stop() {
    discard();
    std::lock_guard lock(state_->mutex);
    state_->notify = nullptr;
}

std::optional<ClipboardHistory::Result> ClipboardHistory::take() {
    std::lock_guard lock(state_->mutex);
    return std::exchange(state_->result,std::nullopt);
}

void ClipboardHistory::request(const std::wstring& id) {
    discard();
    auto s = state_;
    std::lock_guard lock(s->mutex);
    if (!s->notify) return;
    auto token = s->cancel = std::make_shared<std::atomic<bool>>(false);
    auto finish = [s,token](Result result) {
        std::lock_guard guard(s->mutex);
        if (*token || s->cancel != token || !s->notify) return;
        s->result = std::move(result);
        PostMessageW(s->notify,WM_APP_CLIPBOARD,0,0);
    };
    if (!jobs_.submit([finish,token,id,provider=provider_] {
        if (*token) return;
        try { finish(provider ? provider(id,*token) : read(id,*token)); }
        catch (const winrt::hresult_error& e) {
            if (!*token) finish({e.code()==E_ACCESSDENIED ? Status::Denied : Status::Unavailable,{},id});
        } catch (...) { finish({Status::Unavailable,{},id}); }
    })) {
        s->result = Result{Status::Unavailable,{},id};
        PostMessageW(s->notify,WM_APP_CLIPBOARD,0,0);
    }
}

ClipboardHistory::Result ClipboardHistory::read(const std::wstring& copyId,const std::atomic<bool>& stop) {
    Result answer{Status::Unavailable,{},copyId};
    if (!dt::Clipboard::IsHistoryEnabled()) { answer.status=Status::Disabled; return answer; }
    if (stop) return answer;
    auto history = readAsync(dt::Clipboard::GetHistoryItemsAsync(),stop,1200);
    if (!history || stop) return answer;
    switch (history.Status()) {
    case dt::ClipboardHistoryItemsResultStatus::AccessDenied: answer.status=Status::Denied; return answer;
    case dt::ClipboardHistoryItemsResultStatus::ClipboardHistoryDisabled: answer.status=Status::Disabled; return answer;
    case dt::ClipboardHistoryItemsResultStatus::Success: break;
    default: return answer;
    }
    auto items = history.Items();
    if (!items) return answer;
    const auto until = GetTickCount64()+1500;
    auto& out = answer.items;
    size_t images = 0;
    bool failed = false;
    const auto count = std::min(items.Size(),512u);
    for (uint32_t i=0; i<count && out.size()<kMaxItems && !stop; ++i) {
        if (GetTickCount64() >= until) { failed=true; break; }
        try {
            auto item = items.GetAt(i);
            if (!item) continue;
            ClipItem c;
            c.id = item.Id().c_str();
            if (!copyId.empty()) {
                if (copyId != c.id || stop) continue;
                auto rc = dt::Clipboard::SetHistoryItemAsContent(item);
                if (rc == dt::SetHistoryItemAsContentStatus::Success) answer.status = Status::Ok;
                else if (rc == dt::SetHistoryItemAsContentStatus::AccessDenied) answer.status = Status::Denied;
                return answer;
            }
            c.time = (uint64_t)winrt::clock::to_file_time(item.Timestamp()).value;
            auto content = item.Content();
            if (!content) continue;
            if (content.Contains(dt::StandardDataFormats::StorageItems())) {
                c.kind = ClipItem::Kind::Files;
                auto files = readAsync(content.GetStorageItemsAsync(),stop,300);
                if (!files) continue;
                c.files = int(std::min(files.Size(),uint32_t(INT_MAX)));
                for (int j=0; j<std::min(c.files,80) && !stop && c.text.size()<kMaxText; ++j) {
                    auto f = files.GetAt(j);
                    if (!f) continue;
                    if (c.path.empty()) c.path = f.Path().c_str();
                    if (!c.text.empty()) c.text += L", ";
                    auto name = f.Name();
                    c.text.append(name.c_str(),std::min<size_t>(kMaxText,name.size()));
                }
                if (c.text.size()>kMaxText) c.text.resize(kMaxText);
            } else if (content.Contains(dt::StandardDataFormats::Bitmap())) {
                c.kind = ClipItem::Kind::Image;
                if (images++ < kImagesWithPreview) {
                    try { decodeThumb(readStream(readAsync(content.GetBitmapAsync(),stop,250),stop),c); }
                    catch (...) {} // значок вместо отсутствующего превью
                }
            } else if (content.Contains(dt::StandardDataFormats::Text())) {
                auto t = readAsync(content.GetTextAsync(),stop,250);
                c.text.assign(t.c_str(),std::min<size_t>(kMaxText,t.size()));
                c.kind = looksLikeLink(c.text) ? ClipItem::Kind::Link : ClipItem::Kind::Text;
            } else continue;
            if (!c.text.empty() && IS_HIGH_SURROGATE(c.text.back())) c.text.pop_back();
            out.push_back(std::move(c));
        } catch (const winrt::hresult_error& e) {
            if (e.code()==E_ACCESSDENIED) return {Status::Denied,{},copyId};
            failed=true; // битая запись не должна скрыть остальную историю
        } catch (...) { failed=true; }
    }
    if (copyId.empty() && (!failed || !out.empty())) answer.status = Status::Ok;
    return answer;
}

} // namespace tahoe
