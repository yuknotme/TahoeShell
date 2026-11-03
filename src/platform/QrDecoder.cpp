// Чтение QR-кодов со снимка экрана (ISO/IEC 18004, версии 1–40) — без сторонних библиотек.
//
// Путь картинки: яркость → адаптивный порог (блоки 8×8 и среднее по соседям 5×5, как HybridBinarizer у ZXing) →
// шаблоны поиска 1:1:3:1:1 по каждой строке, с проверкой по столбцу и снова по строке (тёмные и светлые сразу:
// цвет середины шаблона и есть «полярность» кода) → центры и размер модуля уточняются по краям полос в полутонах,
// с долями пикселя → тройки «угол + сосед по строке + сосед по столбцу» на равном расстоянии (коды на экране ровные,
// повороты только на 90°) → сетка модулей: аффинное преобразование по трём центрам, для v2+ ещё попытка с уточнением
// по выравнивающим шаблонам (наименьшие квадраты) → яркость в центрах модулей (билинейно: точка модуля бывает 1.5 px
// и со сглаживанием) и порог по двум кластерам → формат (BCH 15,5), версия (BCH 18,6), маска, блоки, Рид–Соломон →
// режимы данных → текст. Зеркальный код читается транспонированием матрицы.
#include "platform/QrDecoder.h"

#include <cstring>

