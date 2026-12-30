#include "platform/TextRecognizer.h"
#include "core/Log.h"

#include <thread>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>

namespace tahoe {

namespace {

namespace ocr = winrt::Windows::Media::Ocr;
namespace img = winrt::Windows::Graphics::Imaging;

// Доступ к байтам SoftwareBitmap (Windows.Foundation.IMemoryBufferByteAccess)
struct __declspec(uuid("5b0d3235-4dba-4d44-865e-8f1d0e4fd04d")) __declspec(novtable) IMemoryBufferByteAccess : ::IUnknown {
    virtual HRESULT __stdcall GetBuffer(uint8_t** value, uint32_t* capacity) = 0;
};

bool hasCyrillic(const std::wstring& s) {
    return std::any_of(s.begin(), s.end(), [](wchar_t c) { return (c >= 0x0400 && c <= 0x04FF) || (c >= 0x0500 && c <= 0x052F); });
}

// Слово только из кириллических букв, похожих на латинские («а тар» вместо «a map»): в английской строке — ошибка русского движка
bool lookalikeCyrillic(const std::wstring& s) {
    static const std::wstring same = L"аАвВеЕкКмМнНоОрРсСтТуУхХ";
    bool any = false;
    for (wchar_t c : s) {
        if (same.find(c) != std::wstring::npos) any = true;
        else if (iswalpha(c) || (c >= 0x0400 && c <= 0x052F)) return false;
    }
    return any;
}

float overlap(const RectF& a, const RectF& b) {
    const float x0 = std::max(a.x, b.x), y0 = std::max(a.y, b.y), x1 = std::min(a.right(), b.right()), y1 = std::min(a.bottom(), b.bottom());
    if (x1 <= x0 || y1 <= y0) return 0;
    const float inter = (x1 - x0) * (y1 - y0);
    return inter / std::max(1.0f, a.w * a.h + b.w * b.h - inter);
}

// Увеличенная копия (WIC, кубическая): Windows читает текст экрана в 12–13 px с ошибками, вдвое крупнее — почти без них
bool scaled(const uint8_t* bgra, UINT w, UINT h, float k, std::vector<uint8_t>& out, UINT& ow, UINT& oh) {
    ow = std::max(1u, (UINT)std::lround(w * k));
    oh = std::max(1u, (UINT)std::lround(h * k));
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> src;
    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppBGRA, w * 4, w * h * 4, const_cast<BYTE*>(bgra), &src)) ||
        FAILED(wic->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(src.Get(), ow, oh, WICBitmapInterpolationModeHighQualityCubic)))
        return false;
    out.resize((size_t)ow * oh * 4);
    return SUCCEEDED(scaler->CopyPixels(nullptr, ow * 4, (UINT)out.size(), out.data()));
}

img::SoftwareBitmap softwareBitmap(const uint8_t* bgra, UINT w, UINT h) {
    img::SoftwareBitmap sb(img::BitmapPixelFormat::Bgra8, (int32_t)w, (int32_t)h, img::BitmapAlphaMode::Premultiplied);
    {
        auto buffer = sb.LockBuffer(img::BitmapBufferAccessMode::Write);
        auto ref = buffer.CreateReference();
        auto access = ref.as<IMemoryBufferByteAccess>();
        uint8_t* data = nullptr;
        uint32_t capacity = 0;
        winrt::check_hresult(access->GetBuffer(&data, &capacity));
        const auto plane = buffer.GetPlaneDescription(0);
        for (UINT y = 0; y < h && (size_t)plane.StartIndex + (size_t)y * plane.Stride + w * 4 <= capacity; ++y) {
            uint8_t* row = data + plane.StartIndex + (size_t)y * plane.Stride;
            memcpy(row, bgra + (size_t)y * w * 4, (size_t)w * 4);
            for (UINT x = 0; x < w; ++x) row[x * 4 + 3] = 255; // прозрачные углы окна — непрозрачными: OCR они не нужны
        }
    }
    return sb;
}

std::vector<TextLine> readLines(const ocr::OcrEngine& engine, const img::SoftwareBitmap& sb, float k) {
    std::vector<TextLine> out;
    const auto result = engine.RecognizeAsync(sb).get();
    for (const auto& line : result.Lines()) {
        TextLine l;
        l.text = line.Text().c_str();
        bool first = true;
        for (const auto& word : line.Words()) {
            const auto r = word.BoundingRect();
            TextWord tw{word.Text().c_str(), RectF{r.X / k, r.Y / k, r.Width / k, r.Height / k}};
            if (first) l.box = tw.box;
            else {
                const float x0 = std::min(l.box.x, tw.box.x), y0 = std::min(l.box.y, tw.box.y);
                l.box = RectF{x0, y0, std::max(l.box.right(), tw.box.right()) - x0, std::max(l.box.bottom(), tw.box.bottom()) - y0};
            }
            first = false;
            l.words.push_back(std::move(tw));
        }
        if (!l.words.empty()) out.push_back(std::move(l));
    }
    return out;
}

// Строка из слов заново: Windows склеивает слова строки пробелами (у китайского и японского — без них, их мы не читаем)
std::wstring joinWords(const std::vector<TextWord>& words) {
    std::wstring s;
    for (const TextWord& w : words) {
        if (!s.empty()) s += L' ';
        s += w.text;
    }
    return s;
}

} // namespace

std::wstring TextScan::all() const {
    std::wstring s;
    for (const TextLine& l : lines) {
        if (!s.empty()) s += L"\r\n";
        s += l.text;
    }
    for (const QrCode& c : codes) {
        if (!s.empty()) s += L"\r\n";
        s += c.text;
    }
    return s;
}

