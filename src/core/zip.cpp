#include "zip.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <fstream>
#include <stdexcept>

namespace fsrv {

// ================================================================================================
// CRC32
// ================================================================================================

static const uint32_t* crcTable() {
    static const std::vector<uint32_t> table = [] {
        std::vector<uint32_t> t(256);
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    return table.data();
}

uint32_t crc32Update(uint32_t crc, const void* data, size_t n) {
    const uint32_t* t = crcTable();
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint32_t c = ~crc;
    for (size_t i = 0; i < n; i++) c = t[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

// ================================================================================================
// MD5
// ================================================================================================

static inline uint32_t rotl32(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }

Md5::Md5() : a_(0x67452301u), b_(0xefcdab89u), c_(0x98badcfeu), d_(0x10325476u) { std::memset(buf_, 0, sizeof(buf_)); }

void Md5::block(const uint8_t* p) {
    static const std::vector<uint32_t> K = [] {
        std::vector<uint32_t> k(64);
        for (int i = 0; i < 64; i++) k[i] = static_cast<uint32_t>(std::fabs(std::sin(i + 1.0)) * 4294967296.0);
        return k;
    }();
    static const int S[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9,  14, 20, 5, 9,
                              14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                              4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    uint32_t M[16];
    for (int i = 0; i < 16; i++) {
        M[i] = static_cast<uint32_t>(p[i * 4]) | (static_cast<uint32_t>(p[i * 4 + 1]) << 8) |
               (static_cast<uint32_t>(p[i * 4 + 2]) << 16) | (static_cast<uint32_t>(p[i * 4 + 3]) << 24);
    }
    uint32_t A = a_, B = b_, C = c_, D = d_;
    for (int i = 0; i < 64; i++) {
        uint32_t F;
        int g;
        if (i < 16) { F = (B & C) | (~B & D); g = i; }
        else if (i < 32) { F = (D & B) | (~D & C); g = (5 * i + 1) % 16; }
        else if (i < 48) { F = B ^ C ^ D; g = (3 * i + 5) % 16; }
        else { F = C ^ (B | ~D); g = (7 * i) % 16; }
        F = F + A + K[i] + M[g];
        A = D;
        D = C;
        C = B;
        B = B + rotl32(F, S[i]);
    }
    a_ += A;
    b_ += B;
    c_ += C;
    d_ += D;
}

void Md5::update(const void* data, size_t n) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    bytes_ += n;
    while (n > 0) {
        if (fill_ == 0 && n >= 64) {
            block(p);
            p += 64;
            n -= 64;
            continue;
        }
        size_t k = std::min(n, 64 - fill_);
        std::memcpy(buf_ + fill_, p, k);
        fill_ += k;
        p += k;
        n -= k;
        if (fill_ == 64) {
            block(buf_);
            fill_ = 0;
        }
    }
}

std::string Md5::finishHex() {
    uint64_t bits = bytes_ * 8;
    uint8_t pad = 0x80;
    update(&pad, 1);
    uint8_t zero = 0;
    while (fill_ != 56) update(&zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; i++) len[i] = static_cast<uint8_t>(bits >> (8 * i));
    update(len, 8);
    static const char* hex = "0123456789abcdef";
    std::string out;
    uint32_t parts[4] = {a_, b_, c_, d_};
    for (uint32_t v : parts) {
        for (int i = 0; i < 4; i++) {
            uint8_t b = static_cast<uint8_t>(v >> (8 * i));
            out.push_back(hex[b >> 4]);
            out.push_back(hex[b & 15]);
        }
    }
    return out;
}

// ================================================================================================
// ZIP writer (stored entries, streaming, ZIP64 aware)
// ================================================================================================

namespace {

constexpr uint64_t kZip64SizeThreshold = 0xFFFFF000ull;

void put16(std::string& s, uint32_t v) {
    s.push_back(static_cast<char>(v & 0xFF));
    s.push_back(static_cast<char>((v >> 8) & 0xFF));
}
void put32(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; i++) s.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
}
void put64(std::string& s, uint64_t v) {
    for (int i = 0; i < 8; i++) s.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
}

void toDos(int64_t mtimeMs, uint16_t& dosDate, uint16_t& dosTime) {
    std::time_t t = static_cast<std::time_t>(mtimeMs / 1000);
    std::tm tmv{};
#ifdef _WIN32
    if (localtime_s(&tmv, &t) != 0) { dosDate = 0x21; dosTime = 0; return; }
#else
    if (!localtime_r(&t, &tmv)) { dosDate = 0x21; dosTime = 0; return; }
#endif
    int year = tmv.tm_year + 1900;
    if (year < 1980) {
        dosDate = 0x21;  // 1980-01-01
        dosTime = 0;
        return;
    }
    if (year > 2107) year = 2107;
    dosDate = static_cast<uint16_t>(((year - 1980) << 9) | ((tmv.tm_mon + 1) << 5) | tmv.tm_mday);
    dosTime = static_cast<uint16_t>((tmv.tm_hour << 11) | (tmv.tm_min << 5) | (tmv.tm_sec / 2));
}

}  // namespace

ZipStreamWriter::ZipStreamWriter(ZipSink sink) : sink_(std::move(sink)) {}

bool ZipStreamWriter::raw(const char* d, size_t n) {
    if (failed_) return false;
    if (n == 0) return true;
    if (!sink_(d, n)) {
        failed_ = true;
        return false;
    }
    offset_ += n;
    return true;
}

bool ZipStreamWriter::addDirectory(const std::string& nameIn, int64_t mtimeMs) {
    if (failed_) return false;
    Entry e;
    e.name = nameIn;
    if (e.name.empty() || e.name.back() != '/') e.name.push_back('/');
    e.isDir = true;
    e.offset = offset_;
    toDos(mtimeMs, e.dosDate, e.dosTime);

    std::string h;
    put32(h, 0x04034b50);
    put16(h, 20);
    put16(h, 0x0800);  // UTF-8 names
    put16(h, 0);       // stored
    put16(h, e.dosTime);
    put16(h, e.dosDate);
    put32(h, 0);
    put32(h, 0);
    put32(h, 0);
    put16(h, static_cast<uint32_t>(e.name.size()));
    put16(h, 0);
    h += e.name;
    if (!raw(h)) return false;
    entries_.push_back(std::move(e));
    return true;
}

bool ZipStreamWriter::addFile(const std::string& name, const fs::path& file, uint64_t size, int64_t mtimeMs) {
    if (failed_) return false;
    std::ifstream in(file, std::ios::binary);
    if (!in) return true;  // locked / unreadable: leave it out rather than failing the whole archive

    Entry e;
    e.name = name;
    e.zip64 = size >= kZip64SizeThreshold;
    e.offset = offset_;
    toDos(mtimeMs, e.dosDate, e.dosTime);

    std::string h;
    put32(h, 0x04034b50);
    put16(h, e.zip64 ? 45 : 20);
    put16(h, 0x0808);  // data descriptor + UTF-8 names
    put16(h, 0);
    put16(h, e.dosTime);
    put16(h, e.dosDate);
    put32(h, 0);
    put32(h, e.zip64 ? 0xFFFFFFFFu : 0);
    put32(h, e.zip64 ? 0xFFFFFFFFu : 0);
    put16(h, static_cast<uint32_t>(e.name.size()));
    put16(h, e.zip64 ? 20 : 0);
    h += e.name;
    if (e.zip64) {
        put16(h, 1);
        put16(h, 16);
        put64(h, 0);
        put64(h, 0);
    }
    if (!raw(h)) return false;

    std::vector<char> buf(256 * 1024);
    uint32_t crc = 0;
    uint64_t total = 0;
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        std::streamsize got = in.gcount();
        if (got <= 0) break;
        crc = crc32Update(crc, buf.data(), static_cast<size_t>(got));
        total += static_cast<uint64_t>(got);
        if (!raw(buf.data(), static_cast<size_t>(got))) return false;
    }

    std::string d;
    put32(d, 0x08074b50);
    put32(d, crc);
    if (e.zip64) {
        put64(d, total);
        put64(d, total);
    } else {
        put32(d, static_cast<uint32_t>(total));
        put32(d, static_cast<uint32_t>(total));
    }
    if (!raw(d)) return false;

    e.crc = crc;
    e.size = total;
    entries_.push_back(std::move(e));
    return true;
}

bool ZipStreamWriter::finish() {
    if (failed_) return false;
    const uint64_t cdStart = offset_;
    std::string cd;
    for (const Entry& e : entries_) {
        const bool bigSizes = e.zip64;
        const bool bigOffset = e.offset >= 0xFFFFFFFFull;
        std::string extra;
        if (bigSizes || bigOffset) {
            std::string data;
            if (bigSizes) {
                put64(data, e.size);
                put64(data, e.size);
            }
            if (bigOffset) put64(data, e.offset);
            put16(extra, 1);
            put16(extra, static_cast<uint32_t>(data.size()));
            extra += data;
        }
        put32(cd, 0x02014b50);
        put16(cd, 45);
        put16(cd, (bigSizes || bigOffset) ? 45 : 20);
        put16(cd, e.isDir ? 0x0800 : 0x0808);
        put16(cd, 0);
        put16(cd, e.dosTime);
        put16(cd, e.dosDate);
        put32(cd, e.crc);
        put32(cd, bigSizes ? 0xFFFFFFFFu : static_cast<uint32_t>(e.size));
        put32(cd, bigSizes ? 0xFFFFFFFFu : static_cast<uint32_t>(e.size));
        put16(cd, static_cast<uint32_t>(e.name.size()));
        put16(cd, static_cast<uint32_t>(extra.size()));
        put16(cd, 0);  // comment
        put16(cd, 0);  // disk
        put16(cd, 0);  // internal attrs
        put32(cd, e.isDir ? 0x10u : 0x20u);
        put32(cd, bigOffset ? 0xFFFFFFFFu : static_cast<uint32_t>(e.offset));
        cd += e.name;
        cd += extra;
    }
    if (!raw(cd)) return false;

    const uint64_t count = entries_.size();
    const uint64_t cdSize = cd.size();
    std::string end;
    const bool needZip64 = count >= 0xFFFF || cdStart >= 0xFFFFFFFFull || cdSize >= 0xFFFFFFFFull;
    if (needZip64) {
        const uint64_t z64Offset = offset_;
        put32(end, 0x06064b50);
        put64(end, 44);
        put16(end, 45);
        put16(end, 45);
        put32(end, 0);
        put32(end, 0);
        put64(end, count);
        put64(end, count);
        put64(end, cdSize);
        put64(end, cdStart);
        put32(end, 0x07064b50);
        put32(end, 0);
        put64(end, z64Offset);
        put32(end, 1);
    }
    put32(end, 0x06054b50);
    put16(end, 0);
    put16(end, 0);
    put16(end, count >= 0xFFFF ? 0xFFFF : static_cast<uint32_t>(count));
    put16(end, count >= 0xFFFF ? 0xFFFF : static_cast<uint32_t>(count));
    put32(end, cdSize >= 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(cdSize));
    put32(end, cdStart >= 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(cdStart));
    put16(end, 0);
    return raw(end);
}

// ================================================================================================
// Inflate (RFC 1951), streaming, based on the structure of zlib's "puff" reference decoder
// ================================================================================================

namespace {

struct InflateError : std::runtime_error {
    explicit InflateError(const char* m) : std::runtime_error(m) {}
};

struct Huffman {
    int16_t count[16];
    int16_t symbol[288];
};

int constructHuffman(Huffman& h, const int16_t* length, int n) {
    for (int len = 0; len <= 15; len++) h.count[len] = 0;
    for (int s = 0; s < n; s++) h.count[length[s]]++;
    if (h.count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len <= 15; len++) {
        left <<= 1;
        left -= h.count[len];
        if (left < 0) return left;
    }
    int16_t offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = static_cast<int16_t>(offs[len] + h.count[len]);
    for (int s = 0; s < n; s++) {
        if (length[s] != 0) h.symbol[offs[length[s]]++] = static_cast<int16_t>(s);
    }
    return left;
}

class Inflater {
public:
    using ReadFn = std::function<size_t(uint8_t*, size_t)>;
    using WriteFn = std::function<bool(const uint8_t*, size_t)>;

    Inflater(ReadFn in, WriteFn out) : in_(std::move(in)), out_(std::move(out)), ibuf_(64 * 1024), win_(32768) {}

    /// Returns an empty string on success, otherwise a message.
    std::string run() {
        try {
            int last;
            do {
                last = static_cast<int>(bits(1));
                int type = static_cast<int>(bits(2));
                if (type == 0) stored();
                else if (type == 1) fixedBlock();
                else if (type == 2) dynamicBlock();
                else throw InflateError("invalid block type");
            } while (!last);
            size_t rest = static_cast<size_t>(total_ & 32767);
            if (rest > 0 && !out_(win_.data(), rest)) throw InflateError("write failed");
        } catch (const std::exception& e) {
            return e.what();
        }
        return std::string();
    }

private:
    uint32_t bits(int need) {
        uint32_t val = bitbuf_;
        while (bitcnt_ < need) {
            if (ipos_ == iend_) {
                iend_ = in_(ibuf_.data(), ibuf_.size());
                ipos_ = 0;
                if (iend_ == 0) throw InflateError("unexpected end of compressed data");
            }
            val |= static_cast<uint32_t>(ibuf_[ipos_++]) << bitcnt_;
            bitcnt_ += 8;
        }
        bitbuf_ = val >> need;
        bitcnt_ -= need;
        return val & ((1u << need) - 1);
    }

    int decode(const Huffman& h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= 15; len++) {
            code |= static_cast<int>(bits(1));
            int count = h.count[len];
            if (code - count < first) return h.symbol[index + (code - first)];
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }

    void emit(uint8_t b) {
        win_[total_ & 32767] = b;
        total_++;
        if ((total_ & 32767) == 0 && !out_(win_.data(), 32768)) throw InflateError("write failed");
    }

    void stored() {
        bitbuf_ = 0;
        bitcnt_ = 0;
        auto nextByte = [this]() -> uint8_t {
            if (ipos_ == iend_) {
                iend_ = in_(ibuf_.data(), ibuf_.size());
                ipos_ = 0;
                if (iend_ == 0) throw InflateError("unexpected end of compressed data");
            }
            return ibuf_[ipos_++];
        };
        uint32_t len = nextByte();
        len |= static_cast<uint32_t>(nextByte()) << 8;
        uint32_t nlen = nextByte();
        nlen |= static_cast<uint32_t>(nextByte()) << 8;
        if (len != (~nlen & 0xFFFFu)) throw InflateError("stored block length mismatch");
        while (len > 0) {
            if (ipos_ == iend_) {
                iend_ = in_(ibuf_.data(), ibuf_.size());
                ipos_ = 0;
                if (iend_ == 0) throw InflateError("unexpected end of compressed data");
            }
            size_t k = std::min<size_t>(len, iend_ - ipos_);
            for (size_t i = 0; i < k; i++) emit(ibuf_[ipos_ + i]);
            ipos_ += k;
            len -= static_cast<uint32_t>(k);
        }
    }

    void codes(const Huffman& lencode, const Huffman& distcode) {
        static const int16_t lens[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                         35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const int16_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                         3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const int16_t dists[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
                                          193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
                                          6145, 8193, 12289, 16385, 24577};
        static const int16_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                                         7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        while (true) {
            int sym = decode(lencode);
            if (sym < 0) throw InflateError("invalid literal/length code");
            if (sym < 256) {
                emit(static_cast<uint8_t>(sym));
            } else if (sym == 256) {
                return;
            } else {
                sym -= 257;
                if (sym >= 29) throw InflateError("invalid length symbol");
                int len = lens[sym] + static_cast<int>(bits(lext[sym]));
                int ds = decode(distcode);
                if (ds < 0 || ds >= 30) throw InflateError("invalid distance code");
                uint32_t dist = static_cast<uint32_t>(dists[ds]) + bits(dext[ds]);
                if (dist > total_) throw InflateError("distance too far back");
                for (int i = 0; i < len; i++) emit(win_[(total_ - dist) & 32767]);
            }
        }
    }

    void fixedBlock() {
        static Huffman lencode, distcode;
        static const bool built = [] {
            int16_t lengths[288];
            int s = 0;
            for (; s < 144; s++) lengths[s] = 8;
            for (; s < 256; s++) lengths[s] = 9;
            for (; s < 280; s++) lengths[s] = 7;
            for (; s < 288; s++) lengths[s] = 8;
            constructHuffman(lencode, lengths, 288);
            for (s = 0; s < 30; s++) lengths[s] = 5;
            constructHuffman(distcode, lengths, 30);
            return true;
        }();
        (void)built;
        codes(lencode, distcode);
    }

    void dynamicBlock() {
        static const int16_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        int nlen = static_cast<int>(bits(5)) + 257;
        int ndist = static_cast<int>(bits(5)) + 1;
        int ncode = static_cast<int>(bits(4)) + 4;
        if (nlen > 286 || ndist > 30) throw InflateError("too many length or distance codes");

        int16_t lengths[320];
        int index = 0;
        for (; index < ncode; index++) lengths[order[index]] = static_cast<int16_t>(bits(3));
        for (; index < 19; index++) lengths[order[index]] = 0;

        Huffman lencode, distcode;
        if (constructHuffman(lencode, lengths, 19) != 0) throw InflateError("invalid code-length code");

        index = 0;
        while (index < nlen + ndist) {
            int sym = decode(lencode);
            if (sym < 0) throw InflateError("invalid code-length symbol");
            if (sym < 16) {
                lengths[index++] = static_cast<int16_t>(sym);
            } else {
                int len = 0;
                int rep;
                if (sym == 16) {
                    if (index == 0) throw InflateError("repeat with no previous length");
                    len = lengths[index - 1];
                    rep = 3 + static_cast<int>(bits(2));
                } else if (sym == 17) {
                    rep = 3 + static_cast<int>(bits(3));
                } else {
                    rep = 11 + static_cast<int>(bits(7));
                }
                if (index + rep > nlen + ndist) throw InflateError("too many lengths");
                while (rep--) lengths[index++] = static_cast<int16_t>(len);
            }
        }
        if (lengths[256] == 0) throw InflateError("missing end-of-block code");

        int err = constructHuffman(lencode, lengths, nlen);
        if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1)) throw InflateError("bad literal/length codes");
        err = constructHuffman(distcode, lengths + nlen, ndist);
        if (err < 0 || (err > 0 && ndist - distcode.count[0] != 1)) throw InflateError("bad distance codes");
        codes(lencode, distcode);
    }

    ReadFn in_;
    WriteFn out_;
    std::vector<uint8_t> ibuf_;
    size_t ipos_ = 0, iend_ = 0;
    uint32_t bitbuf_ = 0;
    int bitcnt_ = 0;
    std::vector<uint8_t> win_;
    uint64_t total_ = 0;
};

// ================================================================================================
// ZIP reader
// ================================================================================================

struct ZipEntryInfo {
    std::string name;
    uint16_t method = 0;
    uint16_t flags = 0;
    uint32_t crc = 0;
    uint64_t csize = 0, usize = 0, localOffset = 0;
};

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}
uint64_t rd64(const uint8_t* p) { return static_cast<uint64_t>(rd32(p)) | (static_cast<uint64_t>(rd32(p + 4)) << 32); }

bool readAt(std::ifstream& f, uint64_t pos, void* dst, size_t n) {
    f.clear();
    f.seekg(static_cast<std::streamoff>(pos), std::ios::beg);
    if (!f) return false;
    f.read(static_cast<char*>(dst), static_cast<std::streamsize>(n));
    return static_cast<size_t>(f.gcount()) == n;
}

std::string latin1ToUtf8(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back(static_cast<char>(0xC0 | (c >> 6)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    return out;
}

bool readDirectory(std::ifstream& f, uint64_t fileSize, std::vector<ZipEntryInfo>& out, std::string& err) {
    if (fileSize < 22) { err = "Not a ZIP file"; return false; }
    size_t tail = static_cast<size_t>(std::min<uint64_t>(fileSize, 22 + 65535));
    std::vector<uint8_t> t(tail);
    if (!readAt(f, fileSize - tail, t.data(), tail)) { err = "Cannot read the ZIP file"; return false; }

    int64_t eocd = -1;
    for (int64_t i = static_cast<int64_t>(tail) - 22; i >= 0; i--) {
        if (rd32(&t[static_cast<size_t>(i)]) == 0x06054b50u) {
            uint16_t commentLen = rd16(&t[static_cast<size_t>(i) + 20]);
            if (static_cast<size_t>(i) + 22 + commentLen <= tail) { eocd = i; break; }
        }
    }
    if (eocd < 0) { err = "Not a ZIP file (no end-of-archive record)"; return false; }
    const uint8_t* e = &t[static_cast<size_t>(eocd)];
    uint64_t total = rd16(e + 10);
    uint64_t cdSize = rd32(e + 12);
    uint64_t cdOffset = rd32(e + 16);

    if (total == 0xFFFF || cdSize == 0xFFFFFFFFull || cdOffset == 0xFFFFFFFFull) {
        uint64_t eocdAbs = fileSize - tail + static_cast<uint64_t>(eocd);
        if (eocdAbs >= 20) {
            uint8_t loc[20];
            if (readAt(f, eocdAbs - 20, loc, 20) && rd32(loc) == 0x07064b50u) {
                uint64_t z64 = rd64(loc + 8);
                uint8_t rec[56];
                if (readAt(f, z64, rec, 56) && rd32(rec) == 0x06064b50u) {
                    total = rd64(rec + 32);
                    cdSize = rd64(rec + 40);
                    cdOffset = rd64(rec + 48);
                }
            }
        }
    }
    if (cdOffset + cdSize > fileSize || cdSize > (512ull << 20)) { err = "Corrupt ZIP directory"; return false; }

    std::vector<uint8_t> cd(static_cast<size_t>(cdSize));
    if (!cd.empty() && !readAt(f, cdOffset, cd.data(), cd.size())) { err = "Cannot read the ZIP directory"; return false; }

    size_t p = 0;
    while (p + 46 <= cd.size() && rd32(&cd[p]) == 0x02014b50u) {
        ZipEntryInfo z;
        z.flags = rd16(&cd[p + 8]);
        z.method = rd16(&cd[p + 10]);
        z.crc = rd32(&cd[p + 16]);
        z.csize = rd32(&cd[p + 20]);
        z.usize = rd32(&cd[p + 24]);
        size_t nameLen = rd16(&cd[p + 28]);
        size_t extraLen = rd16(&cd[p + 30]);
        size_t commentLen = rd16(&cd[p + 32]);
        z.localOffset = rd32(&cd[p + 42]);
        if (p + 46 + nameLen + extraLen + commentLen > cd.size()) break;
        z.name.assign(reinterpret_cast<const char*>(&cd[p + 46]), nameLen);
        if (!(z.flags & 0x0800) && !isValidUtf8(z.name)) z.name = latin1ToUtf8(z.name);

        const uint8_t* x = &cd[p + 46 + nameLen];
        size_t xp = 0;
        while (xp + 4 <= extraLen) {
            uint16_t id = rd16(x + xp), sz = rd16(x + xp + 2);
            if (xp + 4 + sz > extraLen) break;
            if (id == 1) {
                size_t q = xp + 4;
                if (z.usize == 0xFFFFFFFFull && q + 8 <= xp + 4 + sz) { z.usize = rd64(x + q); q += 8; }
                if (z.csize == 0xFFFFFFFFull && q + 8 <= xp + 4 + sz) { z.csize = rd64(x + q); q += 8; }
                if (z.localOffset == 0xFFFFFFFFull && q + 8 <= xp + 4 + sz) { z.localOffset = rd64(x + q); q += 8; }
            }
            xp += 4 + sz;
        }
        out.push_back(std::move(z));
        p += 46 + nameLen + extraLen + commentLen;
    }
    return true;
}

std::string sanitizeComponent(std::string c) {
    if (kIsWindows) {
        for (char& ch : c) {
            unsigned char u = static_cast<unsigned char>(ch);
            if (u < 0x20 || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '|' || ch == '?' || ch == '*') ch = '_';
        }
        while (!c.empty() && (c.back() == '.' || c.back() == ' ')) c.pop_back();
        if (c.empty()) c = "_";
        if (isInvalidFileName(c)) c = "_" + c;
    }
    return c;
}

/// Returns false when the entry must be ignored (path traversal etc.).
bool entryPath(const std::string& name, const fs::path& destDir, fs::path& out) {
    std::string n = name;
    std::replace(n.begin(), n.end(), '\\', '/');
    fs::path result = destDir;
    size_t start = 0;
    bool any = false;
    while (start <= n.size()) {
        size_t slash = n.find('/', start);
        std::string part = n.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part == "..") return false;
        if (!part.empty() && part != ".") {
            result /= pathFromUtf8(sanitizeComponent(part));
            any = true;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    if (!any || !pathIsInside(result, destDir)) return false;
    out = result;
    return true;
}

}  // namespace

UnzipResult zipExtractAll(const fs::path& zipFile, const fs::path& destDir) {
    UnzipResult res;
    std::ifstream f(zipFile, std::ios::binary);
    if (!f) { res.error = "Cannot open the ZIP file"; return res; }
    f.seekg(0, std::ios::end);
    uint64_t fileSize = static_cast<uint64_t>(f.tellg());

    std::vector<ZipEntryInfo> entries;
    if (!readDirectory(f, fileSize, entries, res.error)) return res;

    std::error_code ec;
    fs::create_directories(destDir, ec);

    auto fail = [&](const std::string& name, const std::string& why) {
        res.failed++;
        if (res.error.empty()) res.error = name + ": " + why;
    };

    for (const ZipEntryInfo& z : entries) {
        fs::path out;
        if (!entryPath(z.name, destDir, out)) { res.skipped++; continue; }
        const bool isDir = !z.name.empty() && (z.name.back() == '/' || z.name.back() == '\\');
        if (isDir) {
            fs::create_directories(out, ec);
            continue;
        }
        if (z.flags & 1) { fail(z.name, "encrypted entries are not supported"); continue; }
        if (z.method != 0 && z.method != 8) { fail(z.name, "unsupported compression method"); continue; }

        uint8_t lh[30];
        if (!readAt(f, z.localOffset, lh, 30) || rd32(lh) != 0x04034b50u) { fail(z.name, "corrupt local header"); continue; }
        uint64_t dataPos = z.localOffset + 30 + rd16(lh + 26) + rd16(lh + 28);
        if (dataPos + z.csize > fileSize) { fail(z.name, "entry is truncated"); continue; }

        fs::create_directories(out.parent_path(), ec);
        std::ofstream o(out, std::ios::binary | std::ios::trunc);
        if (!o) { fail(z.name, "cannot create file"); continue; }

        f.clear();
        f.seekg(static_cast<std::streamoff>(dataPos), std::ios::beg);
        uint64_t remaining = z.csize;
        uint32_t crc = 0;
        uint64_t written = 0;
        bool writeOk = true;
        std::string problem;

        auto readFn = [&](uint8_t* b, size_t n) -> size_t {
            size_t want = static_cast<size_t>(std::min<uint64_t>(n, remaining));
            if (want == 0) return 0;
            f.read(reinterpret_cast<char*>(b), static_cast<std::streamsize>(want));
            size_t got = static_cast<size_t>(f.gcount());
            remaining -= got;
            return got;
        };
        auto writeFn = [&](const uint8_t* b, size_t n) -> bool {
            crc = crc32Update(crc, b, n);
            written += n;
            o.write(reinterpret_cast<const char*>(b), static_cast<std::streamsize>(n));
            if (!o) writeOk = false;
            return writeOk;
        };

        if (z.method == 0) {
            std::vector<uint8_t> buf(256 * 1024);
            while (true) {
                size_t got = readFn(buf.data(), buf.size());
                if (got == 0) break;
                if (!writeFn(buf.data(), got)) break;
            }
            if (written != z.csize && writeOk) problem = "entry is truncated";
        } else {
            Inflater inf(readFn, writeFn);
            problem = inf.run();
        }
        o.close();
        if (problem.empty() && !writeOk) problem = "disk write failed";
        if (problem.empty() && crc != z.crc) problem = "checksum mismatch";
        if (!problem.empty()) {
            fs::remove(out, ec);
            fail(z.name, problem);
            continue;
        }
        res.extracted++;
    }
    return res;
}

}  // namespace fsrv