namespace tahoe {
namespace {

// ---------------------------------------------------------------------------------------------------------------
// Таблицы стандарта

// Проверочных байт на блок и число блоков: [уровень L, M, Q, H][версия 1–40]
constexpr int8_t kEcPerBlock[4][41] = {
    {-1, 7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28,
     28, 28, 30, 30, 26, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
    {-1, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26,
     26, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28},
    {-1, 13, 22, 18, 26, 18, 24, 18, 22, 20, 24, 28, 26, 24, 20, 30, 24, 28, 28, 26, 30,
     28, 30, 30, 30, 30, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
    {-1, 17, 28, 22, 16, 22, 28, 26, 26, 24, 28, 24, 28, 22, 24, 24, 30, 28, 28, 26, 28,
     30, 24, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
};
constexpr int8_t kNumBlocks[4][41] = {
    {-1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4, 4, 4, 4, 4, 6, 6, 6, 6, 7, 8,
     8, 9, 9, 10, 12, 12, 12, 13, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 24, 25},
    {-1, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5, 5, 8, 9, 9, 10, 10, 11, 13, 14, 16,
     17, 17, 18, 20, 21, 23, 25, 26, 28, 29, 31, 33, 35, 37, 38, 40, 43, 45, 47, 49},
    {-1, 1, 1, 2, 2, 4, 4, 6, 6, 8, 8, 8, 10, 12, 16, 12, 17, 16, 18, 21, 20,
     23, 23, 25, 27, 29, 34, 34, 35, 38, 40, 43, 45, 48, 51, 53, 56, 59, 62, 65, 68},
    {-1, 1, 1, 2, 4, 4, 4, 5, 6, 8, 8, 11, 11, 16, 16, 18, 16, 19, 21, 25, 25,
     25, 34, 30, 32, 35, 37, 40, 42, 45, 48, 51, 54, 57, 60, 63, 66, 70, 74, 77, 81},
};
// Два бита уровня в информации о формате → индекс в таблицах (00 M, 01 L, 10 H, 11 Q)
constexpr int kLevelFromBits[4] = {1, 0, 3, 2};

// Модулей под данные и проверку (без шаблонов, формата и версии)
int rawDataModules(int ver) {
    int result = (16 * ver + 128) * ver + 64;
    if (ver >= 2) {
        int numAlign = ver / 7 + 2;
        result -= (25 * numAlign - 10) * numAlign - 55;
        if (ver >= 7) result -= 36;
    }
    return result;
}

// Центры выравнивающих шаблонов по одной оси (строки и столбцы одинаковы)
int alignmentPositions(int ver, int* out) {
    if (ver < 2) return 0;
    int numAlign = ver / 7 + 2;
    int size = 17 + 4 * ver;
    int step = (ver * 8 + numAlign * 3 + 5) / (numAlign * 4 - 4) * 2;
    out[0] = 6;
    for (int i = numAlign - 1, pos = size - 7; i >= 1; --i, pos -= step) out[i] = pos;
    return numAlign;
}

int popcount32(uint32_t v) {
    int n = 0;
    while (v) { v &= v - 1; ++n; }
    return n;
}

// Коды информации о формате (с маской 0x5412) для всех 32 значений «уровень + маска»
struct BchTables {
    uint32_t format[32];
    uint32_t version[41];  // 7–40
    BchTables() {
        for (uint32_t d = 0; d < 32; ++d) {
            uint32_t rem = d;
            for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
            format[d] = ((d << 10) | (rem & 0x3FF)) ^ 0x5412;
        }
        for (uint32_t v = 0; v <= 40; ++v) {
            uint32_t rem = v;
            for (int i = 0; i < 12; ++i) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
            version[v] = (v << 12) | (rem & 0xFFF);
        }
    }
};
const BchTables& bch() {
    static const BchTables t;
    return t;
}

// Две копии формата → 5 бит (уровень, маска) или -1: ближайший код, не дальше 3 ошибок
int decodeFormat(uint32_t a, uint32_t b) {
    int best = -1, bestDist = 4;
    for (int d = 0; d < 32; ++d) {
        int da = popcount32(a ^ bch().format[d]);
        int db = popcount32(b ^ bch().format[d]);
        int dist = std::min(da, db);
        if (dist < bestDist) { bestDist = dist; best = d; }
    }
    return best;
}

// 18 бит информации о версии → версия 7–40 или -1; dist — сколько ошибок исправлено
int decodeVersionBits(uint32_t bits, int& dist) {
    int best = -1;
    dist = 4;
    for (int v = 7; v <= 40; ++v) {
        int d = popcount32(bits ^ bch().version[v]);
        if (d < dist) { dist = d; best = v; }
    }
    return best;
}

// ---------------------------------------------------------------------------------------------------------------
// Рид–Соломон над GF(256), многочлен 0x11D, корни генератора α^0…α^(ec-1)

struct Gf256 {
    uint8_t exp[512];
    uint8_t log[256];
    Gf256() {
        int x = 1;
        for (int i = 0; i < 255; ++i) {
            exp[i] = uint8_t(x);
            log[x] = uint8_t(i);
            x <<= 1;
            if (x & 0x100) x ^= 0x11D;
        }
        for (int i = 255; i < 512; ++i) exp[i] = exp[i - 255];
        log[0] = 0;
    }
    uint8_t mul(uint8_t a, uint8_t b) const { return (a && b) ? exp[log[a] + log[b]] : 0; }
    uint8_t div(uint8_t a, uint8_t b) const { return a ? exp[log[a] + 255 - log[b]] : 0; }  // b != 0
    uint8_t pow(int e) const {
        e %= 255;
        if (e < 0) e += 255;
        return exp[e];
    }
};
const Gf256& gf() {
    static const Gf256 g;
    return g;
}

// Синдромы блока; true — все нули (ошибок нет)
bool syndromes(const uint8_t* data, int n, int ecLen, uint8_t* synd) {
    const Gf256& g = gf();
    bool clean = true;
    for (int i = 0; i < ecLen; ++i) {
        uint8_t a = g.exp[i], s = 0;
        for (int k = 0; k < n; ++k) s = uint8_t(g.mul(s, a) ^ data[k]);
        synd[i] = s;
        clean &= s == 0;
    }
    return clean;
}

// Исправить блок на месте (n байт: данные, потом ecLen проверочных). false — ошибок больше, чем можно исправить.
// Берлекэмп–Месси → многочлен локаторов, поиск Ченя → позиции, Форни → величины
bool rsCorrect(uint8_t* data, int n, int ecLen) {
    if (n <= 0 || n > 255 || ecLen <= 0 || ecLen >= n || ecLen > 64) return false;
    const Gf256& g = gf();
    uint8_t synd[64];
    if (syndromes(data, n, ecLen, synd)) return true;

    uint8_t C[66] = {1}, B[66] = {1}, T[66];
    int L = 0, m = 1;
    uint8_t b = 1;
    for (int r = 0; r < ecLen; ++r) {
        uint8_t d = synd[r];
        for (int i = 1; i <= L; ++i) d ^= g.mul(C[i], synd[r - i]);
        if (d == 0) { ++m; continue; }
        uint8_t coef = g.div(d, b);
        if (2 * L <= r) {
            std::memcpy(T, C, sizeof C);
            for (int i = 0; i + m < 66; ++i) C[i + m] ^= g.mul(coef, B[i]);
            L = r + 1 - L;
            std::memcpy(B, T, sizeof T);
            b = d;
            m = 1;
        } else {
            for (int i = 0; i + m < 66; ++i) C[i + m] ^= g.mul(coef, B[i]);
            ++m;
        }
    }
    if (L == 0 || 2 * L > ecLen) return false;

    // Корни: Λ(α^-p) = 0, p — степень позиции (байт n-1-p)
    int roots[64];
    int found = 0;
    for (int p = 0; p < n && found <= L; ++p) {
        uint8_t xinv = g.pow(-p), v = 0;
        for (int i = L; i >= 0; --i) v = uint8_t(g.mul(v, xinv) ^ C[i]);
        if (v == 0) roots[found++] = p;
    }
    if (found != L) return false;

    // Ω = S·Λ mod x^ecLen
    uint8_t omega[64];
    for (int i = 0; i < ecLen; ++i) {
        uint8_t s = 0;
        for (int j = 0; j <= std::min(i, L); ++j) s ^= g.mul(synd[i - j], C[j]);
        omega[i] = s;
    }
    for (int k = 0; k < found; ++k) {
        int p = roots[k];
        uint8_t x = g.pow(p), xinv = g.pow(-p);
        uint8_t num = 0;
        for (int i = ecLen - 1; i >= 0; --i) num = uint8_t(g.mul(num, xinv) ^ omega[i]);
        // Λ'(x) — только нечётные степени
        uint8_t den = 0, xp = 1;
        uint8_t xinv2 = g.mul(xinv, xinv);
        for (int i = 1; i <= L; i += 2) {
            den ^= g.mul(C[i], xp);
            xp = g.mul(xp, xinv2);
        }
        if (den == 0) return false;
        data[n - 1 - p] ^= g.mul(x, g.div(num, den));
    }
    return syndromes(data, n, ecLen, synd);
}

// ---------------------------------------------------------------------------------------------------------------
// Поток бит → текст

struct BitReader {
    const uint8_t* data;
    size_t size;
    size_t pos = 0;  // в битах
    size_t available() const { return size * 8 - pos; }
    int read(int n) {  // n ≤ 24; -1 — не хватает бит
        if (n <= 0 || available() < size_t(n)) return -1;
        int v = 0;
        for (int i = 0; i < n; ++i, ++pos) v = (v << 1) | ((data[pos >> 3] >> (7 - (pos & 7))) & 1);
        return v;
    }
};

bool appendCodePage(std::wstring& out, UINT cp, std::string_view bytes, DWORD flags) {
    if (bytes.empty()) return true;
    if (bytes.size() > 0x7FFFFFF) return false;
    int n = MultiByteToWideChar(cp, flags, bytes.data(), int(bytes.size()), nullptr, 0);
    if (n <= 0) return false;
    size_t old = out.size();
    out.resize(old + size_t(n));
    MultiByteToWideChar(cp, flags, bytes.data(), int(bytes.size()), out.data() + old, n);
    return true;
}

void appendLatin1(std::wstring& out, std::string_view bytes) {
    for (char c : bytes) out += wchar_t(uint8_t(c));
}

// Байты в кодировке по ECI (-1 — без ECI: UTF-8, если это корректный UTF-8, иначе ISO-8859-1)
void appendBytes(std::wstring& out, std::string_view bytes, int eci) {
    if (bytes.empty()) return;
    UINT cp = 0;
    switch (eci) {
    case -1:
        if (!appendCodePage(out, CP_UTF8, bytes, MB_ERR_INVALID_CHARS)) appendLatin1(out, bytes);
        return;
    case 1: case 3: case 27: case 170:
        appendLatin1(out, bytes);
        return;
    case 25:  // UTF-16BE
        for (size_t i = 0; i + 1 < bytes.size(); i += 2) out += wchar_t((uint8_t(bytes[i]) << 8) | uint8_t(bytes[i + 1]));
        return;
    case 26: cp = CP_UTF8; break;
    case 0: case 2: cp = 437; break;
    case 13: cp = 874; break;
    case 15: cp = 28603; break;
    case 17: cp = 28605; break;
    case 20: cp = 932; break;
    case 21: cp = 1250; break;
    case 22: cp = 1251; break;
    case 23: cp = 1252; break;
    case 24: cp = 1256; break;
    case 28: cp = 950; break;
    case 29: cp = 936; break;
    case 30: cp = 949; break;
    default:
        if (eci >= 4 && eci <= 11) cp = UINT(28588 + eci);  // ISO-8859-2…9
        break;
    }
    if (!cp || !appendCodePage(out, cp, bytes, 0)) appendLatin1(out, bytes);
}

bool parseData(const uint8_t* d, size_t size, int version, std::wstring& out) {
    static const char kAlnum[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
    const int vi = version <= 9 ? 0 : (version <= 26 ? 1 : 2);
    static const int kNumBits[3] = {10, 12, 14}, kAlnumBits[3] = {9, 11, 13}, kByteBits[3] = {8, 16, 16},
                     kKanjiBits[3] = {8, 10, 12};
    BitReader br{d, size};
    int eci = -1;
    bool fnc1 = false;
    std::string pending;  // байты текущего участка (цифры и буквы — ASCII, они годятся в любой кодировке)
    auto flush = [&] {
        appendBytes(out, pending, eci);
        pending.clear();
    };
    while (br.available() >= 4) {
        int mode = br.read(4);
        if (mode == 0) break;  // конец данных
        switch (mode) {
        case 0x7: {  // ECI
            flush();
            int f = br.read(8);
            if (f < 0) return false;
            int val;
            if ((f & 0x80) == 0) val = f;
            else if ((f & 0xC0) == 0x80) {
                int s = br.read(8);
                if (s < 0) return false;
                val = ((f & 0x3F) << 8) | s;
            } else if ((f & 0xE0) == 0xC0) {
                int s = br.read(16);
                if (s < 0) return false;
                val = ((f & 0x1F) << 16) | s;
            } else return false;
            eci = val;
            break;
        }
        case 0x3:  // structured append: номер, сколько всего, чётность — текст этого символа просто читаем дальше
            if (br.read(16) < 0) return false;
            break;
        case 0x5: fnc1 = true; break;  // FNC1 (GS1)
        case 0x9:
            if (br.read(8) < 0) return false;
            fnc1 = true;
            break;
        case 0x1: {  // цифры
            int n = br.read(kNumBits[vi]);
            if (n < 0) return false;
            while (n >= 3) {
                int v = br.read(10);
                if (v < 0 || v > 999) return false;
                pending += char('0' + v / 100);
                pending += char('0' + v / 10 % 10);
                pending += char('0' + v % 10);
                n -= 3;
            }
            if (n == 2) {
                int v = br.read(7);
                if (v < 0 || v > 99) return false;
                pending += char('0' + v / 10);
                pending += char('0' + v % 10);
            } else if (n == 1) {
                int v = br.read(4);
                if (v < 0 || v > 9) return false;
                pending += char('0' + v);
            }
            break;
        }
        case 0x2: {  // буквы и цифры
            int n = br.read(kAlnumBits[vi]);
            if (n < 0) return false;
            size_t from = pending.size();
            while (n >= 2) {
                int v = br.read(11);
                if (v < 0 || v >= 45 * 45) return false;
                pending += kAlnum[v / 45];
                pending += kAlnum[v % 45];
                n -= 2;
            }
            if (n == 1) {
                int v = br.read(6);
                if (v < 0 || v >= 45) return false;
                pending += kAlnum[v];
            }
            if (fnc1) {  // в GS1 «%» — разделитель полей (GS), «%%» — сам знак
                std::string seg = pending.substr(from), res;
                for (size_t i = 0; i < seg.size(); ++i) {
                    if (seg[i] == '%') {
                        if (i + 1 < seg.size() && seg[i + 1] == '%') { res += '%'; ++i; }
                        else res += '\x1D';
                    } else res += seg[i];
                }
                pending.resize(from);
                pending += res;
            }
            break;
        }
        case 0x4: {  // байты
            int n = br.read(kByteBits[vi]);
            if (n < 0 || br.available() < size_t(n) * 8) return false;
            for (int i = 0; i < n; ++i) pending += char(br.read(8));
            break;
        }
        case 0x8: {  // кандзи (Shift JIS по 13 бит)
            int n = br.read(kKanjiBits[vi]);
            if (n < 0 || br.available() < size_t(n) * 13) return false;
            flush();
            std::string sj;
            for (int i = 0; i < n; ++i) {
                int v = br.read(13);
                int a = ((v / 0xC0) << 8) | (v % 0xC0);
                a += a < 0x1F00 ? 0x8140 : 0xC140;
                sj += char(a >> 8);
                sj += char(a & 0xFF);
            }
            if (!appendCodePage(out, 932, sj, 0)) appendLatin1(out, sj);
            break;
        }
        case 0xD: {  // ханьцзы (GB2312)
            int subset = br.read(4);
            int n = br.read(kKanjiBits[vi]);
            if (subset < 0 || n < 0 || br.available() < size_t(n) * 13) return false;
            flush();
            std::string gb;
            for (int i = 0; i < n; ++i) {
                int v = br.read(13);
                int a = ((v / 0x60) << 8) | (v % 0x60);
                a += a < 0xA00 ? 0xA1A1 : 0xA6A1;
                gb += char(a >> 8);
                gb += char(a & 0xFF);
            }
            if (!appendCodePage(out, 936, gb, 0)) appendLatin1(out, gb);
            break;
        }
        default:
            return false;
        }
    }
    flush();
    if (!out.empty() && out[0] == 0xFEFF) out.erase(0, 1);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Матрица модулей → текст

bool maskBit(int mask, int x, int y) {  // y — строка, x — столбец
    switch (mask) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (y / 2 + x / 3) % 2 == 0;
    case 5: return (x * y) % 2 + (x * y) % 3 == 0;
    case 6: return ((x * y) % 2 + (x * y) % 3) % 2 == 0;
    default: return ((x + y) % 2 + (x * y) % 3) % 2 == 0;
    }
}

// Служебные модули версии (шаблоны поиска с разделителями, формат, синхронизация, выравнивание, версия)
void functionModules(int ver, std::vector<uint8_t>& fn) {
    const int dim = 17 + 4 * ver;
    fn.assign(size_t(dim) * dim, 0);
    auto mark = [&](int x0, int y0, int w, int h) {
        for (int y = std::max(0, y0); y < std::min(dim, y0 + h); ++y)
            for (int x = std::max(0, x0); x < std::min(dim, x0 + w); ++x) fn[size_t(y) * dim + x] = 1;
    };
    mark(0, 0, 9, 9);
    mark(dim - 8, 0, 8, 9);
    mark(0, dim - 8, 9, 8);
    mark(0, 6, dim, 1);
    mark(6, 0, 1, dim);
    int pos[8];
    int n = alignmentPositions(ver, pos);
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j) {
            if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) continue;
            mark(pos[i] - 2, pos[j] - 2, 5, 5);
        }
    if (ver >= 7) {
        mark(dim - 11, 0, 3, 6);
        mark(0, dim - 11, 6, 3);
    }
}

// bits — dim×dim, 1 — тёмный модуль
bool decodeMatrix(const uint8_t* bits, int dim, std::wstring& text) {
    const int ver = (dim - 17) / 4;
    if (ver < 1 || ver > 40 || dim != 17 + 4 * ver) return false;
    auto at = [&](int x, int y) -> uint32_t { return bits[size_t(y) * dim + x] ? 1u : 0u; };

    uint32_t f1 = 0, f2 = 0;
    for (int x = 0; x <= 5; ++x) f1 = (f1 << 1) | at(x, 8);
    f1 = (f1 << 1) | at(7, 8);
    f1 = (f1 << 1) | at(8, 8);
    f1 = (f1 << 1) | at(8, 7);
    for (int y = 5; y >= 0; --y) f1 = (f1 << 1) | at(8, y);
    for (int y = dim - 1; y >= dim - 7; --y) f2 = (f2 << 1) | at(8, y);
    for (int x = dim - 8; x < dim; ++x) f2 = (f2 << 1) | at(x, 8);
    int fmt = decodeFormat(f1, f2);
    if (fmt < 0) return false;
    const int level = kLevelFromBits[fmt >> 3], mask = fmt & 7;

    std::vector<uint8_t> fn;
    functionModules(ver, fn);
    const int total = rawDataModules(ver) / 8;
    std::vector<uint8_t> cw(size_t(total), 0);
    int bitIdx = 0;
    for (int right = dim - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        const bool upward = ((right + 1) & 2) == 0;
        for (int vert = 0; vert < dim; ++vert) {
            const int y = upward ? dim - 1 - vert : vert;
            for (int j = 0; j < 2; ++j) {
                const int x = right - j;
                if (fn[size_t(y) * dim + x]) continue;
                if (bitIdx < total * 8) {
                    if ((at(x, y) != 0) != maskBit(mask, x, y)) cw[size_t(bitIdx >> 3)] |= uint8_t(0x80 >> (bitIdx & 7));
                }
                ++bitIdx;
            }
        }
    }

    // Блоки: сначала короткие, у длинных на байт данных больше; байты перемежаются по очереди блоков
    const int numBlocks = kNumBlocks[level][ver], ecLen = kEcPerBlock[level][ver];
    const int shortBlocks = numBlocks - total % numBlocks;
    const int shortLen = total / numBlocks;  // данные + проверка
    const int shortData = shortLen - ecLen;
    if (shortData <= 0) return false;
    std::vector<std::vector<uint8_t>> blocks{size_t(numBlocks)};
    for (int b = 0; b < numBlocks; ++b) blocks[size_t(b)].assign(size_t(shortLen + (b >= shortBlocks ? 1 : 0)), 0);
    int k = 0;
    for (int i = 0; i <= shortData; ++i)
        for (int b = 0; b < numBlocks; ++b)
            if (i < shortData || b >= shortBlocks) blocks[size_t(b)][size_t(i)] = cw[size_t(k++)];
    for (int i = 0; i < ecLen; ++i)
        for (int b = 0; b < numBlocks; ++b) {
            const int dataLen = shortData + (b >= shortBlocks ? 1 : 0);
            blocks[size_t(b)][size_t(dataLen + i)] = cw[size_t(k++)];
        }

    std::vector<uint8_t> data;
    data.reserve(size_t(total));
    for (int b = 0; b < numBlocks; ++b) {
        auto& blk = blocks[size_t(b)];
        if (!rsCorrect(blk.data(), int(blk.size()), ecLen)) return false;
        data.insert(data.end(), blk.begin(), blk.end() - ecLen);
    }
    std::wstring s;
    if (!parseData(data.data(), data.size(), ver, s)) return false;
    text = std::move(s);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Картинка

struct Gray {
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    int at(int x, int y) const { return px[size_t(y) * size_t(w) + size_t(x)]; }
    // Билинейно; центр пикселя i — i + 0.5
    float sample(float x, float y) const {
        float fx = std::clamp(x - 0.5f, 0.0f, float(w - 1));
        float fy = std::clamp(y - 0.5f, 0.0f, float(h - 1));
        int x0 = int(fx), y0 = int(fy);
        int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
        float tx = fx - float(x0), ty = fy - float(y0);
        const uint8_t* r0 = px.data() + size_t(y0) * size_t(w);
        const uint8_t* r1 = px.data() + size_t(y1) * size_t(w);
        float a = float(r0[x0]) + (float(r0[x1]) - float(r0[x0])) * tx;
        float b = float(r1[x0]) + (float(r1[x1]) - float(r1[x0])) * tx;
        return a + (b - a) * ty;
    }
};

// Адаптивный порог по блокам 8×8. Опора блока с перепадом — середина min…max: среднее тянется к фону у текста рядом с кодом,
// и тогда полутоновые края модулей (сглаживание) уходят не в ту сторону. bin: 1 — темнее порога
void binarize(const Gray& g, std::vector<uint8_t>& bin) {
    const int w = g.w, h = g.h;
    const int bw = (w + 7) >> 3, bh = (h + 7) >> 3;
    std::vector<int> bp(size_t(bw) * bh);
    for (int by = 0; by < bh; ++by) {
        const int y0 = std::min(by * 8, h - 8);
        for (int bx = 0; bx < bw; ++bx) {
            const int x0 = std::min(bx * 8, w - 8);
            int mn = 255, mx = 0;
            for (int y = 0; y < 8; ++y) {
                const uint8_t* row = g.px.data() + size_t(y0 + y) * size_t(w) + size_t(x0);
                for (int x = 0; x < 8; ++x) {
                    int v = row[x];
                    mn = std::min(mn, v);
                    mx = std::max(mx, v);
                }
            }
            // ровный блок (нет перепада) порога не задаёт: его возьмёт у соседей
            bp[size_t(by) * bw + bx] = (mx - mn > 24) ? (mn + mx) / 2 : -1;
        }
    }
    // Порог блока — среднее по блокам с перепадом в окне 5×5; где таких нет — от ближайших (обход в ширину).
    // Так одинаково ведут себя тёмное на светлом и светлое на тёмном, а середина крупного модуля не «проваливается»
    std::vector<int> thr(size_t(bw) * bh, -1);
    std::vector<int> queue;
    for (int by = 0; by < bh; ++by) {
        const int top = std::clamp(by - 2, 0, std::max(0, bh - 5));
        for (int bx = 0; bx < bw; ++bx) {
            const int left = std::clamp(bx - 2, 0, std::max(0, bw - 5));
            int sum = 0, cnt = 0;
            for (int yy = top; yy < std::min(bh, top + 5); ++yy)
                for (int xx = left; xx < std::min(bw, left + 5); ++xx) {
                    const int v = bp[size_t(yy) * bw + xx];
                    if (v >= 0) { sum += v; ++cnt; }
                }
            if (cnt) {
                thr[size_t(by) * bw + bx] = sum / cnt;
                queue.push_back(by * bw + bx);
            }
        }
    }
    bin.assign(size_t(w) * size_t(h), 0);
    if (queue.empty()) return;  // ровная картинка — кодов нет
    for (size_t qi = 0; qi < queue.size(); ++qi) {
        const int b = queue[qi], by = b / bw, bx = b % bw;
        const int n[4] = {bx > 0 ? b - 1 : -1, bx + 1 < bw ? b + 1 : -1, by > 0 ? b - bw : -1, by + 1 < bh ? b + bw : -1};
        for (int k : n)
            if (k >= 0 && thr[size_t(k)] < 0) {
                thr[size_t(k)] = thr[size_t(b)];
                queue.push_back(k);
            }
    }
    for (int by = 0; by < bh; ++by) {
        const int y0 = std::min(by * 8, h - 8);
        for (int bx = 0; bx < bw; ++bx) {
            const int x0 = std::min(bx * 8, w - 8);
            const int t = thr[size_t(by) * bw + bx];
            for (int y = 0; y < 8; ++y) {
                const uint8_t* row = g.px.data() + size_t(y0 + y) * size_t(w) + size_t(x0);
                uint8_t* out = bin.data() + size_t(y0 + y) * size_t(w) + size_t(x0);
                for (int x = 0; x < 8; ++x) out[x] = row[x] < t ? 1 : 0;
            }
        }
    }
}

// Пять полос 1:1:3:1:1. Порог на сглаженных краях сдвигает каждый край на долю пикселя в одну сторону: тёмные полосы
// толще, светлые тоньше на одну и ту же величину (у модуля 1.5–3 px это до половины модуля). Поэтому сравниваются суммы
// соседних полос (тёмная + светлая) — в них сдвиг сокращается: 2, 4, 4, 2 модуля
bool finderRatio(const int c[5]) {
    // середина заметно шире любой полосы (иначе это шахматка, ровные штрихи или шум) — самая дешёвая проверка, первой
    const int side = std::max(std::max(c[0], c[1]), std::max(c[3], c[4]));
    if (2 * c[2] < 3 * side) return false;
    const int total = c[0] + c[1] + c[2] + c[3] + c[4];
    if (total < 7) return false;
    const float s1 = float(c[0] + c[1]), s2 = float(c[1] + c[2]), s3 = float(c[2] + c[3]), s4 = float(c[3] + c[4]);
    const float m = (s1 + s2 + s3 + s4) / 12.0f;
    const float tol2 = m * 0.5f + 0.75f, tol4 = m * 0.6f + 1.0f;
    if (std::fabs(s1 - 2 * m) >= tol2 || std::fabs(s4 - 2 * m) >= tol2 || std::fabs(s2 - 4 * m) >= tol4 ||
        std::fabs(s3 - 4 * m) >= tol4)
        return false;
    // сам сдвиг (середина = 3m + сдвиг) — не больше, чем бывает от сглаживания
    if (std::fabs(float(c[2]) - 3 * m) > m * 0.7f + 1.5f) return false;
    // одноимённые полосы по обе стороны — похожей ширины
    if (std::abs(c[0] - c[4]) > int(m * 0.8f) + 2 || std::abs(c[1] - c[3]) > int(m * 0.8f) + 2) return false;
    return true;
}

// Пять полос вдоль строки (horizontal) или столбца через пиксель (x, y): середина цвета color.
// center — середина центральной полосы (непрерывная координата вдоль оси)
bool crossCheck(const std::vector<uint8_t>& bin, int w, int h, int x, int y, bool horizontal, uint8_t color, int maxCount,
                int c[5], float& center) {
    const int len = horizontal ? w : h;
    const int a0 = horizontal ? x : y;
    auto get = [&](int a) { return horizontal ? bin[size_t(y) * size_t(w) + size_t(a)] : bin[size_t(a) * size_t(w) + size_t(x)]; };
    c[0] = c[1] = c[2] = c[3] = c[4] = 0;
    const int maxCenter = maxCount * 2 + 2;
    int a = a0;
    while (a >= 0 && get(a) == color && c[2] <= maxCenter) { ++c[2]; --a; }
    if (a < 0 || c[2] > maxCenter) return false;
    while (a >= 0 && get(a) != color && c[1] <= maxCount) { ++c[1]; --a; }
    if (a < 0 || c[1] > maxCount) return false;
    while (a >= 0 && get(a) == color && c[0] <= maxCount) { ++c[0]; --a; }
    if (c[0] > maxCount) return false;
    a = a0 + 1;
    while (a < len && get(a) == color && c[2] <= maxCenter) { ++c[2]; ++a; }
    if (a >= len || c[2] > maxCenter) return false;
    while (a < len && get(a) != color && c[3] <= maxCount) { ++c[3]; ++a; }
    if (a >= len || c[3] > maxCount) return false;
    while (a < len && get(a) == color && c[4] <= maxCount) { ++c[4]; ++a; }
    if (c[4] > maxCount) return false;
    center = float(a - c[4] - c[3]) - float(c[2]) * 0.5f;
    return finderRatio(c);
}

struct Finder {
    float x = 0, y = 0;     // центр (точки картинки, непрерывные)
    float module = 0;       // размер модуля
    float threshold = 128;  // порог яркости вокруг шаблона
    int hits = 0;
    int lastRow = 0;
    bool inverted = false;  // светлый шаблон на тёмном
    bool used = false;
};

// Края полос вдоль строки (horizontal) или столбца fixed, от середины наружу, с долями пикселя: по три с каждой
// стороны. Центр — среднее пар краёв, модуль — (W1 + 2·W2 + W3)/20: так перекос «тёмное толще светлого» сокращается
bool edgeProfile(const Gray& g, bool horizontal, int fixed, float center, float module, float T, bool inv, float& outCenter,
                 float& outModule) {
    const int len = horizontal ? g.w : g.h;
    if (fixed < 0 || fixed >= (horizontal ? g.h : g.w)) return false;
    auto val = [&](int a) { return horizontal ? g.at(a, fixed) : g.at(fixed, a); };
    auto dark = [&](int a) {
        const float v = float(val(a));
        return inv ? v > T : v < T;
    };
    int a0 = int(std::floor(center));
    if (a0 < 0 || a0 >= len) return false;
    if (!dark(a0)) {
        if (a0 + 1 < len && dark(a0 + 1)) ++a0;
        else if (a0 > 0 && dark(a0 - 1)) --a0;
        else return false;
    }
    const int limit = int(module * 5.0f) + 4;
    float L[3], R[3];
    // влево
    int a = a0;
    bool state = true;
    for (int e = 0; e < 3; ++e) {
        int steps = 0;
        while (a - 1 >= 0 && dark(a - 1) == state && steps < limit) { --a; ++steps; }
        if (steps >= limit) return false;
        if (a - 1 < 0) {
            if (e < 2) return false;
            L[e] = 0;
            break;
        }
        // край между пикселями a-1 и a
        const float v1 = float(val(a - 1)), v2 = float(val(a));
        L[e] = float(a) - 0.5f + (v1 != v2 ? std::clamp((T - v1) / (v2 - v1), 0.0f, 1.0f) : 0.5f);
        --a;
        state = !state;
    }
    a = a0;
    state = true;
    for (int e = 0; e < 3; ++e) {
        int steps = 0;
        while (a + 1 < len && dark(a + 1) == state && steps < limit) { ++a; ++steps; }
        if (steps >= limit) return false;
        if (a + 1 >= len) {
            if (e < 2) return false;
            R[e] = float(len);
            break;
        }
        const float v1 = float(val(a)), v2 = float(val(a + 1));
        R[e] = float(a) + 0.5f + (v1 != v2 ? std::clamp((T - v1) / (v2 - v1), 0.0f, 1.0f) : 0.5f);
        ++a;
        state = !state;
    }
    const float w1 = R[0] - L[0], w2 = R[1] - L[1], w3 = R[2] - L[2];
    const float m = (w1 + 2.0f * w2 + w3) / 20.0f;
    if (m <= 0.4f || m < module * 0.6f || m > module * 1.6f) return false;
    // перекос «тёмное толще светлого» одинаков у всех краёв: W1 = 3m + b, W2 = 5m − b, W3 = 7m + b
    const float tol = m * 0.35f + 0.7f;
    if (std::fabs(w1 - 3 * m) > tol || std::fabs(w2 - 5 * m) > tol || std::fabs(w3 - 7 * m) > tol) return false;
    // и каждое кольцо по отдельности — около модуля
    const float rings[4] = {L[0] - L[1], L[1] - L[2], R[1] - R[0], R[2] - R[1]};
    for (float r : rings)
        if (r < m * 0.45f - 0.5f || r > m * 1.6f + 0.6f) return false;
    // середины трёх пар не должны расходиться
    const float c1 = (L[0] + R[0]) * 0.5f, c2 = (L[1] + R[1]) * 0.5f, c3 = (L[2] + R[2]) * 0.5f;
    if (std::fabs(c1 - c2) > m * 0.6f + 0.6f || std::fabs(c1 - c3) > m * 0.6f + 0.6f) return false;
    outCenter = (c1 + c2 + c3) / 3.0f;
    outModule = m;
    return true;
}

// Уточнить центр и модуль шаблона поиска по полутонам. false — это не шаблон
bool refineFinder(const Gray& g, Finder& f) {
    const float m = f.module;
    // порог — середина между тёмным и светлым по крестовине через центр
    int mn = 255, mx = 0;
    const int span = int(m * 3.6f) + 1;
    const int cx = int(f.x), cy = int(f.y);
    if (cx < 0 || cy < 0 || cx >= g.w || cy >= g.h) return false;
    for (int d = -span; d <= span; ++d) {
        if (cx + d >= 0 && cx + d < g.w) { int v = g.at(cx + d, cy); mn = std::min(mn, v); mx = std::max(mx, v); }
        if (cy + d >= 0 && cy + d < g.h) { int v = g.at(cx, cy + d); mn = std::min(mn, v); mx = std::max(mx, v); }
    }
    if (mx - mn < 28) return false;
    const float T = float(mn + mx) * 0.5f;

    auto measure = [&](bool horizontal, float along, float across, float& outC, float& outM) {
        // несколько линий в пределах середины 3×3 (у мелкого модуля — одна)
        float sumC = 0, sumM = 0;
        int n = 0;
        const int offs = m >= 2.5f ? 1 : 0;
        const float step = m * 0.6f;
        for (int k = -offs; k <= offs; ++k) {
            const int line = int(std::floor(across + float(k) * step));
            float c, mm;
            if (edgeProfile(g, horizontal, line, along, m, T, f.inverted, c, mm)) { sumC += c; sumM += mm; ++n; }
        }
        if (!n) return false;
        outC = sumC / float(n);
        outM = sumM / float(n);
        return true;
    };
    float x, y, mxs, mys;
    if (!measure(true, f.x, f.y, x, mxs)) return false;
    if (!measure(false, f.y, x, y, mys)) return false;
    if (!measure(true, x, y, x, mxs)) return false;
    if (mxs > mys * 1.35f || mys > mxs * 1.35f) return false;
    f.x = x;
    f.y = y;
    f.module = (mxs + mys) * 0.5f;
    f.threshold = T;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Сетка модулей

struct Affine {  // точка картинки = O + u·A + v·B; (u, v) — модули, центр модуля k — k + 0.5
    float ox = 0, oy = 0, ax = 0, ay = 0, bx = 0, by = 0;
    void map(float u, float v, float& x, float& y) const {
        x = ox + u * ax + v * bx;
        y = oy + u * ay + v * by;
    }
};

Affine affineFromFinders(const Finder& tl, const Finder& tr, const Finder& bl, int dim) {
    const float s = 1.0f / float(dim - 7);
    Affine a;
    a.ax = (tr.x - tl.x) * s;
    a.ay = (tr.y - tl.y) * s;
    a.bx = (bl.x - tl.x) * s;
    a.by = (bl.y - tl.y) * s;
    a.ox = tl.x - 3.5f * (a.ax + a.bx);
    a.oy = tl.y - 3.5f * (a.ay + a.by);
    return a;
}

struct Corr {
    float u, v, x, y;
};

// Наименьшие квадраты: x = ox + u·ax + v·bx (и так же y)
bool fitAffine(const std::vector<Corr>& pts, Affine& out) {
    double s[3][3] = {}, rx[3] = {}, ry[3] = {};
    for (const Corr& p : pts) {
        const double r[3] = {1.0, double(p.u), double(p.v)};
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) s[i][j] += r[i] * r[j];
            rx[i] += r[i] * p.x;
            ry[i] += r[i] * p.y;
        }
    }
    auto det3 = [](const double m[3][3]) {
        return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
               m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    };
    const double d = det3(s);
    if (std::fabs(d) < 1e-9) return false;
    auto solve = [&](const double* rhs, double* res) {
        for (int c = 0; c < 3; ++c) {
            double m[3][3];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) m[i][j] = (j == c) ? rhs[i] : s[i][j];
            res[c] = det3(m) / d;
        }
    };
    double px[3], py[3];
    solve(rx, px);
    solve(ry, py);
    out.ox = float(px[0]);
    out.ax = float(px[1]);
    out.bx = float(px[2]);
    out.oy = float(py[0]);
    out.ay = float(py[1]);
    out.by = float(py[2]);
    return true;
}

// Найти выравнивающий шаблон около (u0, v0): сдвиг в модулях, при котором узор 5×5 (тёмная рамка, светлое кольцо,
// тёмная середина) лучше всего совпадает с картинкой
bool locateAlignment(const Gray& g, const Affine& a, float u0, float v0, bool inv, float T, float& du, float& dv) {
    constexpr int kSub = 15;  // 3 отсчёта на модуль
    constexpr int kOff = 9;   // сдвиги −0.5…0.5 модуля шагом 1/8
    float w[kSub * kSub], su[kSub];
    for (int k = 0; k < kSub; ++k) su[k] = -2.5f + (float(k) + 0.5f) / 3.0f;
    for (int j = 0; j < kSub; ++j)
        for (int i = 0; i < kSub; ++i) {
            const int ring = std::max(std::abs(i / 3 - 2), std::abs(j / 3 - 2));
            w[j * kSub + i] = ring == 1 ? -1.0f : 1.0f;
        }
    float scores[kOff][kOff], absBest = 0, best = -1e30f;
    int bi = 0, bj = 0;
    for (int oj = 0; oj < kOff; ++oj)
        for (int oi = 0; oi < kOff; ++oi) {
            const float ou = (float(oi) - 4.0f) / 8.0f, ov = (float(oj) - 4.0f) / 8.0f;
            float sc = 0, ab = 0;
            for (int j = 0; j < kSub; ++j)
                for (int i = 0; i < kSub; ++i) {
                    float x, y;
                    a.map(u0 + su[i] + ou, v0 + su[j] + ov, x, y);
                    const float gv = g.sample(x, y);
                    const float d = inv ? gv - T : T - gv;
                    sc += w[j * kSub + i] * d;
                    ab += std::fabs(d);
                }
            scores[oj][oi] = sc;
            if (sc > best) { best = sc; bi = oi; bj = oj; absBest = ab; }
        }
    if (best <= 0 || best < 0.45f * absBest) return false;
    auto parabola = [](float l, float c, float r) {
        const float den = l - 2 * c + r;
        return den < 0 ? std::clamp(0.5f * (l - r) / den, -0.5f, 0.5f) : 0.0f;
    };
    float fi = float(bi), fj = float(bj);
    if (bi > 0 && bi < kOff - 1) fi += parabola(scores[bj][bi - 1], best, scores[bj][bi + 1]);
    if (bj > 0 && bj < kOff - 1) fj += parabola(scores[bj - 1][bi], best, scores[bj + 1][bi]);
    du = (fi - 4.0f) / 8.0f;
    dv = (fj - 4.0f) / 8.0f;
    return true;
}

// Сетка по выравнивающим шаблонам: от угла с шаблоном поиска к дальним, после каждого найденного — пересчёт
bool refineByAlignment(const Gray& g, const Affine& a0, int ver, bool inv, float T, const Finder& tl, const Finder& tr,
                       const Finder& bl, Affine& out) {
    const int dim = 17 + 4 * ver;
    int pos[8];
    const int n = alignmentPositions(ver, pos);
    std::vector<Corr> pts = {{3.5f, 3.5f, tl.x, tl.y},
                             {float(dim) - 3.5f, 3.5f, tr.x, tr.y},
                             {3.5f, float(dim) - 3.5f, bl.x, bl.y}};
    std::vector<std::pair<float, float>> centers;
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j) {
            if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) continue;
            centers.push_back({float(pos[i]) + 0.5f, float(pos[j]) + 0.5f});
        }
    std::sort(centers.begin(), centers.end(),
              [](const auto& p, const auto& q) { return p.first + p.second < q.first + q.second; });
    Affine cur = a0;
    int found = 0;
    for (const auto& c : centers) {
        float du, dv;
        if (!locateAlignment(g, cur, c.first, c.second, inv, T, du, dv)) continue;
        float x, y;
        cur.map(c.first + du, c.second + dv, x, y);
        pts.push_back({c.first, c.second, x, y});
        ++found;
        Affine fit;
        if (fitAffine(pts, fit)) cur = fit;
    }
    if (!found) return false;
    out = cur;
    return true;
}

// Яркость в центрах модулей → биты (1 — тёмный модуль кода) по порогу двух кластеров
bool sampleGrid(const Gray& g, const Affine& a, int dim, bool inv, float sharpen, std::vector<uint8_t>& bits) {
    std::vector<float> vals(size_t(dim) * dim);
    float lo = 255, hi = 0;
    for (int v = 0; v < dim; ++v)
        for (int u = 0; u < dim; ++u) {
            float x, y;
            a.map(float(u) + 0.5f, float(v) + 0.5f, x, y);
            if (x < -1 || y < -1 || x > float(g.w) + 1 || y > float(g.h) + 1) return false;
            const float s = g.sample(x, y);
            vals[size_t(v) * dim + u] = s;
            lo = std::min(lo, s);
            hi = std::max(hi, s);
        }
    if (hi - lo < 24) return false;
    if (sharpen > 0) {
        std::vector<float> sh(vals.size());
        lo = 1e30f;
        hi = -1e30f;
        for (int v = 0; v < dim; ++v)
            for (int u = 0; u < dim; ++u) {
                auto at = [&](int uu, int vv) { return vals[size_t(std::clamp(vv, 0, dim - 1)) * dim + size_t(std::clamp(uu, 0, dim - 1))]; };
                const float c = at(u, v);
                const float mean = (at(u - 1, v) + at(u + 1, v) + at(u, v - 1) + at(u, v + 1)) * 0.25f;
                const float s = c + sharpen * (c - mean);
                sh[size_t(v) * dim + u] = s;
                lo = std::min(lo, s);
                hi = std::max(hi, s);
            }
        vals.swap(sh);
    }
    float t = (lo + hi) * 0.5f;
    for (int it = 0; it < 8; ++it) {
        double s0 = 0, s1 = 0;
        int n0 = 0, n1 = 0;
        for (float s : vals) {
            if (s < t) { s0 += s; ++n0; } else { s1 += s; ++n1; }
        }
        if (!n0 || !n1) break;
        const float nt = float((s0 / n0 + s1 / n1) * 0.5);
        if (std::fabs(nt - t) < 0.25f) { t = nt; break; }
        t = nt;
    }
    bits.resize(vals.size());
    for (size_t i = 0; i < vals.size(); ++i) bits[i] = (inv ? vals[i] > t : vals[i] < t) ? 1 : 0;
    return true;
}

// Похоже ли на код: линии синхронизации (строка и столбец 6 между шаблонами) чередуются почти без ошибок
bool timingPlausible(const std::vector<uint8_t>& bits, int dim) {
    int bad = 0;
    for (int i = 8; i < dim - 8; ++i) {
        const uint8_t want = (i % 2 == 0) ? 1 : 0;
        bad += bits[size_t(6) * dim + i] != want;
        bad += bits[size_t(i) * dim + 6] != want;
    }
    return bad <= (dim - 16) / 4 + 1;
}

// 0 — не похоже на код, 1 — похоже, но не прочиталось, 2 — прочитано
int tryGrid(const Gray& g, const Affine& a, int dim, bool inv, float sharpen, QrCode& out) {
    std::vector<uint8_t> bits;
    if (!sampleGrid(g, a, dim, inv, sharpen, bits)) return 0;
    if (!timingPlausible(bits, dim)) return 0;
    std::wstring text;
    bool ok = decodeMatrix(bits.data(), dim, text);
    if (!ok) {  // зеркальный код: та же матрица, транспонированная
        std::vector<uint8_t> t(bits.size());
        for (int y = 0; y < dim; ++y)
            for (int x = 0; x < dim; ++x) t[size_t(x) * dim + y] = bits[size_t(y) * dim + x];
        ok = decodeMatrix(t.data(), dim, text);
    }
    if (!ok) return 1;
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    for (int k = 0; k < 4; ++k) {
        float x, y;
        a.map(float((k & 1) * dim), float((k >> 1) * dim), x, y);
        x0 = std::min(x0, x); y0 = std::min(y0, y);
        x1 = std::max(x1, x); y1 = std::max(y1, y);
    }
    out.text = std::move(text);
    out.box.left = LONG(std::clamp(std::floor(x0), 0.0f, float(g.w)));
    out.box.top = LONG(std::clamp(std::floor(y0), 0.0f, float(g.h)));
    out.box.right = LONG(std::clamp(std::ceil(x1), 0.0f, float(g.w)));
    out.box.bottom = LONG(std::clamp(std::ceil(y1), 0.0f, float(g.h)));
    return 2;
}

// Информация о версии (v7+) у правого верхнего и левого нижнего шаблонов: по их центрам и модулю, без знания размера
int readVersion(const Gray& g, const Finder& tl, const Finder& tr, const Finder& bl, float m, bool inv) {
    const float lx = std::hypot(tr.x - tl.x, tr.y - tl.y), ly = std::hypot(bl.x - tl.x, bl.y - tl.y);
    if (lx <= 0 || ly <= 0) return -1;
    const float uxx = (tr.x - tl.x) / lx * m, uxy = (tr.y - tl.y) / lx * m;
    const float uyx = (bl.x - tl.x) / ly * m, uyy = (bl.y - tl.y) / ly * m;
    int best = -1, bestDist = 4;
    for (int copy = 0; copy < 2; ++copy) {
        const Finder& f = copy ? bl : tr;
        uint32_t bitsV = 0;
        for (int k = 0; k < 18; ++k) {
            const float cu = copy ? float(k / 3 - 3) : float(k % 3 - 7);
            const float cv = copy ? float(k % 3 - 7) : float(k / 3 - 3);
            const float x = f.x + uxx * cu + uyx * cv, y = f.y + uxy * cu + uyy * cv;
            const float s = g.sample(x, y);
            const bool darkBit = inv ? s > f.threshold : s < f.threshold;
            if (darkBit) bitsV |= 1u << k;
        }
        int dist;
        const int v = decodeVersionBits(bitsV, dist);
        if (v > 0 && dist < bestDist) { bestDist = dist; best = v; }
    }
    return best;
}

bool decodeTriple(const Gray& g, const Finder& tl, const Finder& tr, const Finder& bl, QrCode& out) {
    const bool inv = tl.inverted;
    const float m = (tl.module + tr.module + bl.module) / 3.0f;
    const float dA = std::hypot(tr.x - tl.x, tr.y - tl.y), dB = std::hypot(bl.x - tl.x, bl.y - tl.y);
    const float dimEst = (dA + dB) * 0.5f / m + 7.0f;
    const int v0 = std::clamp(int(std::lround((dimEst - 17.0f) / 4.0f)), 1, 40);
    int versions[5], nv = 0;
    auto add = [&](int v) {
        if (v < 1 || v > 40) return;
        for (int i = 0; i < nv; ++i)
            if (versions[i] == v) return;
        versions[nv++] = v;
    };
    if (v0 >= 6) {
        const int vi = readVersion(g, tl, tr, bl, m, inv);
        if (vi > 0 && std::abs(vi - v0) <= std::max(3, v0 / 6)) add(vi);
    }
    add(v0);
    add(v0 + 1);
    add(v0 - 1);
    const float T = (tl.threshold + tr.threshold + bl.threshold) / 3.0f;
    for (int i = 0; i < nv; ++i) {
        const int dim = 17 + 4 * versions[i];
        const Affine a = affineFromFinders(tl, tr, bl, dim);
        int st = tryGrid(g, a, dim, inv, 0, out);
        if (st == 2) return true;
        // размытые мелкие модули: соседи подмешаны в каждый — вычесть часть их среднего
        const int sts = tryGrid(g, a, dim, inv, 0.6f, out);
        if (sts == 2) return true;
        st = std::max(st, sts);
        // сетка похожа на код, но дальние модули, видимо, съехали — уточнить по выравнивающим шаблонам
        Affine r;
        if (st == 1 && versions[i] >= 2 && refineByAlignment(g, a, versions[i], inv, T, tl, tr, bl, r) &&
            (tryGrid(g, r, dim, inv, 0, out) == 2 || tryGrid(g, r, dim, inv, 0.6f, out) == 2))
            return true;
    }
    return false;
}

std::vector<QrCode> findImpl(const uint8_t* bgra, int w, int h, size_t stride) {
    std::vector<QrCode> results;
    Gray g;
    g.w = w;
    g.h = h;
    g.px.resize(size_t(w) * size_t(h));
    for (int y = 0; y < h; ++y) {
        const uint8_t* s = bgra + size_t(y) * stride;
        uint8_t* d = g.px.data() + size_t(y) * size_t(w);
        for (int x = 0; x < w; ++x, s += 4) d[x] = uint8_t((s[0] * 29 + s[1] * 150 + s[2] * 77) >> 8);
    }
    std::vector<uint8_t> bin;
    binarize(g, bin);

    // Строки → попадания в шаблоны поиска → скопления (один шаблон попадается в нескольких строках)
    std::vector<Finder> found;
    std::vector<int> active;
    struct Run {
        int start, len;
    };
    std::vector<Run> runs;
    runs.reserve(size_t(w));
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = bin.data() + size_t(y) * size_t(w);
        runs.clear();
        int start = 0;
        for (int x = 1; x <= w; ++x)
            if (x == w || row[x] != row[start]) {
                runs.push_back({start, x - start});
                start = x;
            }
        // давно не пополнявшиеся скопления больше не ищем
        active.erase(std::remove_if(active.begin(), active.end(),
                                    [&](int i) {
                                        const Finder& f = found[size_t(i)];  // x, y, module — пока суммы по попаданиям
                                        return y - f.lastRow > int(f.module / float(f.hits) * 3.0f) + 3;
                                    }),
                     active.end());
        for (size_t k = 0; k + 4 < runs.size(); ++k) {
            const int c[5] = {runs[k].len, runs[k + 1].len, runs[k + 2].len, runs[k + 3].len, runs[k + 4].len};
            if (!finderRatio(c)) continue;
            const uint8_t color = row[runs[k + 2].start];
            const int total = c[0] + c[1] + c[2] + c[3] + c[4];
            const float cx0 = float(runs[k + 2].start) + float(c[2]) * 0.5f;
            int vc[5], hc[5];
            float cy, cx;
            if (!crossCheck(bin, w, h, int(cx0), y, false, color, c[2] + 2, vc, cy)) continue;
            const int vtotal = vc[0] + vc[1] + vc[2] + vc[3] + vc[4];
            if (5 * std::abs(vtotal - total) >= 2 * total) continue;
            if (!crossCheck(bin, w, h, int(cx0), int(cy), true, color, vc[2] + 2, hc, cx)) continue;
            const int htotal = hc[0] + hc[1] + hc[2] + hc[3] + hc[4];
            if (5 * std::abs(htotal - total) >= 2 * total) continue;
            const float mod = float(htotal + vtotal) / 14.0f;
            const bool inv = color == 0;
            bool merged = false;
            for (int i : active) {
                Finder& f = found[size_t(i)];
                if (f.inverted != inv) continue;
                const float fm = f.module / float(f.hits), fx = f.x / float(f.hits), fy = f.y / float(f.hits);
                const float lim = std::max(fm, mod) * 1.5f + 1.0f;
                if (std::fabs(fx - cx) > lim || std::fabs(fy - cy) > lim) continue;
                if (mod > fm * 1.6f || fm > mod * 1.6f) continue;
                f.x += cx;
                f.y += cy;
                f.module += mod;
                ++f.hits;
                f.lastRow = y;
                merged = true;
                break;
            }
            if (!merged) {
                Finder f;
                f.x = cx;
                f.y = cy;
                f.module = mod;
                f.hits = 1;
                f.lastRow = y;
                f.inverted = inv;
                found.push_back(f);
                active.push_back(int(found.size() - 1));
            }
        }
    }

