#include "platform/Zip.h"
#include "core/Lang.h"

#include <cstring>
#include <set>

namespace tahoe::zip {

namespace {

// ───────────────────────────── deflate (RFC 1951) ─────────────────────────────
// Как deflate_slow в zlib с настройками уровня 6: LZ77 с цепочками хешей и «ленивым» поиском (совпадение берётся,
// только если со следующего байта не находится длиннее), блок — динамические коды Хаффмана, фиксированные или
// без сжатия, что короче

constexpr unsigned kWSize = 32768, kWMask = kWSize - 1;
constexpr unsigned kHashBits = 15, kHashSize = 1u << kHashBits;
constexpr unsigned kMinMatch = 3, kMaxMatch = 258;
constexpr unsigned kMinLookahead = kMaxMatch + kMinMatch + 1;
constexpr unsigned kMaxDist = kWSize - kMinLookahead;
constexpr unsigned kTooFar = 4096;                 // совпадение из 3 байт дальше этого — дороже трёх литералов
constexpr unsigned kGoodLength = 8, kMaxLazy = 16, kNiceLength = 128, kMaxChain = 128; // zlib, уровень 6
constexpr unsigned kSymBuf = 16384;                // символов в блоке
constexpr int kLCodes = 286, kDCodes = 30, kBLCodes = 19, kEndBlock = 256;
constexpr int kMaxBits = 15, kMaxBLBits = 7;

constexpr uint16_t kBaseLength[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                      31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kExtraLBits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kBaseDist[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr uint8_t kExtraDBits[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
constexpr uint8_t kExtraBLBits[kBLCodes] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 3, 7};
constexpr uint8_t kBLOrder[kBLCodes] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

// Канонические коды по длинам (биты — в обратном порядке: поток deflate пишется младшим битом вперёд)
void canonical(const uint8_t* lens, int n, uint16_t* codes) {
    uint16_t count[kMaxBits + 1] = {}, next[kMaxBits + 1] = {};
    for (int i = 0; i < n; ++i) count[lens[i]]++;
    count[0] = 0;
    uint16_t code = 0;
    for (int bits = 1; bits <= kMaxBits; ++bits) {
        code = (uint16_t)((code + count[bits - 1]) << 1);
        next[bits] = code;
    }
    for (int i = 0; i < n; ++i) {
        codes[i] = 0;
        if (!lens[i]) continue;
        uint16_t c = next[lens[i]]++, r = 0;
        for (int b = 0; b < lens[i]; ++b, c >>= 1) r = (uint16_t)((r << 1) | (c & 1));
        codes[i] = r;
    }
}

struct Tables {
    uint8_t lengthCode[256]; // длина − 3 → номер кода длины (0..28)
    uint8_t distCode[kWSize]; // расстояние − 1 → код расстояния
    uint8_t fixedLen[288], fixedDLen[kDCodes];
    uint16_t fixedCode[288], fixedDCode[kDCodes];
    Tables() {
        for (int c = 0; c < 28; ++c)
            for (int n = 0; n < (1 << kExtraLBits[c]); ++n) lengthCode[kBaseLength[c] - 3 + n] = (uint8_t)c;
        lengthCode[255] = 28; // длина 258 — свой код без доп. битов
        for (int c = 0; c < kDCodes; ++c)
            for (int n = 0; n < (1 << kExtraDBits[c]); ++n) distCode[kBaseDist[c] - 1 + n] = (uint8_t)c;
        // Фиксированные коды (RFC 1951, 3.2.6); 286 и 287 участвуют в построении, хоть и не встречаются
        for (int i = 0; i < 288; ++i) fixedLen[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
        for (int i = 0; i < kDCodes; ++i) fixedDLen[i] = 5;
        canonical(fixedLen, 288, fixedCode);
        canonical(fixedDLen, kDCodes, fixedDCode);
    }
};

const Tables& tables() {
    static const Tables t;
    return t;
}

// Длины кодов Хаффмана не длиннее maxBits. Используемых символов меньше двух — добавляются (код должен быть полным,
// как у zlib: иначе часть распаковщиков не принимает поток). Слишком длинные коды — частоты сглаживаются, заново
void huffmanLengths(const uint32_t* freqIn, int n, int maxBits, uint8_t* lens) {
    std::vector<uint32_t> freq(freqIn, freqIn + n);
    int used = 0;
    for (int i = 0; i < n; ++i) used += freq[i] > 0;
    for (int i = 0; used < 2 && i < n; ++i)
        if (!freq[i]) {
            freq[i] = 1;
            ++used;
        }
    struct Node {
        uint64_t weight;
        int parent;
    };
    std::vector<int> leaves;
    std::vector<Node> nodes;
    std::vector<int> depth;
    for (;;) {
        leaves.clear();
        for (int i = 0; i < n; ++i)
            if (freq[i]) leaves.push_back(i);
        std::sort(leaves.begin(), leaves.end(), [&](int a, int b) { return freq[a] != freq[b] ? freq[a] < freq[b] : a < b; });
        const int m = (int)leaves.size();
        nodes.assign(2 * m - 1, Node{0, -1});
        for (int i = 0; i < m; ++i) nodes[i].weight = freq[leaves[i]];
        // Две очереди: листья по возрастанию и внутренние узлы (появляются тоже по возрастанию)
        int leaf = 0, inner = m, next = m;
        auto take = [&] { return leaf < m && (inner >= next || nodes[leaf].weight <= nodes[inner].weight) ? leaf++ : inner++; };
        while (next < 2 * m - 1) {
            const int a = take(), b = take();
            nodes[next].weight = nodes[a].weight + nodes[b].weight;
            nodes[a].parent = nodes[b].parent = next;
            ++next;
        }
        depth.assign(2 * m - 1, 0);
        int deepest = 0;
        for (int i = 2 * m - 3; i >= 0; --i) depth[i] = depth[nodes[i].parent] + 1;
        for (int i = 0; i < m; ++i) deepest = std::max(deepest, depth[i]);
        if (deepest <= maxBits) {
            std::fill(lens, lens + n, (uint8_t)0);
            for (int i = 0; i < m; ++i) lens[leaves[i]] = (uint8_t)depth[i];
            return;
        }
        for (int i = 0; i < n; ++i)
            if (freq[i]) freq[i] = std::max<uint32_t>(1, freq[i] >> 1);
    }
}

// Длины кодов блока — повторами (16 — повторить прежнюю 3–6 раз, 17 и 18 — нули 3–10 и 11–138)
struct Rle {
    uint8_t sym, extra;
};
void rleLengths(const uint8_t* lens, int n, std::vector<Rle>& out) {
    for (int i = 0; i < n;) {
        const uint8_t cur = lens[i];
        int run = 1;
        while (i + run < n && lens[i + run] == cur) ++run;
        int left = run;
        if (cur == 0) {
            while (left >= 11) {
                const int k = std::min(left, 138);
                out.push_back({18, (uint8_t)(k - 11)});
                left -= k;
            }
            if (left >= 3) {
                out.push_back({17, (uint8_t)(left - 3)});
                left = 0;
            }
        } else {
            out.push_back({cur, 0});
            --left;
            while (left >= 3) {
                const int k = std::min(left, 6);
                out.push_back({16, (uint8_t)(k - 3)});
                left -= k;
            }
        }
        for (; left > 0; --left) out.push_back({cur, 0});
        i += run;
    }
}

class Deflater {
public:
    using Sink = std::function<bool(const uint8_t*, size_t)>;

    Deflater() {
        window_.assign(2 * kWSize + kMaxMatch + 8, 0);
        head_.assign(kHashSize, 0);
        prev_.assign(kWSize, 0);
        syms_.resize(kSymBuf);
    }
    // Новый поток (буферы остаются: на тысяче мелких файлов не выделяем память заново)
    void start(Sink sink) {
        sink_ = std::move(sink);
        std::fill(head_.begin(), head_.end(), (uint16_t)0); // prev_ не чистим: из цепочки читаются только свежие места
        strstart_ = lookahead_ = matchStart_ = prevMatch_ = 0;
        blockStart_ = 0;
        matchLength_ = prevLength_ = kMinMatch - 1;
        matchAvailable_ = false;
        bitBuf_ = 0;
        bitCount_ = 0;
        out_.clear();
        ok_ = true;
        resetBlock();
    }
    bool write(const uint8_t* p, size_t n) {
        while (n > 0 && ok_) {
            if (strstart_ >= kWSize + kMaxDist) slide();
            const size_t k = std::min<size_t>(n, 2 * kWSize - (strstart_ + lookahead_));
            std::memcpy(window_.data() + strstart_ + lookahead_, p, k);
            lookahead_ += (unsigned)k;
            p += k;
            n -= k;
            compress(false);
        }
        return ok_;
    }
    bool finish() {
        compress(true);
        flushBlock(true);
        if (bitCount_ > 0) out_.push_back((uint8_t)bitBuf_);
        bitBuf_ = 0;
        bitCount_ = 0;
        emit();
        return ok_;
    }

private:
    struct Sym {
        uint16_t dist; // 0 — литерал
        uint8_t lc;    // литерал или длина − 3
    };

    unsigned insert(unsigned pos) {
        const uint32_t v = (uint32_t)window_[pos] << 16 | (uint32_t)window_[pos + 1] << 8 | window_[pos + 2];
        const unsigned h = (v * 2654435761u) >> (32 - kHashBits);
        const unsigned old = head_[h];
        prev_[pos & kWMask] = (uint16_t)old;
        head_[h] = (uint16_t)pos;
        return old;
    }

    // Окно 64 КБ: верхняя половина переезжает вниз, места в цепочках — на 32 КБ меньше (старые пропадают)
    void slide() {
        std::memmove(window_.data(), window_.data() + kWSize, strstart_ + lookahead_ - kWSize);
        matchStart_ = matchStart_ >= kWSize ? matchStart_ - kWSize : 0;
        strstart_ -= kWSize;
        blockStart_ -= kWSize;
        for (uint16_t& h : head_) h = h >= kWSize ? (uint16_t)(h - kWSize) : 0;
        for (uint16_t& q : prev_) q = q >= kWSize ? (uint16_t)(q - kWSize) : 0;
    }

    unsigned longestMatch(unsigned cur) {
        const uint8_t* w = window_.data();
        const uint8_t* scan = w + strstart_;
        const uint8_t* strend = scan + kMaxMatch;
        const unsigned limit = strstart_ > kMaxDist ? strstart_ - kMaxDist : 0;
        unsigned chain = prevLength_ >= kGoodLength ? kMaxChain >> 2 : kMaxChain;
        const unsigned nice = std::min(kNiceLength, lookahead_);
        unsigned best = prevLength_;
        uint8_t end1 = scan[best - 1], end = scan[best];
        do {
            const uint8_t* m = w + cur;
            if (m[best] != end || m[best - 1] != end1 || m[0] != scan[0] || m[1] != scan[1]) continue;
            const uint8_t* s = scan + 2;
            m += 2;
            while (s < strend && *s == *m) ++s, ++m;
            const unsigned len = (unsigned)(s - scan);
            if (len > best) {
                matchStart_ = cur;
                best = len;
                if (len >= nice) break;
                end1 = scan[best - 1];
                end = scan[best];
            }
        } while ((cur = prev_[cur & kWMask]) > limit && --chain != 0);
        return std::min(best, lookahead_);
    }

    // flush — входа больше не будет: дожать всё, что осталось в окне
    void compress(bool flush) {
        while (ok_) {
            if (lookahead_ < kMinLookahead && !flush) return;
            if (lookahead_ == 0) break;
            const unsigned hashHead = lookahead_ >= kMinMatch ? insert(strstart_) : 0;
            prevLength_ = matchLength_;
            prevMatch_ = matchStart_;
            matchLength_ = kMinMatch - 1;
            if (hashHead != 0 && prevLength_ < kMaxLazy && strstart_ - hashHead <= kMaxDist) {
                matchLength_ = longestMatch(hashHead);
                if (matchLength_ == kMinMatch && strstart_ - matchStart_ > kTooFar) matchLength_ = kMinMatch - 1;
            }
            if (prevLength_ >= kMinMatch && matchLength_ <= prevLength_) {
                // Совпадение с прошлого байта не хуже нового — берём его
                const unsigned maxInsert = strstart_ + lookahead_ - kMinMatch;
                const bool full = tally(strstart_ - 1 - prevMatch_, prevLength_ - kMinMatch);
                lookahead_ -= prevLength_ - 1;
                prevLength_ -= 2;
                do {
                    if (++strstart_ <= maxInsert) insert(strstart_);
                } while (--prevLength_ != 0);
                matchAvailable_ = false;
                matchLength_ = kMinMatch - 1;
                ++strstart_;
                if (full) flushBlock(false);
            } else if (matchAvailable_) {
                // Новое совпадение длиннее: прошлый байт уходит литералом
                const bool full = tally(0, window_[strstart_ - 1]);
                if (full) flushBlock(false);
                ++strstart_;
                --lookahead_;
            } else {
                matchAvailable_ = true;
                ++strstart_;
                --lookahead_;
            }
        }
        if (matchAvailable_) {
            tally(0, window_[strstart_ - 1]);
            matchAvailable_ = false;
        }
    }

    bool tally(unsigned dist, unsigned lc) {
        syms_[symCount_++] = Sym{(uint16_t)dist, (uint8_t)lc};
        if (dist == 0) {
            lfreq_[lc]++;
        } else {
            lfreq_[tables().lengthCode[lc] + kEndBlock + 1]++;
            dfreq_[tables().distCode[dist - 1]]++;
        }
        return symCount_ == kSymBuf - 1;
    }

    void resetBlock() {
        std::fill(std::begin(lfreq_), std::end(lfreq_), 0u);
        std::fill(std::begin(dfreq_), std::end(dfreq_), 0u);
        lfreq_[kEndBlock] = 1;
        symCount_ = 0;
    }

    void sendBits(uint32_t value, int n) {
        bitBuf_ |= (uint64_t)value << bitCount_;
        bitCount_ += n;
        while (bitCount_ >= 8) {
            out_.push_back((uint8_t)bitBuf_);
            bitBuf_ >>= 8;
            bitCount_ -= 8;
        }
    }

    void compressBlock(const uint16_t* lcode, const uint8_t* llen, const uint16_t* dcode, const uint8_t* dlen) {
        const Tables& T = tables();
        for (unsigned i = 0; i < symCount_; ++i) {
            const Sym s = syms_[i];
            if (s.dist == 0) {
                sendBits(lcode[s.lc], llen[s.lc]);
                continue;
            }
            const int code = T.lengthCode[s.lc];
            sendBits(lcode[code + kEndBlock + 1], llen[code + kEndBlock + 1]);
            if (kExtraLBits[code]) sendBits(s.lc + kMinMatch - kBaseLength[code], kExtraLBits[code]);
            const int dc = T.distCode[s.dist - 1];
            sendBits(dcode[dc], dlen[dc]);
            if (kExtraDBits[dc]) sendBits(s.dist - kBaseDist[dc], kExtraDBits[dc]);
        }
        sendBits(lcode[kEndBlock], llen[kEndBlock]);
    }

    void storedBlock(const uint8_t* data, size_t len, bool last) {
        do {
            const size_t k = std::min<size_t>(len, 65535);
            sendBits(last && k == len ? 1 : 0, 1);
            sendBits(0, 2);
            if (bitCount_ > 0) out_.push_back((uint8_t)bitBuf_);
            bitBuf_ = 0;
            bitCount_ = 0;
            const uint16_t n16 = (uint16_t)k, nn = (uint16_t)~n16;
            out_.push_back((uint8_t)n16);
            out_.push_back((uint8_t)(n16 >> 8));
            out_.push_back((uint8_t)nn);
            out_.push_back((uint8_t)(nn >> 8));
            out_.insert(out_.end(), data, data + k);
            data += k;
            len -= k;
        } while (len > 0);
    }

    void flushBlock(bool last) {
        const Tables& T = tables();
        uint8_t llen[kLCodes], dlen[kDCodes], bllen[kBLCodes];
        huffmanLengths(lfreq_, kLCodes, kMaxBits, llen);
        huffmanLengths(dfreq_, kDCodes, kMaxBits, dlen);
        int hlit = kLCodes, hdist = kDCodes;
        while (hlit > 257 && llen[hlit - 1] == 0) --hlit;
        while (hdist > 1 && dlen[hdist - 1] == 0) --hdist;
        rle_.clear();
        rleLengths(llen, hlit, rle_);
        rleLengths(dlen, hdist, rle_);
        uint32_t blfreq[kBLCodes] = {};
        for (const Rle& r : rle_) blfreq[r.sym]++;
        huffmanLengths(blfreq, kBLCodes, kMaxBLBits, bllen);
        int hclen = kBLCodes;
        while (hclen > 4 && bllen[kBLOrder[hclen - 1]] == 0) --hclen;
        // Длина блока в битах: динамические коды, фиксированные, без сжатия
        uint64_t extra = 0;
        for (int c = 0; c < 29; ++c) extra += (uint64_t)lfreq_[kEndBlock + 1 + c] * kExtraLBits[c];
        for (int c = 0; c < kDCodes; ++c) extra += (uint64_t)dfreq_[c] * kExtraDBits[c];
        uint64_t dyn = 3 + 14 + 3 * (uint64_t)hclen + extra, fixed = 3 + extra;
        for (const Rle& r : rle_) dyn += bllen[r.sym] + kExtraBLBits[r.sym];
        for (int i = 0; i < kLCodes; ++i) {
            dyn += (uint64_t)lfreq_[i] * llen[i];
            fixed += (uint64_t)lfreq_[i] * T.fixedLen[i];
        }
        for (int i = 0; i < kDCodes; ++i) {
            dyn += (uint64_t)dfreq_[i] * dlen[i];
            fixed += (uint64_t)dfreq_[i] * T.fixedDLen[i];
        }
        // Без сжатия — только пока байты блока ещё в окне
        const int64_t storedLen = blockStart_ >= 0 ? (int64_t)strstart_ - blockStart_ : -1;
        const uint64_t storedBytes = storedLen >= 0 ? (uint64_t)storedLen + 5 * ((uint64_t)storedLen / 65535 + 1) : UINT64_MAX;
        if (storedBytes <= (std::min(dyn, fixed) + 7) / 8) {
            storedBlock(window_.data() + blockStart_, (size_t)storedLen, last);
        } else if (fixed <= dyn) {
            sendBits(last ? 1 : 0, 1);
            sendBits(1, 2);
            compressBlock(T.fixedCode, T.fixedLen, T.fixedDCode, T.fixedDLen);
        } else {
            uint16_t lcode[kLCodes], dcode[kDCodes], blcode[kBLCodes];
            canonical(llen, kLCodes, lcode);
            canonical(dlen, kDCodes, dcode);
            canonical(bllen, kBLCodes, blcode);
            sendBits(last ? 1 : 0, 1);
            sendBits(2, 2);
            sendBits(hlit - 257, 5);
            sendBits(hdist - 1, 5);
            sendBits(hclen - 4, 4);
            for (int i = 0; i < hclen; ++i) sendBits(bllen[kBLOrder[i]], 3);
            for (const Rle& r : rle_) {
                sendBits(blcode[r.sym], bllen[r.sym]);
                if (kExtraBLBits[r.sym]) sendBits(r.extra, kExtraBLBits[r.sym]);
            }
            compressBlock(lcode, llen, dcode, dlen);
        }
        resetBlock();
        blockStart_ = strstart_;
        emit();
    }

    void emit() {
        if (!out_.empty() && ok_ && !sink_(out_.data(), out_.size())) ok_ = false;
        out_.clear();
    }

    Sink sink_;
    std::vector<uint8_t> window_;
    std::vector<uint16_t> head_, prev_;
    unsigned strstart_ = 0, lookahead_ = 0, matchStart_ = 0, prevMatch_ = 0;
    unsigned matchLength_ = kMinMatch - 1, prevLength_ = kMinMatch - 1;
    bool matchAvailable_ = false;
    int64_t blockStart_ = 0;
    std::vector<Sym> syms_;
    unsigned symCount_ = 0;
    uint32_t lfreq_[kLCodes] = {}, dfreq_[kDCodes] = {};
    std::vector<Rle> rle_;
    uint64_t bitBuf_ = 0;
    int bitCount_ = 0;
    std::vector<uint8_t> out_;
    bool ok_ = true;
};

// ───────────────────────────── файл архива ─────────────────────────────

struct Bytes {
    std::vector<uint8_t> b;
    void u8(uint32_t v) { b.push_back((uint8_t)v); }
    void u16(uint32_t v) {
        u8(v);
        u8(v >> 8);
    }
    void u32(uint32_t v) {
        u16(v & 0xFFFF);
        u16(v >> 16);
    }
    void u64(uint64_t v) {
        u32((uint32_t)v);
        u32((uint32_t)(v >> 32));
    }
    void str(const std::string& s) { b.insert(b.end(), s.begin(), s.end()); }
    void add(const Bytes& o) { b.insert(b.end(), o.b.begin(), o.b.end()); }
};

// Запись с буфером; patch — дописать место, которое уже позади (CRC и размеры в заголовке файла)
class Output {
public:
    explicit Output(HANDLE h) : h_(h) { buf_.reserve(kBuf); }
    bool write(const void* p, size_t n) {
        const uint8_t* b = static_cast<const uint8_t*>(p);
        pos_ += n;
        while (n > 0 && ok_) {
            const size_t k = std::min(n, kBuf - buf_.size());
            buf_.insert(buf_.end(), b, b + k);
            b += k;
            n -= k;
            if (buf_.size() == kBuf) flush();
        }
        return ok_;
    }
    bool write(const Bytes& b) { return write(b.b.data(), b.b.size()); }
    bool flush() {
        for (size_t off = 0; ok_ && off < buf_.size();) {
            DWORD done = 0;
            ok_ = WriteFile(h_, buf_.data() + off, (DWORD)std::min<size_t>(buf_.size() - off, 1u << 30), &done, nullptr) && done > 0;
            off += done;
        }
        buf_.clear();
        return ok_;
    }
    bool patch(uint64_t at, const Bytes& b) {
        if (!flush()) return false;
        LARGE_INTEGER li;
        li.QuadPart = (LONGLONG)at;
        DWORD done = 0;
        ok_ = SetFilePointerEx(h_, li, nullptr, FILE_BEGIN) && WriteFile(h_, b.b.data(), (DWORD)b.b.size(), &done, nullptr) &&
              done == b.b.size();
        li.QuadPart = 0;
        ok_ = ok_ && SetFilePointerEx(h_, li, nullptr, FILE_END);
        return ok_;
    }
    uint64_t pos() const { return pos_; }

private:
    static constexpr size_t kBuf = 1 << 20;
    HANDLE h_;
    std::vector<uint8_t> buf_;
    uint64_t pos_ = 0;
    bool ok_ = true;
};

struct Entry {
    std::wstring path;  // на диске
    std::wstring shown; // имя для хода операции и ошибок
    std::string name;   // в архиве: UTF-8, «/» между папками, у папки «/» в конце
    bool dir = false;
    DWORD attrs = 0;
    uint64_t size = 0;  // по обходу: ход операции и нужен ли ZIP64 уже в заголовке файла
    FILETIME mtime{};
    // после записи
    uint32_t crc = 0;
    uint64_t csize = 0, usize = 0, offset = 0;
    uint16_t method = 0; // 8 — deflate, 0 — без сжатия (папки и пустые файлы)
    bool zip64Local = false;
};

std::wstring nameOf(const std::wstring& p) {
    const size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

std::string utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

bool ascii(const std::string& s) {
    for (char c : s)
        if ((unsigned char)c >= 0x80) return false;
    return true;
}

// Пути длиннее MAX_PATH — через «\\?\»
std::wstring extended(const std::wstring& p) {
    if (p.size() < 240 || p.rfind(L"\\\\?\\", 0) == 0) return p;
    if (p.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + p.substr(2);
    return L"\\\\?\\" + p;
}

void dosTime(const FILETIME& ft, uint16_t& time, uint16_t& date) {
    FILETIME local{};
    WORD d = 0, t = 0;
    if (FileTimeToLocalFileTime(&ft, &local) && FileTimeToDosDateTime(&local, &d, &t)) {
        date = d;
        time = t;
    } else {
        date = (1 << 5) | 1; // 1 января 1980: раньше формат DOS не умеет
        time = 0;
    }
}

uint32_t unixTime(const FILETIME& ft) {
    const uint64_t t = (uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime, epoch = 116444736000000000ull;
    return t <= epoch ? 0 : (uint32_t)std::min<uint64_t>((t - epoch) / 10000000ull, 0xFFFFFFFFull);
}

// Ход операции: не чаще 10 раз в секунду
struct Reporter {
    const Progress& p;
    uint64_t total = 0, done = 0;
    ULONGLONG last = 0;
    void tick(const std::wstring& name) {
        if (!p.update) return;
        const ULONGLONG now = GetTickCount64();
        if (now - last < 100) return;
        last = now;
        p.update(done, total, name);
    }
    bool cancelled() const { return p.cancelled && p.cancelled(); }
    bool accept(const std::wstring& path,std::wstring& error,HANDLE opened=nullptr) const {
        if(!p.verify) return true;
        try {if(p.verify(path,opened)) return true;} catch(...) {}
        error=lang::tr(L"Объект изменился. Обновите список");
        return false;
    }
};

constexpr DWORD needRecall=FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_OFFLINE|
    FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS|FILE_ATTRIBUTE_RECALL_ON_OPEN;
// Содержимое папки — рекурсивно. Ссылки на папки (символические, точки соединения) не обходим: можно уйти по кругу.
// Папки OneDrive «по запросу» — тоже точки повторной обработки, но не ссылки: их обходим (файлы докачаются при чтении)
bool walk(const std::wstring& dir, const std::wstring& rel, const std::wstring& skip, std::vector<Entry>& out, Reporter& rep,
          std::wstring& error) {
    if(std::count(rel.begin(),rel.end(),L'/')>128) {error=lang::tr(L"Слишком глубокая вложенность папок");return false;}
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileExW(extended(dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (f == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND) return true;
        error = lang::trf(L"нет доступа к папке {0}.", {lang::quoted(nameOf(dir))});
        return false;
    }
    bool ok = true;
    do {
        if(rep.p.requireNew && out.size()>=100000) {ok=false;error=lang::tr(L"Слишком много файлов в архиве");break;}
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        Entry e;
        e.path = dir + L"\\" + name;
        if (_wcsicmp(e.path.c_str(), skip.c_str()) == 0) continue; // сам архив
        if(!rep.accept(e.path,error)) {ok=false;break;}
        e.shown = name;
        e.attrs = fd.dwFileAttributes;
        if(rep.p.plainOnly && (e.attrs&needRecall)) {
            error=lang::tr(L"Для ссылок и облачных файлов используйте Проводник");ok=false;break;
        }
        e.mtime = fd.ftLastWriteTime;
        e.dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (e.dir && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(fd.dwReserved0)) continue;
        const std::wstring r = rel + name;
        if (e.dir) {
            e.name = utf8(r) + "/";
            out.push_back(e);
            ok = walk(e.path, r + L"/", skip, out, rep, error);
        } else {
            e.name = utf8(r);
            e.size = (uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
            rep.total += e.size;
            out.push_back(e);
        }
        rep.tick(name);
        if (rep.cancelled()) ok = false;
    } while (ok && FindNextFileW(f, &fd));
    if(ok && GetLastError()!=ERROR_NO_MORE_FILES) {
        ok=false;error=lang::trf(L"нет доступа к папке {0}.",{lang::quoted(nameOf(dir))});
    }
    FindClose(f);
    return ok;
}

Bytes localHeader(const Entry& e) {
    uint16_t time = 0, date = 0;
    dosTime(e.mtime, time, date);
    Bytes b;
    b.u32(0x04034b50);
    b.u16(e.zip64Local ? 45 : 20);
    b.u16(ascii(e.name) ? 0 : 0x0800); // бит 11 — имя в UTF-8
    b.u16(e.method);
    b.u16(time);
    b.u16(date);
    b.u32(0);                                 // CRC — после данных
    b.u32(e.zip64Local ? 0xFFFFFFFF : 0);     // размеры — после данных
    b.u32(e.zip64Local ? 0xFFFFFFFF : 0);
    b.u16((uint32_t)e.name.size());
    b.u16((e.zip64Local ? 20 : 0) + 9);
    b.str(e.name);
    if (e.zip64Local) {
        b.u16(0x0001);
        b.u16(16);
        b.u64(0);
        b.u64(0);
    }
    b.u16(0x5455); // время изменения в UTC (точнее DOS, без часового пояса) — его читают macOS, 7-Zip, Info-ZIP
    b.u16(5);
    b.u8(1);
    b.u32(unixTime(e.mtime));
    return b;
}

// Данные файла: deflate (пустой при обходе — без сжатия); CRC и размеры — по ходу чтения
bool writeData(Output& out, Entry& e, Deflater& deflater, std::vector<uint8_t>& buf, Reporter& rep, std::wstring& error) {
    HANDLE f=CreateFileW(extended(e.path).c_str(),GENERIC_READ,
        rep.p.plainOnly?FILE_SHARE_READ:FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,
        OPEN_EXISTING,FILE_FLAG_SEQUENTIAL_SCAN|(rep.p.plainOnly?FILE_FLAG_OPEN_REPARSE_POINT:0),nullptr);
    if(f!=INVALID_HANDLE_VALUE && rep.p.plainOnly) {
        BY_HANDLE_FILE_INFORMATION st{};
        if(!GetFileInformationByHandle(f,&st) || (st.dwFileAttributes&needRecall) ||
           ((uint64_t(st.nFileSizeHigh)<<32)|st.nFileSizeLow)!=e.size || CompareFileTime(&st.ftLastWriteTime,&e.mtime)) {
            CloseHandle(f);f=INVALID_HANDLE_VALUE;
        }
    }
    if (f == INVALID_HANDLE_VALUE) {
        error = lang::trf(L"нет доступа к файлу {0}.", {lang::quoted(e.shown)});
        return false;
    }
    if(!rep.accept(e.path,error,f)) {
        CloseHandle(f);
        return false;
    }
    if (e.method == 8) deflater.start([&](const uint8_t* p, size_t n) {
        e.csize += n;
        return out.write(p, n);
    });
    bool ok = true;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(f, buf.data(), (DWORD)buf.size(), &got, nullptr)) {
            error = lang::trf(L"не удалось прочитать файл {0}.", {lang::quoted(e.shown)});
            ok = false;
            break;
        }
        if (got == 0) break;
        e.crc = crc32(e.crc, buf.data(), got);
        e.usize += got;
        if (e.method == 8) ok = deflater.write(buf.data(), got);
        else {
            e.csize += got;
            ok = out.write(buf.data(), got);
        }
        rep.done += got;
        rep.tick(e.shown);
        if (!ok || rep.cancelled()) {
            ok = false;
            break;
        }
    }
    CloseHandle(f);
    if (ok && e.method == 8) ok = deflater.finish();
    // Без ZIP64 в заголовке файла размеры обязаны уместиться в 4 байта (файл вырос, пока сжимали)
    if (ok && !e.zip64Local && (e.usize >= 0xFFFFFFFF || e.csize >= 0xFFFFFFFF)) {
        error = lang::trf(L"файл {0} изменился во время сжатия.", {lang::quoted(e.shown)});
        ok = false;
    }
    return ok;
}

} // namespace

uint32_t crc32(uint32_t crc, const uint8_t* data, size_t size) {
    static const auto table = [] {
        std::vector<uint32_t> t(256);
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

std::vector<uint8_t> deflate(const uint8_t* data, size_t size) {
    std::vector<uint8_t> out;
    Deflater d;
    d.start([&](const uint8_t* p, size_t n) {
        out.insert(out.end(), p, p + n);
        return true;
    });
    d.write(data, size);
    d.finish();
    return out;
}

bool create(const std::wstring& zipPath, const std::vector<std::wstring>& paths, const Progress& progress, std::wstring& error) {
    error.clear();
    Reporter rep{progress};
    // 1. Что сжимать: объекты и всё в папках
    std::vector<Entry> entries;
    std::set<std::wstring> top;
    for (const std::wstring& p : paths) {
        if(!rep.accept(p,error)) return false;
        WIN32_FILE_ATTRIBUTE_DATA a{};
        if (!GetFileAttributesExW(extended(p).c_str(), GetFileExInfoStandard, &a)) {
            error = lang::trf(L"не найден объект {0}.", {lang::quoted(nameOf(p))});
            return false;
        }
        Entry e;
        e.path = p;
        e.shown = nameOf(p);
        if(e.shown.empty() || e.shown==L"." || e.shown==L".." || e.shown.find(L':')!=std::wstring::npos) {
            error=lang::tr(L"Недопустимое имя файла");return false;
        }
        if(progress.requireNew) {
            const auto original=e.shown;
            auto dot=original.find_last_of(L'.');
            if(!dot || dot==std::wstring::npos || (a.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)) dot=original.size();
            for(unsigned n=2;!top.insert(toLower(e.shown)).second;++n) {
                const auto suffix=L" ("+std::to_wstring(n)+L")";
                auto stem=original.substr(0,dot);
                auto ext=original.substr(dot);
                if(suffix.size()+ext.size()>=255) {stem=original;ext.clear();}
                stem.resize(std::min(stem.size(),255-suffix.size()-ext.size()));
                if(!stem.empty() && stem.back()>=0xd800 && stem.back()<=0xdbff) stem.pop_back();
                e.shown=stem+suffix+ext;
            }
        }
        e.attrs = a.dwFileAttributes;
        if(progress.plainOnly && (e.attrs&needRecall)) {
            error=lang::tr(L"Для ссылок и облачных файлов используйте Проводник");return false;
        }
        e.mtime = a.ftLastWriteTime;
        e.dir = (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (e.dir) {
            e.name = utf8(e.shown) + "/";
            entries.push_back(e);
            if (!walk(p, e.shown + L"/", zipPath, entries, rep, error)) return false;
        } else {
            e.name = utf8(e.shown);
            e.size = (uint64_t)a.nFileSizeHigh << 32 | a.nFileSizeLow;
            rep.total += e.size;
            entries.push_back(e);
        }
        if (rep.cancelled()) return false;
    }
    for (const Entry& e : entries)
        if (e.name.size() > 0xFFFF) {
            error = lang::trf(L"слишком длинный путь у {0}.", {lang::quoted(e.shown)});
            return false;
        }

    // 2. Архив: заголовок и данные каждого файла, затем оглавление (центральный каталог)
    HANDLE h = CreateFileW(extended(zipPath).c_str(), GENERIC_WRITE|(progress.requireNew?DELETE:0), 0, nullptr, progress.requireNew?CREATE_NEW:CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = lang::trf(L"не удалось создать архив {0}.", {lang::quoted(nameOf(zipPath))});
        return false;
    }
    Output out(h);
    Deflater deflater;
    std::vector<uint8_t> buf(1 << 20);
    bool ok = true;
    for (Entry& e : entries) {
        e.method = e.dir || e.size == 0 ? 0 : 8;
        // У файлов около 4 ГБ и больше размеры — 8-байтные (ZIP64) уже в заголовке: запас на рост при сжатии
        e.zip64Local = !e.dir && e.size >= 0xFFFFFFFFull - (16ull << 20);
        e.offset = out.pos();
        const Bytes header = localHeader(e);
        ok = out.write(header);
        if (ok && !e.dir) ok = writeData(out, e, deflater, buf, rep, error);
        if (ok && !e.dir) {
            Bytes fix;
            fix.u32(e.crc);
            if (e.zip64Local) {
                ok = out.patch(e.offset + 14, fix);
                Bytes sizes;
                sizes.u64(e.usize);
                sizes.u64(e.csize);
                ok = ok && out.patch(e.offset + 30 + e.name.size() + 4, sizes);
            } else {
                fix.u32((uint32_t)e.csize);
                fix.u32((uint32_t)e.usize);
                ok = out.patch(e.offset + 14, fix);
            }
        }
        if (!ok || rep.cancelled()) {
            ok = false;
            break;
        }
    }
    const uint64_t cdStart = out.pos();
    for (const Entry& e : entries) {
        if (!ok) break;
        uint16_t time = 0, date = 0;
        dosTime(e.mtime, time, date);
        const bool bigU = e.zip64Local || e.usize >= 0xFFFFFFFF, bigC = e.zip64Local || e.csize >= 0xFFFFFFFF, bigO = e.offset >= 0xFFFFFFFF;
        Bytes z64;
        if (bigU) z64.u64(e.usize);
        if (bigC) z64.u64(e.csize);
        if (bigO) z64.u64(e.offset);
        Bytes b;
        b.u32(0x02014b50);
        b.u16(45); // создан: ZIP 4.5, Windows (атрибуты — DOS)
        b.u16(z64.b.empty() ? 20 : 45);
        b.u16(ascii(e.name) ? 0 : 0x0800);
        b.u16(e.method);
        b.u16(time);
        b.u16(date);
        b.u32(e.crc);
        b.u32(bigC ? 0xFFFFFFFF : (uint32_t)e.csize);
        b.u32(bigU ? 0xFFFFFFFF : (uint32_t)e.usize);
        b.u16((uint32_t)e.name.size());
        b.u16((z64.b.empty() ? 0 : 4 + (uint32_t)z64.b.size()) + 9);
        b.u16(0); // комментарий
        b.u16(0); // номер диска
        b.u16(0); // внутренние атрибуты
        b.u32(e.attrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_ARCHIVE));
        b.u32(bigO ? 0xFFFFFFFF : (uint32_t)e.offset);
        b.str(e.name);
        if (!z64.b.empty()) {
            b.u16(0x0001);
            b.u16((uint32_t)z64.b.size());
            b.add(z64);
        }
        b.u16(0x5455);
        b.u16(5);
        b.u8(1);
        b.u32(unixTime(e.mtime));
        ok = out.write(b);
    }
    if (ok) {
        const uint64_t cdSize = out.pos() - cdStart, count = entries.size();
        Bytes b;
        if (count >= 0xFFFF || cdSize >= 0xFFFFFFFF || cdStart >= 0xFFFFFFFF) {
            const uint64_t at = out.pos();
            b.u32(0x06064b50); // конец каталога ZIP64
            b.u64(44);
            b.u16(45);
            b.u16(45);
            b.u32(0);
            b.u32(0);
            b.u64(count);
            b.u64(count);
            b.u64(cdSize);
            b.u64(cdStart);
            b.u32(0x07064b50); // где он
            b.u32(0);
            b.u64(at);
            b.u32(1);
        }
        b.u32(0x06054b50);
        b.u16(0);
        b.u16(0);
        b.u16((uint32_t)std::min<uint64_t>(count, 0xFFFF));
        b.u16((uint32_t)std::min<uint64_t>(count, 0xFFFF));
        b.u32((uint32_t)std::min<uint64_t>(cdSize, 0xFFFFFFFF));
        b.u32((uint32_t)std::min<uint64_t>(cdStart, 0xFFFFFFFF));
        b.u16(0);
        ok = out.write(b) && out.flush();
    }
    if(!ok && progress.requireNew) {
        FILE_DISPOSITION_INFO remove{TRUE};
        SetFileInformationByHandle(h,FileDispositionInfo,&remove,sizeof(remove));
    }
    CloseHandle(h);
    if (!ok) {
        if(!progress.requireNew) DeleteFileW(extended(zipPath).c_str());
        if (error.empty() && !rep.cancelled()) error = lang::tr(L"не удалось записать архив (нет места на диске?).");
        return false;
    }
    if (progress.update) progress.update(rep.total, rep.total, L"");
    return true;
}

// ───────────────────────────── inflate (RFC 1951) ─────────────────────────────
// Как puff из zlib: канонические коды Хаффмана декодируются побитно по числу кодов каждой длины — просто и проверяемо;
// для архивов значков (PNG, в основном без сжатия) скорости хватает с запасом

namespace {

struct BitIn {
    const uint8_t* p;
    size_t n, pos = 0;
    uint32_t buf = 0;
    int cnt = 0;
    bool err = false;
    std::function<bool()> more;
    int bits(int need) {
        uint32_t v = buf;
        while (cnt < need) {
            if (pos >= n && (!more || !more())) {
                err = true;
                return 0;
            }
            v |= (uint32_t)p[pos++] << cnt;
            cnt += 8;
        }
        buf = need < 32 ? v >> need : 0;
        cnt -= need;
        return (int)(v & ((1u << need) - 1));
    }
};

struct Huffman {
    uint16_t count[kMaxBits + 1];
    uint16_t symbol[kLCodes + 2];
};

// Код по длинам; < 0 — длин больше, чем кодов этой длины может быть (испорченный поток)
int buildHuffman(Huffman& h, const uint8_t* lengths, int n) {
    memset(h.count, 0, sizeof(h.count));
    for (int i = 0; i < n; ++i) h.count[lengths[i]]++;
    if (h.count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len <= kMaxBits; ++len) {
        left <<= 1;
        left -= h.count[len];
        if (left < 0) return -1;
    }
    uint16_t offs[kMaxBits + 1] = {};
    for (int len = 1; len < kMaxBits; ++len) offs[len + 1] = offs[len] + h.count[len];
    for (int i = 0; i < n; ++i)
        if (lengths[i]) h.symbol[offs[lengths[i]]++] = (uint16_t)i;
    return left;
}

int decodeSymbol(BitIn& s, const Huffman& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= kMaxBits; ++len) {
        code |= s.bits(1);
        if (s.err) return -1;
        const int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

template<class OutputBytes> bool inflateCodes(BitIn& s, OutputBytes& out, const Huffman& lit, const Huffman& dist, size_t limit) {
    for (;;) {
        int sym = decodeSymbol(s, lit);
        if (sym < 0) return false;
        if (sym < 256) {
            if (out.size() >= limit) return false;
            out.push_back((uint8_t)sym);
        } else if (sym == kEndBlock) {
            return true;
        } else {
            sym -= 257;
            if (sym >= 29) return false;
            const size_t len = kBaseLength[sym] + s.bits(kExtraLBits[sym]);
            const int ds = decodeSymbol(s, dist);
            if (ds < 0 || ds >= 30) return false;
            const size_t d = kBaseDist[ds] + s.bits(kExtraDBits[ds]);
            if (s.err || d > out.size() || out.size() + len > limit) return false;
            const size_t from = out.size() - d;
            for (size_t i = 0; i < len; ++i) {
                const uint8_t b = out[from + i];
                out.push_back(b);
            }
        }
    }
}

template<class OutputBytes> bool inflateDynamic(BitIn& s, OutputBytes& out, size_t limit) {
    const int nlen = s.bits(5) + 257, ndist = s.bits(5) + 1, ncode = s.bits(4) + 4;
    if (s.err || nlen > kLCodes || ndist > kDCodes) return false;
    uint8_t lengths[kLCodes + kDCodes] = {};
    for (int i = 0; i < ncode; ++i) lengths[kBLOrder[i]] = (uint8_t)s.bits(3);
    Huffman lencode, distcode;
    if (s.err || buildHuffman(lencode, lengths, kBLCodes) != 0) return false;
    for (int i = 0; i < nlen + ndist;) {
        int sym = decodeSymbol(s, lencode);
        if (sym < 0) return false;
        if (sym < 16) {
            lengths[i++] = (uint8_t)sym;
            continue;
        }
        uint8_t len = 0;
        int rep = 0;
        if (sym == 16) {
            if (i == 0) return false;
            len = lengths[i - 1];
            rep = 3 + s.bits(2);
        } else if (sym == 17) {
            rep = 3 + s.bits(3);
        } else {
            rep = 11 + s.bits(7);
        }
        if (s.err || i + rep > nlen + ndist) return false;
        while (rep--) lengths[i++] = len;
    }
    if (lengths[kEndBlock] == 0) return false;
    // Неполный код допустим только из одного символа (так пишут кодировщики для одного литерала или расстояния)
    const int litLeft = buildHuffman(lencode, lengths, nlen);
    if (litLeft < 0 || (litLeft > 0 && nlen - lencode.count[0] != 1)) return false;
    const int distLeft = buildHuffman(distcode, lengths + nlen, ndist);
    if (distLeft < 0 || (distLeft > 0 && ndist - distcode.count[0] != 1)) return false;
    return inflateCodes(s, out, lencode, distcode, limit);
}

template<class OutputBytes> bool inflateFixed(BitIn& s, OutputBytes& out, size_t limit) {
    static const auto codes = [] {
        std::pair<Huffman, Huffman> c;
        uint8_t lengths[288];
        int i = 0;
        for (; i < 144; ++i) lengths[i] = 8;
        for (; i < 256; ++i) lengths[i] = 9;
        for (; i < 280; ++i) lengths[i] = 7;
        for (; i < 288; ++i) lengths[i] = 8;
        buildHuffman(c.first, lengths, 288);
        for (i = 0; i < 30; ++i) lengths[i] = 5;
        buildHuffman(c.second, lengths, 30);
        return c;
    }();
    return inflateCodes(s, out, codes.first, codes.second, limit);
}

template<class OutputBytes> bool inflateStored(BitIn& s, OutputBytes& out, size_t limit) {
    s.buf = 0; // до границы байта
    s.cnt = 0;
    const unsigned len=s.bits(16);
    const unsigned nlen=s.bits(16);
    if(s.err || len!=(~nlen&0xFFFF) || out.size()>limit || len>limit-out.size()) return false;
    for(unsigned i=0;i<len;++i) {
        const auto byte=s.bits(8);
        if(s.err) return false;
        out.push_back(uint8_t(byte));
    }
    return true;
}

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32); }

bool readAt(HANDLE h, uint64_t offset, uint8_t* buf, size_t size) {
    OVERLAPPED ov{};
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    while (size) {
        DWORD got = 0;
        const DWORD part = (DWORD)std::min<size_t>(size, 1u << 30);
        if (!ReadFile(h, buf, part, &got, &ov) || !got) return false;
        buf += got;
        size -= got;
        offset += got;
        ov.Offset = (DWORD)offset;
        ov.OffsetHigh = (DWORD)(offset >> 32);
    }
    return true;
}

} // namespace

template<class OutputBytes> bool inflateBlocks(BitIn& s,OutputBytes& out,size_t limit) {
    for (;;) {
        const int last = s.bits(1), type = s.bits(2);
        if (s.err) return false;
        const bool ok = type == 0 ? inflateStored(s, out, limit) : type == 1 ? inflateFixed(s, out, limit)
                      : type == 2 ? inflateDynamic(s, out, limit) : false;
        if (!ok) return false;
        if (last) return true;
    }
}

// ───────────────────────────── чтение ZIP ─────────────────────────────

bool inflate(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t limit) {
    BitIn s{data,size};
    return inflateBlocks(s,out,limit);
}

Reader::~Reader() {
    if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
}

bool Reader::open(const std::wstring& path, std::wstring& error,bool strict) {
    if(file_!=INVALID_HANDLE_VALUE) CloseHandle(file_);
    directory_=0;
    items_.clear();
    file_=CreateFileW(extended(path).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                      strict?FILE_FLAG_OPEN_REPARSE_POINT:FILE_ATTRIBUTE_NORMAL,nullptr);
    if(strict && file_!=INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION st{};
        if(!GetFileInformationByHandle(file_,&st) || (st.dwFileAttributes&needRecall)) {
            error=lang::tr(L"Для ссылок и облачных файлов используйте Проводник"); return false;
        }
    }
    LARGE_INTEGER size{};
    if (file_ == INVALID_HANDLE_VALUE || !GetFileSizeEx(file_, &size)) {
        error = lang::tr(L"не удалось открыть архив.");
        return false;
    }
    const uint64_t fileSize = (uint64_t)size.QuadPart;
    // Конец оглавления — в последних 22 байтах + комментарий (до 64 КБ); перед ним у ZIP64 — указатель на свой конец
    const size_t tail = (size_t)std::min<uint64_t>(fileSize, 22 + 65535 + 20);
    std::vector<uint8_t> t(tail);
    if (!readAt(file_, fileSize - tail, t.data(), tail)) {
        error = lang::tr(L"не удалось прочитать архив.");
        return false;
    }
    size_t eocd = std::string::npos;
    for (size_t i = tail >= 22 ? tail - 22 : 0; i != std::string::npos && tail >= 22; --i) {
        if (le32(&t[i]) == 0x06054b50 && (!strict || i+22+le16(&t[i+20])==tail)) {
            eocd = i;
            break;
        }
        if (i == 0) break;
    }
    if (eocd == std::string::npos) {
        error = lang::tr(L"это не ZIP-архив.");
        return false;
    }
    if(strict && (le16(&t[eocd+4]) || le16(&t[eocd+6]) || le16(&t[eocd+8])!=le16(&t[eocd+10]))) {
        error=lang::tr(L"Многотомные архивы не поддерживаются");return false;
    }
    uint64_t count = le16(&t[eocd + 10]), cdSize = le32(&t[eocd + 12]), cdOffset = le32(&t[eocd + 16]);
    if (count == 0xFFFF || cdSize == 0xFFFFFFFF || cdOffset == 0xFFFFFFFF) {
        uint8_t z[56];
        if (eocd < 20 || le32(&t[eocd - 20]) != 0x07064b50 || !readAt(file_, le64(&t[eocd - 12]), z, sizeof(z)) || le32(z) != 0x06064b50) {
            error = lang::tr(L"архив повреждён.");
            return false;
        }
        if(strict && (le32(z+16) || le32(z+20) || le64(z+24)!=le64(z+32))) {
            error=lang::tr(L"Многотомные архивы не поддерживаются");return false;
        }
        count = le64(z + 32);
        cdSize = le64(z + 40);
        cdOffset = le64(z + 48);
    }
    if(strict && (count>50000 || cdSize>(16u<<20))) {
        error=lang::tr(L"Слишком много файлов в архиве");return false;
    }
    const uint64_t end=fileSize-tail+eocd;
    if (cdOffset>end || cdSize>end-cdOffset || cdSize > (256u << 20) || count>cdSize/46) {
        error = lang::tr(L"архив повреждён.");
        return false;
    }
    std::vector<uint8_t> cd((size_t)cdSize);
    if (!readAt(file_, cdOffset, cd.data(), cd.size())) {
        error = lang::tr(L"не удалось прочитать архив.");
        return false;
    }
    size_t p=0;
    for (; p + 46 <= cd.size() && items_.size() < count;) {
        const uint8_t* e = &cd[p];
        if (le32(e) != 0x02014b50) break;
        const uint16_t nameLen = le16(e + 28), extraLen = le16(e + 30), commentLen = le16(e + 32);
        if (p + 46 + nameLen + extraLen + commentLen > cd.size()) break;
        Item it;
        it.method = le16(e + 10);
        it.crc = le32(e + 16);
        it.packed = le32(e + 20);
        it.size = le32(e + 24);
        it.offset = le32(e + 42);
        it.encrypted = (le16(e + 8) & 0x41) != 0;
        it.utf8=(le16(e+8)&0x800)!=0;
        it.link=(le32(e+38)&FILE_ATTRIBUTE_REPARSE_POINT)!=0 || ((le32(e+38)>>16)&0170000)==0120000;
        if(strict && le16(e+34)!=0) break;
        it.name.assign((const char*)e + 46, nameLen);
        it.dir = !it.name.empty() && it.name.back() == '/';
        // ZIP64: настоящие размеры и место — в дополнительном поле 0x0001 (только те, что не уместились)
        for (size_t x = 46 + nameLen; x + 4 <= 46u + nameLen + extraLen;) {
            const uint16_t id = le16(e + x), len = le16(e + x + 2);
            if (x + 4 + len > 46u + nameLen + extraLen) break;
            if (id == 0x0001) {
                const uint8_t* v = e + x + 4;
                size_t left = len;
                auto take = [&](uint64_t& field) {
                    if (field == 0xFFFFFFFF && left >= 8) {
                        field = le64(v);
                        v += 8;
                        left -= 8;
                    }
                };
                take(it.size);
                take(it.packed);
                take(it.offset);
            }
            x += 4 + len;
        }
        items_.push_back(std::move(it));
        p += 46 + nameLen + extraLen + commentLen;
    }
    if(items_.size()!=count || (strict && cdSize!=p)) {
        items_.clear();error=lang::tr(L"архив повреждён.");return false;
    }
    directory_=cdOffset;
    return true;
}

namespace {
constexpr size_t streamChunk=128*1024;
struct CancelStream {};
struct StreamOut {
    const Reader::Write& write;
    const std::function<bool()>& cancel;
    std::vector<uint8_t> recent=std::vector<uint8_t>(streamChunk);
    size_t written=0;
    uint32_t crc=0;
    size_t size() const {return written;}
    uint8_t operator[](size_t i) const {return recent[i%streamChunk];}
    void send(const uint8_t* p,size_t n) {
        if(!n) return;
        if((cancel && cancel()) || !write(p,n)) throw CancelStream{};
        crc=crc32(crc,p,n);
    }
    void push_back(uint8_t b) {
        recent[written++%streamChunk]=b;
        if(written%streamChunk==0) send(recent.data(),streamChunk);
    }
};
}
bool Reader::stream(const Item& item,const Write& write,const std::function<bool()>& cancel) {
    if(!write || item.encrypted || item.link || item.dir || (item.method!=0 && item.method!=8) ||
       item.offset>directory_ || directory_-item.offset<30 || item.size>SIZE_MAX) return false;
    uint8_t header[30]{};
    if(!readAt(file_,item.offset,header,30) || le32(header)!=0x04034b50 || (le16(header+6)&0x41) ||
       le16(header+8)!=item.method || le16(header+26)!=item.name.size()) return false;
    const uint64_t start=item.offset+30;
    const uint64_t extra=item.name.size()+le16(header+28);
    if(extra>directory_-start || item.packed>directory_-start-extra) return false;
    std::string name(item.name.size(),'\0');
    if(!readAt(file_,start,reinterpret_cast<uint8_t*>(name.data()),name.size()) || name!=item.name) return false;
    if(!(le16(header+6)&8) && (le32(header+14)!=item.crc ||
       (le32(header+18)!=0xffffffff && le32(header+18)!=item.packed) ||
       (le32(header+22)!=0xffffffff && le32(header+22)!=item.size))) return false;
    try {
        std::vector<uint8_t> input(streamChunk);
        StreamOut out{write,cancel};
        uint64_t offset=start+extra,remaining=item.packed;
        BitIn bits{input.data(),0};
        bits.more=[&] {
            if(!remaining || (cancel && cancel())) return false;
            const size_t count=size_t(std::min<uint64_t>(remaining,streamChunk));
            if(!readAt(file_,offset,input.data(),count)) return false;
            bits.pos=0;bits.n=count;remaining-=count;offset+=count;
            return true;
        };
        if(item.method==8) {
            if(!inflateBlocks(bits,out,size_t(item.size)) || remaining || bits.n!=bits.pos) return false;
            out.send(out.recent.data(),out.size()%streamChunk);
        } else {
            if(item.packed!=item.size) return false;
            while(remaining) {
                if(!bits.more()) return false;
                out.send(input.data(),bits.n);
                out.written+=bits.n;
            }
        }
        return out.size()==item.size && out.crc==item.crc;
    } catch(const CancelStream&) {return false;}
}

bool Reader::read(const Item& item, std::vector<uint8_t>& out, size_t maxSize, std::wstring& error) {
    out.clear();
    uint8_t local[30];
    if (item.encrypted || (item.method != 0 && item.method != 8)) {
        error = lang::tr(L"в архиве непонятное сжатие.");
        return false;
    }
    if (item.size > maxSize || (item.packed>maxSize && item.packed-maxSize>1024) ||
        item.offset>directory_ || directory_-item.offset<30 || !readAt(file_, item.offset, local, sizeof(local)) || le32(local) != 0x04034b50) {
        error = lang::tr(L"архив повреждён.");
        return false;
    }
    std::vector<uint8_t> packed((size_t)item.packed);
    const uint64_t rest=directory_-item.offset-30,extra=uint64_t(le16(local+26))+le16(local+28);
    if (extra>rest || item.packed>rest-extra || !readAt(file_,item.offset+30+extra,packed.data(),packed.size())) {
        error = lang::tr(L"архив повреждён.");
        return false;
    }
    if (item.method == 0) out = std::move(packed);
    else {
        out.reserve((size_t)item.size);
        if (!inflate(packed.data(), packed.size(), out, (size_t)item.size)) {
            error = lang::tr(L"архив повреждён.");
            return false;
        }
    }
    if (out.size() != item.size || crc32(0, out.data(), out.size()) != item.crc) {
        error = lang::tr(L"архив повреждён.");
        return false;
    }
    return true;
}

} // namespace tahoe::zip
