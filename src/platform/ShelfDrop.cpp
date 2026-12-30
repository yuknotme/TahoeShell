#include "platform/ShelfImage.h"

#include <array>
#include <cctype>
#include <shlwapi.h>

namespace tahoe::shelfimage {
namespace {
constexpr size_t kMaxText = 4 * 1024 * 1024;
CLIPFORMAT format(LPCWSTR name) { return (CLIPFORMAT)RegisterClipboardFormatW(name); }
struct Formats {
    CLIPFORMAT html = format(L"HTML Format"), url = format(CFSTR_INETURLW), moz = format(L"text/x-moz-url"),
               urlA = format(CFSTR_INETURLA), files = format(CFSTR_FILEDESCRIPTORW), contents = format(CFSTR_FILECONTENTS);
    std::array<CLIPFORMAT, 7> images = {format(L"PNG"), format(L"image/png"), format(L"image/jpeg"),
                                      format(L"image/webp"), format(L"image/gif"), CF_DIBV5, CF_DIB};
};

const Formats& formats() {
    static const Formats f;
    return f;
}

bool offered(IDataObject* data, CLIPFORMAT f, DWORD type = TYMED_HGLOBAL, LONG index = -1) {
    FORMATETC request{f, nullptr, DVASPECT_CONTENT, index, type};
    return f && data && data->QueryGetData(&request) == S_OK;
}

struct Medium {
    STGMEDIUM value{};
    ~Medium() { if (value.tymed) ReleaseStgMedium(&value); }
    bool get(IDataObject* data, CLIPFORMAT f, DWORD type = TYMED_HGLOBAL, LONG index = -1) {
        FORMATETC request{f, nullptr, DVASPECT_CONTENT, index, type};
        return f && data && SUCCEEDED(data->GetData(&request, &value)) && (value.tymed & type);
    }
};

std::vector<uint8_t> bytesOf(const Medium& m, size_t limit) {
    std::vector<uint8_t> bytes;
    if (m.value.tymed == TYMED_ISTREAM && m.value.pstm) {
        IStream* in = m.value.pstm;
        in->Seek({}, STREAM_SEEK_SET, nullptr);
        uint8_t buffer[32768];
        for (;;) {
            ULONG n = 0;
            HRESULT hr = in->Read(buffer, (ULONG)sizeof(buffer), &n);
            if (FAILED(hr) || n > sizeof(buffer) || bytes.size() + n > limit) return {};
            bytes.insert(bytes.end(), buffer, buffer + n);
            if (hr == S_FALSE || !n) break;
        }
    } else if (m.value.tymed == TYMED_HGLOBAL && m.value.hGlobal) {
        const SIZE_T n = GlobalSize(m.value.hGlobal);
        if (n && n <= limit) {
            if (auto mem = (const uint8_t*)GlobalLock(m.value.hGlobal)) {
                bytes.assign(mem, mem + n);
                GlobalUnlock(m.value.hGlobal);
            }
        }
    }
    return bytes;
}

std::vector<uint8_t> blob(IDataObject* data, CLIPFORMAT f, size_t limit = kMaxText) {
    if (!offered(data, f)) return {};
    Medium m;
    return m.get(data, f) ? bytesOf(m, limit) : std::vector<uint8_t>{};
}

std::wstring textOf(const std::vector<uint8_t>& b, bool wide) {
    if (b.empty()) return {};
    std::wstring s;
    if (wide) {
        s.resize(b.size() / sizeof(wchar_t));
        memcpy(s.data(), b.data(), s.size() * sizeof(wchar_t));
    } else {
        s = widen({(const char*)b.data(), b.size()});
    }
    s.resize(wcsnlen_s(s.c_str(), s.size()));
    if (auto e = s.find_first_of(L"\r\n"); e != s.npos) s.resize(e); // у Firefox вторая строка — название
    return s;
}

bool isImageName(const std::wstring& name) {
    const std::wstring ext = toLower(PathFindExtensionW(name.c_str()));
    return ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".jfif" || ext == L".webp" ||
           ext == L".gif" || ext == L".bmp" || ext == L".avif" || ext == L".heic";
}

bool hasVirtualImage(IDataObject* data) {
    const auto& f = formats();
    if (!offered(data, f.files)) return false;
    const auto list = blob(data, f.files);
    if (list.size() < sizeof(FILEGROUPDESCRIPTORW)) return false;
    FILEGROUPDESCRIPTORW desc{};
    memcpy(&desc, list.data(), sizeof(desc));
    const auto& file = desc.fgd[0];
    if (!desc.cItems || !isImageName(std::wstring(file.cFileName, wcsnlen_s(file.cFileName, MAX_PATH)))) return false;
    return !(file.dwFlags & FD_FILESIZE) || (!file.nFileSizeHigh && file.nFileSizeLow <= kMaxBytes);
}

// CF_DIB начинается с BITMAPINFOHEADER, WIC ждёт перед ним BITMAPFILEHEADER.
bool toBmp(std::vector<uint8_t>& data) {
    BITMAPINFOHEADER dib{};
    if (data.size() < sizeof(dib)) return false;
    memcpy(&dib, data.data(), sizeof(dib));
    if (dib.biSize < sizeof(dib) || dib.biSize > data.size() || dib.biPlanes != 1 || dib.biBitCount == 0 ||
        dib.biBitCount > 32 || (dib.biCompression != BI_RGB && dib.biCompression != BI_BITFIELDS)) return false;
    const size_t colors = dib.biClrUsed ? dib.biClrUsed : (dib.biBitCount <= 8 ? 1u << dib.biBitCount : 0);
    const size_t extra = dib.biSize == sizeof(dib) && dib.biCompression == BI_BITFIELDS ? 12 : 0;
    const size_t offset = dib.biSize + extra + colors * sizeof(RGBQUAD);
    if (offset >= data.size() || data.size() + sizeof(BITMAPFILEHEADER) > kMaxBytes) return false;
    BITMAPFILEHEADER file{0x4d42, (DWORD)(data.size() + sizeof(file)), 0, 0, (DWORD)(offset + sizeof(file))};
    data.insert(data.begin(), sizeof(file), 0);
    memcpy(data.data(), &file, sizeof(file));
    return true;
}

std::wstring htmlUrl(std::string_view attr) {
    std::string out;
    out.reserve(attr.size());
    for (size_t i = 0; i < attr.size(); ++i) {
        if (attr[i] == '&') {
            if (attr.substr(i, 5) == "&amp;" || attr.substr(i, 5) == "&#38;") {
                out += '&';
                i += 4;
                continue;
            }
            if (attr.substr(i, 6) == "&#x26;") {
                out += '&';
                i += 5;
                continue;
            }
        }
        out += attr[i];
    }
    if (out.starts_with("//")) out.insert(0, "https:");
    return widen(out);
}

bool usable(const std::wstring& url) {
    return publicUrl(url) || (_wcsnicmp(url.c_str(), L"data:image/", 11) == 0 && url.size() <= kMaxText);
}

std::wstring candidateFromSet(std::string_view set) {
    // Для ленивых картинок с одним srcset. Выбираем объявленный вариант,
    // не угадываем адрес «оригинала» по имени миниатюры на конкретном сайте.
    std::wstring result;
    double best = -1;
    while (!set.empty()) {
        const size_t comma = set.find(',');
        auto item = set.substr(0, comma);
        if (comma == set.npos) set = {};
        else set.remove_prefix(comma + 1);
        const size_t begin = item.find_first_not_of(" \r\n\t");
        if (begin == item.npos) continue;
        item.remove_prefix(begin);
        const size_t end = item.find_first_of(" \r\n\t");
        auto url = htmlUrl(item.substr(0, end));
        if (!publicUrl(url)) continue;
        double score = 1;
        if (end != item.npos) {
            const auto d = item.substr(end);
            if (d.size() > 20) continue;
            std::string desc(d);
            char* unit = nullptr;
            score = std::strtod(desc.c_str(), &unit);
            if (!std::isfinite(score) || score <= 0 || !unit || (*unit != 'w' && *unit != 'x')) continue;
        }
        if (score > best) { best = score; result = std::move(url); }
    }
    return result;
}
} // namespace

std::wstring imageSource(std::string_view html) {
    // CF_HTML — UTF-8. Работаем только с выбранным фрагментом, не открываем SourceURL и ссылки <a href>.
    if (html.size() > kMaxText) return {};
    constexpr std::string_view start = "<!--StartFragment-->", finish = "<!--EndFragment-->";
    if (size_t p = html.find(start); p != html.npos) html.remove_prefix(p + start.size());
    html = html.substr(0, html.find(finish));
    const auto space = [](char c) { return std::isspace((unsigned char)c) != 0; };
    const auto tagChar = [&](char c) { return !space(c) && c != '=' && c != '>' && c != '/' && c != '<'; };
    for (size_t p = 0; (p = html.find('<', p)) != html.npos;) {
        if (html.substr(p, 4) == "<!--") {
            const size_t end = html.find("-->", p + 4);
            if (end == html.npos) break;
            p = end + 3;
            continue;
        }
        ++p;
        const size_t tag = p;
        while (p < html.size() && tagChar(html[p])) ++p;
        if (p - tag != 3 || _strnicmp(html.data() + tag, "img", 3) != 0) continue;
        std::wstring lazy, embedded, variants;
        while (p < html.size() && html[p] != '>' && html[p] != '<') {
            if (!tagChar(html[p])) { ++p; continue; }
            const size_t from = p;
            while (p < html.size() && tagChar(html[p])) ++p;
            const auto key = html.substr(from, p - from);
            while (p < html.size() && space(html[p])) ++p;
            if (p == html.size() || html[p] != '=') continue;
            ++p;
            while (p < html.size() && space(html[p])) ++p;
            if (p == html.size()) break;
            const char quote = html[p] == '"' || html[p] == '\'' ? html[p++] : 0;
            const size_t value = p;
            while (p < html.size() && (quote ? html[p] != quote : !space(html[p]) && html[p] != '>' && html[p] != '<')) ++p;
            const auto attr = html.substr(value, p - value);
            if (quote && p < html.size()) ++p;
            const bool isSrc = key.size() == 3 && _strnicmp(key.data(), "src", 3) == 0;
            if ((key.size() == 6 && _strnicmp(key.data(), "srcset", 6) == 0) ||
                (key.size() == 11 && _strnicmp(key.data(), "data-srcset", 11) == 0)) {
                variants = candidateFromSet(attr);
            }
            if (isSrc || (key.size() == 8 && _strnicmp(key.data(), "data-src", 8) == 0)) {
                auto url = htmlUrl(attr);
                if (usable(url)) {
                    if (isSrc && publicUrl(url)) return url;
                    if (isSrc) embedded = std::move(url);
                    else lazy = std::move(url);
                }
            }
        }
        if (!lazy.empty()) return lazy;
        if (!variants.empty()) return variants;
        if (!embedded.empty()) return embedded;
    }
    return {};
}

Kind probe(IDataObject* data) {
    const auto& f = formats();
    if (offered(data, f.html)) return Kind::Image;
    // Проводник может предлагать и эскиз: для обычного файла оставляем оригинальную ссылку.
    // Веб-объект с URL и виртуальным файлом может одновременно предлагать временный HDROP.
    if (offered(data, CF_HDROP)) {
        if (offered(data, f.files) && (offered(data, f.url) || offered(data, f.urlA) || offered(data, f.moz)))
            return Kind::Image;
        return Kind::Files;
    }
    for (auto type : f.images)
        if (offered(data, type)) return Kind::Image;
    if (offered(data, f.files)) return Kind::Image;
    if (offered(data, f.url) || offered(data, f.urlA) || offered(data, f.moz)) return Kind::Link;
    if (offered(data, CF_UNICODETEXT)) return Kind::Text;
    return Kind::None;
}

std::vector<std::wstring> paths(IDataObject* data) {
    Medium m;
    std::vector<std::wstring> out;
    if (!m.get(data, CF_HDROP)) return out;
    const HDROP drop = (HDROP)m.value.hGlobal;
    const UINT count = std::min(500u, DragQueryFileW(drop, 0xffffffff, nullptr, 0));
    for (UINT i = 0; i < count; ++i) {
        const UINT n = DragQueryFileW(drop, i, nullptr, 0);
        if (!n || n > 32767) continue;
        std::wstring path(n + 1, 0);
        if (DragQueryFileW(drop, i, path.data(), n + 1) == n) {
            path.resize(n);
            out.push_back(std::move(path));
        }
    }
    return out;
}

std::vector<uint8_t> virtualContents(IDataObject* data) {
    for (DWORD type : {TYMED_ISTREAM, TYMED_HGLOBAL}) {
        Medium m;
        if (m.get(data, formats().contents, type, 0)) {
            auto bytes = bytesOf(m, kMaxBytes);
            if (!bytes.empty()) return bytes;
        }
    }
    return {};
}

Source read(IDataObject* data) {
    Source src;
    const auto& f = formats();
    for (auto type : f.images) {
        auto bytes = blob(data, type, kMaxBytes);
        if (bytes.empty()) continue;
        if ((type == CF_DIB || type == CF_DIBV5) && !toBmp(bytes)) continue;
        src.bytes = std::move(bytes);
        break;
    }
    const auto html = blob(data, f.html);
    if (!html.empty()) src.url = imageSource({(const char*)html.data(), html.size()});
    if (src.url.empty() && src.bytes.empty()) {
        for (auto type : {f.url, f.moz, f.urlA, (CLIPFORMAT)CF_UNICODETEXT}) {
            auto url = textOf(blob(data, type), type != f.urlA);
            if (!usable(url)) continue;
            // Без <img> не переходим по случайной ссылке/выделенному тексту на странице.
            const auto clean = url.substr(0, url.find_first_of(L"?#"));
            if (isImageName(clean) || _wcsnicmp(url.c_str(), L"data:image/", 11) == 0) {
                src.url = std::move(url);
                break;
            }
        }
    }
    if (src.bytes.empty()) src.virtualFile = hasVirtualImage(data);
    if(src.bytes.empty() && !src.virtualFile && src.url.empty()) {
        // Не загружаем адрес самой страницы. Только явный URL от источника или
        // выделенный текст. Разметка HTML не выполняется и не пишется на диск.
        for(auto format:{f.url,f.moz,f.urlA}) {
            auto url=textOf(blob(data,format,16384),format!=f.urlA);
            if(publicUrl(url)){src.note=std::move(url);src.link=true;break;}
        }
        if(src.note.empty()) {
            auto chars=blob(data,CF_UNICODETEXT,128*1024);
            if(!chars.empty() && !(chars.size()%2)) {
                src.note.resize(chars.size()/2);
                memcpy(src.note.data(),chars.data(),chars.size());
                src.note.resize(wcsnlen_s(src.note.data(),src.note.size()));
                if(src.note.find_first_not_of(L" \t\r\n")==src.note.npos) src.note.clear();
                src.link=publicUrl(src.note);
            }
        }
    }
    return src;
}

} // namespace tahoe::shelfimage