    // Средние, уточнение по полутонам, повторы — прочь
    std::vector<Finder> cand;
    for (Finder f : found) {
        if (f.hits < 2) continue;
        f.x /= float(f.hits);
        f.y /= float(f.hits);
        f.module /= float(f.hits);
        if (!refineFinder(g, f)) continue;
        bool dup = false;
        for (Finder& o : cand) {
            if (o.inverted == f.inverted && std::hypot(o.x - f.x, o.y - f.y) < std::max(o.module, f.module) * 2.0f) {
                if (f.hits > o.hits) o = f;
                dup = true;
                break;
            }
        }
        if (!dup) cand.push_back(f);
    }
    if (cand.size() < 2) return results;
    if (cand.size() > 300) {
        std::sort(cand.begin(), cand.end(), [](const Finder& a, const Finder& b) { return a.hits > b.hits; });
        cand.resize(300);
    }

    // Третий шаблон не нашёлся по строкам (сильное размытие мелкого модуля, порог перекосило, угол задет)? По двум
    // найденным его место известно — проверить там по полутонам
    {
        const size_t n0 = cand.size();
        auto occupied = [&](float x, float y, float lim) {
            for (const Finder& f : cand)
                if (std::fabs(f.x - x) < lim && std::fabs(f.y - y) < lim) return true;
            return false;
        };
        for (size_t i = 0; i < n0; ++i)
            for (size_t j = i + 1; j < n0; ++j) {
                const Finder a = cand[i], b = cand[j];
                if (a.inverted != b.inverted || a.module > b.module * 1.3f || b.module > a.module * 1.3f) continue;
                const float m = (a.module + b.module) * 0.5f;
                const float adx = std::fabs(b.x - a.x), ady = std::fabs(b.y - a.y);
                float px[4], py[4];
                int np = 0;
                if (ady <= m * 0.8f + 0.04f * adx && adx >= m * 10.0f && adx <= m * 180.0f) {  // соседи по строке
                    const float d = adx;
                    const float pts[4][2] = {{a.x, a.y + d}, {a.x, a.y - d}, {b.x, b.y + d}, {b.x, b.y - d}};
                    for (auto& p : pts) { px[np] = p[0]; py[np] = p[1]; ++np; }
                } else if (adx <= m * 0.8f + 0.04f * ady && ady >= m * 10.0f && ady <= m * 180.0f) {  // по столбцу
                    const float d = ady;
                    const float pts[4][2] = {{a.x + d, a.y}, {a.x - d, a.y}, {b.x + d, b.y}, {b.x - d, b.y}};
                    for (auto& p : pts) { px[np] = p[0]; py[np] = p[1]; ++np; }
                } else if (std::fabs(adx - ady) <= 0.06f * std::max(adx, ady) + m * 1.5f && adx >= m * 10.0f &&
                           adx <= m * 180.0f) {  // по диагонали
                    px[0] = a.x; py[0] = b.y;
                    px[1] = b.x; py[1] = a.y;
                    np = 2;
                }
                for (int k = 0; k < np; ++k) {
                    if (px[k] < m * 3 || py[k] < m * 3 || px[k] > float(w) - m * 3 || py[k] > float(h) - m * 3) continue;
                    if (occupied(px[k], py[k], m * 2.0f)) continue;
                    Finder f;
                    f.x = px[k];
                    f.y = py[k];
                    f.module = m;
                    f.hits = 1;
                    f.inverted = a.inverted;
                    if (!refineFinder(g, f)) continue;
                    if (std::fabs(f.x - px[k]) > m * 1.5f || std::fabs(f.y - py[k]) > m * 1.5f) continue;
                    if (f.module > m * 1.3f || m > f.module * 1.3f) continue;
                    cand.push_back(f);
                }
            }
    }
    if (cand.size() < 3) return results;