bool textRecognitionAvailable() {
    try {
        return ocr::OcrEngine::AvailableRecognizerLanguages().Size() > 0;
    } catch (...) {
        return false;
    }
}

TextScan recognizeTextNow(const uint8_t* bgra, UINT w, UINT h, float upscale) {
    TextScan scan;
    if (!bgra || !w || !h) return scan;
    try {
        scan.codes = findQrCodes(bgra, w, h, w * 4);
    } catch (...) {
    }
    try {
        // Основной — русский (читает и латиницу), второй — английский; нет русского — язык профиля пользователя
        ocr::OcrEngine primary{nullptr}, secondary{nullptr};
        for (const auto& lang : ocr::OcrEngine::AvailableRecognizerLanguages()) {
            const std::wstring tag = lang.LanguageTag().c_str();
            if (!primary && _wcsnicmp(tag.c_str(), L"ru", 2) == 0) primary = ocr::OcrEngine::TryCreateFromLanguage(lang);
            else if (!secondary && _wcsnicmp(tag.c_str(), L"en", 2) == 0) secondary = ocr::OcrEngine::TryCreateFromLanguage(lang);
        }
        if (!primary) {
            primary = ocr::OcrEngine::TryCreateFromUserProfileLanguages();
            if (primary && secondary && primary.RecognizerLanguage().LanguageTag() == secondary.RecognizerLanguage().LanguageTag()) secondary = nullptr;
        }
        if (!primary) std::swap(primary, secondary);
        if (!primary) return scan;
        scan.language = primary.RecognizerLanguage().LanguageTag().c_str();
        // Увеличение — не больше предела Windows по стороне
        const float maxDim = (float)ocr::OcrEngine::MaxImageDimension();
        const float k = std::max(1.0f, std::min(upscale, maxDim / (float)std::max(w, h)));
        std::vector<uint8_t> big;
        UINT bw = w, bh = h;
        const uint8_t* src = bgra;
        if (k > 1.01f && scaled(bgra, w, h, k, big, bw, bh)) src = big.data();
        const float kk = (float)bw / (float)w;
        const auto sb = softwareBitmap(src, bw, bh);
        scan.lines = readLines(primary, sb, kk);
        if (secondary) {
            // Слова без кириллицы — у английского движка (у русского в латинице бывают «DownIoad», строчные вместо заглавных)
            const auto other = readLines(secondary, sb, kk);
            for (TextLine& l : scan.lines) {
                bool changed = false;
                // Строка в основном латиницей (слова с латинскими буквами, цифры не считаются) — и «похожие» кириллические слова
                // берём у английского
                size_t latin = 0, cyr = 0;
                for (const TextWord& word : l.words) {
                    if (hasCyrillic(word.text)) ++cyr;
                    else if (std::any_of(word.text.begin(), word.text.end(), [](wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); })) ++latin;
                }
                const bool latinLine = latin > cyr;
                for (TextWord& word : l.words) {
                    if (hasCyrillic(word.text) && !(latinLine && lookalikeCyrillic(word.text))) continue;
                    const TextWord* best = nullptr;
                    float bestO = 0.5f;
                    for (const TextLine& ol : other) {
                        if (overlap(ol.box, l.box) <= 0) continue;
                        for (const TextWord& ow : ol.words) {
                            const float o = overlap(ow.box, word.box);
                            if (o > bestO) bestO = o, best = &ow;
                        }
                    }
                    if (best && !hasCyrillic(best->text) && best->text != word.text) {
                        word.text = best->text;
                        changed = true;
                    }
                }
                if (changed) l.text = joinWords(l.words);
            }
            // Строки, которых основной не нашёл совсем
            for (const TextLine& ol : other) {
                const bool known = std::any_of(scan.lines.begin(), scan.lines.end(), [&](const TextLine& l) { return overlap(l.box, ol.box) > 0.2f; });
                if (!known && !hasCyrillic(ol.text)) scan.lines.push_back(ol);
            }
            std::stable_sort(scan.lines.begin(), scan.lines.end(), [](const TextLine& a, const TextLine& b) {
                // Сверху вниз; на одной высоте (колонки) — слева направо
                if (std::abs(a.box.cy() - b.box.cy()) < std::min(a.box.h, b.box.h) * 0.5f) return a.box.x < b.box.x;
                return a.box.y < b.box.y;
            });
        }
        scan.ok = true;
    } catch (const winrt::hresult_error& e) {
        TLOG("text recognition failed 0x%08x", (unsigned)e.code());
    } catch (...) {
        TLOG("text recognition failed");
    }
    return scan;
}

void recognizeText(std::vector<uint8_t> bgra, UINT width, UINT height, float upscale, HWND notify, WPARAM tag) {
    std::thread([bgra = std::move(bgra), width, height, upscale, notify, tag] {
        SetThreadDescription(GetCurrentThread(), L"TahoeShell Text Recognition");
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        const ULONGLONG t0 = GetTickCount64();
        auto* scan = new TextScan(recognizeTextNow(bgra.data(), width, height, upscale));
        TLOG("text recognition: %ux%u, %zu lines, %zu QR codes, %llu ms (%ls)", width, height, scan->lines.size(), scan->codes.size(),
             GetTickCount64() - t0, scan->language.c_str());
        winrt::uninit_apartment();
        if (!PostMessageW(notify, WM_APP_TEXT_FOUND, tag, (LPARAM)scan)) delete scan;
    }).detach();
}

} // namespace tahoe