    // Тройки: угол, сосед по строке и сосед по столбцу на равном расстоянии (10…180 модулей)
    struct Triple {
        int tl, tr, bl;
        float score;
    };
    std::vector<Triple> triples;
    std::vector<int> hor, ver;
    for (int i = 0; i < int(cand.size()); ++i) {
        const Finder& c = cand[size_t(i)];
        hor.clear();
        ver.clear();
        for (int j = 0; j < int(cand.size()); ++j) {
            if (j == i) continue;
            const Finder& o = cand[size_t(j)];
            if (o.inverted != c.inverted) continue;
            if (o.module > c.module * 1.4f || c.module > o.module * 1.4f) continue;
            const float m = (o.module + c.module) * 0.5f;
            const float dx = o.x - c.x, dy = o.y - c.y;
            const float adx = std::fabs(dx), ady = std::fabs(dy);
            if (ady <= m * 0.8f + 0.04f * adx && adx >= m * 10.0f && adx <= m * 180.0f) hor.push_back(j);
            else if (adx <= m * 0.8f + 0.04f * ady && ady >= m * 10.0f && ady <= m * 180.0f) ver.push_back(j);
        }
        for (int a : hor)
            for (int b : ver) {
                const Finder& fa = cand[size_t(a)];
                const Finder& fb = cand[size_t(b)];
                if (fa.module > fb.module * 1.4f || fb.module > fa.module * 1.4f) continue;
                const float m = (c.module + fa.module + fb.module) / 3.0f;
                const float da = std::hypot(fa.x - c.x, fa.y - c.y), db = std::hypot(fb.x - c.x, fb.y - c.y);
                if (std::fabs(da - db) > 0.06f * std::max(da, db) + m * 1.5f) continue;
                const float cross = (fa.x - c.x) * (fb.y - c.y) - (fa.y - c.y) * (fb.x - c.x);
                Triple t{i, a, b, std::fabs(da - db) / m};
                if (cross < 0) std::swap(t.tr, t.bl);
                triples.push_back(t);
            }
    }
    std::sort(triples.begin(), triples.end(), [](const Triple& a, const Triple& b) { return a.score < b.score; });

    int attempts = 0;
    for (const Triple& t : triples) {
        Finder& tl = cand[size_t(t.tl)];
        Finder& tr = cand[size_t(t.tr)];
        Finder& bl = cand[size_t(t.bl)];
        if (tl.used || tr.used || bl.used) continue;
        if (++attempts > 200) break;
        QrCode code;
        if (!decodeTriple(g, tl, tr, bl, code)) continue;
        tl.used = tr.used = bl.used = true;
        for (Finder& f : cand)  // шаблоны внутри прочитанного кода — его же
            if (f.x >= float(code.box.left) && f.x <= float(code.box.right) && f.y >= float(code.box.top) &&
                f.y <= float(code.box.bottom))
                f.used = true;
        bool dup = false;
        for (const QrCode& r : results) {
            const LONG ix = std::min(r.box.right, code.box.right) - std::max(r.box.left, code.box.left);
            const LONG iy = std::min(r.box.bottom, code.box.bottom) - std::max(r.box.top, code.box.top);
            if (ix > 0 && iy > 0 && r.text == code.text) dup = true;
        }
        if (!dup && !code.text.empty()) results.push_back(std::move(code));
    }
    // в порядке чтения: по строкам сверху вниз (строка — коды, чьи середины в пределах половины высоты первого),
    // в строке — слева направо
    auto midY = [](const QrCode& c) { return (c.box.top + c.box.bottom) / 2; };
    std::sort(results.begin(), results.end(), [&](const QrCode& a, const QrCode& b) { return midY(a) < midY(b); });
    for (size_t i = 0; i < results.size();) {
        size_t j = i + 1;
        const LONG lim = midY(results[i]) + (results[i].box.bottom - results[i].box.top) / 2;
        while (j < results.size() && midY(results[j]) <= lim) ++j;
        std::sort(results.begin() + std::ptrdiff_t(i), results.begin() + std::ptrdiff_t(j),
                  [](const QrCode& a, const QrCode& b) { return a.box.left < b.box.left; });
        i = j;
    }
    return results;
}

} // namespace

std::vector<QrCode> findQrCodes(const uint8_t* bgra, UINT width, UINT height, UINT stride) {
    if (!bgra || width < 21 || height < 21 || width > 32768 || height > 32768 || stride < width * 4) return {};
    try {
        return findImpl(bgra, int(width), int(height), size_t(stride));
    } catch (...) {
        return {};
    }
}

} // namespace tahoe
