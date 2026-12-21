// rt_deflate.cpp - MKOD runtime: own DEFLATE (RFC 1951) encoder/decoder plus
// zlib (RFC 1950) and gzip (RFC 1952) wrappers.
//
// No third-party code is linked. The encoder is a greedy LZ77 matcher emitting
// fixed Huffman codes; the decoder understands stored, fixed and dynamic
// Huffman blocks, runs iteratively (no recursion) and enforces an output cap so
// a malicious stream cannot exhaust memory.

#include "rt_deflate.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace mkod_rt {
namespace {

constexpr int kWindow = 32768;
constexpr int kMaxMatch = 258;
constexpr int kMinMatch = 3;
constexpr int kMaxBits = 15;
constexpr size_t kMaxOutputDefault = 64ull * 1024 * 1024;

const int kLenBase[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const int kLenExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const int kDistBase[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193,
    12289, 16385, 24577};
const int kDistExtra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// ---------------------------------------------------------------------------
// Checksums
// ---------------------------------------------------------------------------
uint32_t crcTable[256];
bool crcReady = false;
void initCrc() {
    if (crcReady) return;
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        crcTable[i] = c;
    }
    crcReady = true;
}

uint32_t adler32Of(const uint8_t* data, size_t length) {
    uint32_t a = 1, b = 0;
    while (length > 0) {
        const size_t chunk = length < 5552 ? length : 5552;
        length -= chunk;
        for (size_t i = 0; i < chunk; ++i) {
            a += data[i];
            b += a;
        }
        a %= 65521u;
        b %= 65521u;
        data += chunk;
    }
    return (b << 16) | a;
}

// ---------------------------------------------------------------------------
// Inflate (decoder)
// ---------------------------------------------------------------------------
struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
    uint32_t bitBuf = 0;
    int bitCount = 0;

    bool readBits(int count, uint32_t& out) {
        if (count == 0) {
            out = 0;
            return true;
        }
        while (bitCount < count) {
            if (pos >= size) return false;
            bitBuf |= static_cast<uint32_t>(data[pos++]) << bitCount;
            bitCount += 8;
        }
        out = bitBuf & ((1u << count) - 1u);
        bitBuf >>= count;
        bitCount -= count;
        return true;
    }
    bool readByteRaw(uint8_t& value) {
        if (bitCount >= 8) {
            value = static_cast<uint8_t>(bitBuf & 0xFFu);
            bitBuf >>= 8;
            bitCount -= 8;
            return true;
        }
        if (pos >= size) return false;
        value = data[pos++];
        return true;
    }
    void alignByte() {
        const int drop = bitCount & 7;
        bitBuf >>= drop;
        bitCount -= drop;
    }
    size_t bytePos() const { return pos - static_cast<size_t>(bitCount / 8); }
};

class HuffTable {
public:
    bool build(const uint8_t* lengths, int count) {
        std::memset(counts_, 0, sizeof(counts_));
        for (int i = 0; i < count; ++i) {
            if (lengths[i] > kMaxBits) return false;
            counts_[lengths[i]]++;
        }
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= counts_[len];
            if (left < 0) return false;  // over-subscribed
        }
        offsets_[0] = 0;
        int total = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            offsets_[len] = total;
            total += counts_[len];
        }
        symbols_.assign(static_cast<size_t>(total), 0);
        int cursor[kMaxBits + 1];
        std::memcpy(cursor, offsets_, sizeof(cursor));
        for (int sym = 0; sym < count; ++sym) {
            const int len = lengths[sym];
            if (len != 0) symbols_[static_cast<size_t>(cursor[len]++)] = sym;
        }
        return true;
    }

    bool decode(BitReader& reader, int& symbol) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            uint32_t bit = 0;
            if (!reader.readBits(1, bit)) return false;
            code |= static_cast<int>(bit);
            const int count = counts_[len];
            if (code - count < first) {
                symbol = symbols_[static_cast<size_t>(index + (code - first))];
                return true;
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }

private:
    int counts_[kMaxBits + 1] = {};
    int offsets_[kMaxBits + 1] = {};
    std::vector<int> symbols_;
};

bool inflateStream(const uint8_t* in, size_t inLen, size_t maxOut, std::string& out,
                   size_t* consumed) {
    out.clear();
    BitReader br;
    br.data = in;
    br.size = inLen;
    bool last = false;
    while (!last) {
        uint32_t bfinal = 0, btype = 0;
        if (!br.readBits(1, bfinal) || !br.readBits(2, btype)) return false;
        last = bfinal != 0;
        if (btype == 0) {
            br.alignByte();
            uint32_t len = 0, nlen = 0;
            if (!br.readBits(16, len) || !br.readBits(16, nlen)) return false;
            if ((len & 0xFFFFu) != ((~nlen) & 0xFFFFu)) return false;
            if (out.size() + len > maxOut) return false;
            for (uint32_t i = 0; i < len; ++i) {
                uint8_t byte = 0;
                if (!br.readByteRaw(byte)) return false;
                out.push_back(static_cast<char>(byte));
            }
            continue;
        }
        if (btype != 1 && btype != 2) return false;  // reserved block type
        HuffTable lit;
        HuffTable dist;
        if (btype == 1) {
            uint8_t fixedLit[288];
            for (int i = 0; i < 144; ++i) fixedLit[i] = 8;
            for (int i = 144; i < 256; ++i) fixedLit[i] = 9;
            for (int i = 256; i < 280; ++i) fixedLit[i] = 7;
            for (int i = 280; i < 288; ++i) fixedLit[i] = 8;
            uint8_t fixedDist[30];
            for (int i = 0; i < 30; ++i) fixedDist[i] = 5;
            if (!lit.build(fixedLit, 288) || !dist.build(fixedDist, 30)) return false;
        } else {
            uint32_t hlit = 0, hdist = 0, hclen = 0;
            if (!br.readBits(5, hlit) || !br.readBits(5, hdist) || !br.readBits(4, hclen))
                return false;
            const int litCount = static_cast<int>(hlit) + 257;
            const int distCount = static_cast<int>(hdist) + 1;
            const int codeCount = static_cast<int>(hclen) + 4;
            if (litCount > 286 || distCount > 30) return false;
            static const int order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5,
                                          11, 4, 12, 3, 13, 2, 14, 1, 15};
            uint8_t codeLengths[19] = {};
            for (int i = 0; i < codeCount; ++i) {
                uint32_t value = 0;
                if (!br.readBits(3, value)) return false;
                codeLengths[order[i]] = static_cast<uint8_t>(value);
            }
            HuffTable clTable;
            if (!clTable.build(codeLengths, 19)) return false;
            std::vector<uint8_t> lengths(static_cast<size_t>(litCount + distCount), 0);
            size_t index = 0;
            while (index < lengths.size()) {
                int sym = 0;
                if (!clTable.decode(br, sym)) return false;
                if (sym < 16) {
                    lengths[index++] = static_cast<uint8_t>(sym);
                    continue;
                }
                int repeat = 0;
                uint8_t value = 0;
                uint32_t extra = 0;
                if (sym == 16) {
                    if (index == 0) return false;
                    value = lengths[index - 1];
                    if (!br.readBits(2, extra)) return false;
                    repeat = 3 + static_cast<int>(extra);
                } else if (sym == 17) {
                    if (!br.readBits(3, extra)) return false;
                    repeat = 3 + static_cast<int>(extra);
                } else if (sym == 18) {
                    if (!br.readBits(7, extra)) return false;
                    repeat = 11 + static_cast<int>(extra);
                } else {
                    return false;
                }
                if (index + static_cast<size_t>(repeat) > lengths.size()) return false;
                while (repeat-- > 0) lengths[index++] = value;
            }
            if (lengths[256] == 0) return false;  // no end-of-block code
            if (!lit.build(lengths.data(), litCount)) return false;
            if (!dist.build(lengths.data() + litCount, distCount)) return false;
        }
        for (;;) {
            int sym = 0;
            if (!lit.decode(br, sym)) return false;
            if (sym < 256) {
                if (out.size() >= maxOut) return false;
                out.push_back(static_cast<char>(sym));
                continue;
            }
            if (sym == 256) break;
            if (sym > 285) return false;
            const int lenIdx = sym - 257;
            int length = kLenBase[lenIdx];
            if (kLenExtra[lenIdx] != 0) {
                uint32_t extra = 0;
                if (!br.readBits(kLenExtra[lenIdx], extra)) return false;
                length += static_cast<int>(extra);
            }
            int dsym = 0;
            if (!dist.decode(br, dsym)) return false;
            if (dsym > 29) return false;
            int distance = kDistBase[dsym];
            if (kDistExtra[dsym] != 0) {
                uint32_t extra = 0;
                if (!br.readBits(kDistExtra[dsym], extra)) return false;
                distance += static_cast<int>(extra);
            }
            if (distance <= 0 || static_cast<size_t>(distance) > out.size()) return false;
            if (out.size() + static_cast<size_t>(length) > maxOut) return false;
            for (int i = 0; i < length; ++i)
                out.push_back(out[out.size() - static_cast<size_t>(distance)]);
        }
    }
    br.alignByte();
    if (consumed != nullptr) *consumed = br.bytePos();
    return true;
}
// ---------------------------------------------------------------------------
// Deflate (encoder): greedy LZ77 with fixed Huffman codes
// ---------------------------------------------------------------------------
struct BitWriter {
    std::string out;
    uint32_t bitBuf = 0;
    int bitCount = 0;

    void writeBits(uint32_t value, int count) {
        bitBuf |= value << bitCount;
        bitCount += count;
        while (bitCount >= 8) {
            out.push_back(static_cast<char>(bitBuf & 0xFFu));
            bitBuf >>= 8;
            bitCount -= 8;
        }
    }
    void writeBitsReversed(uint32_t value, int count) {
        uint32_t rev = 0;
        for (int i = 0; i < count; ++i) rev = (rev << 1) | ((value >> i) & 1u);
        writeBits(rev, count);
    }
    void flush() {
        if (bitCount > 0) {
            out.push_back(static_cast<char>(bitBuf & 0xFFu));
            bitBuf = 0;
            bitCount = 0;
        }
    }
};

void writeFixedLiteral(BitWriter& writer, int symbol) {
    if (symbol < 144) {
        writer.writeBitsReversed(static_cast<uint32_t>(0x30 + symbol), 8);
    } else if (symbol < 256) {
        writer.writeBitsReversed(static_cast<uint32_t>(0x190 + symbol - 144), 9);
    } else if (symbol < 280) {
        writer.writeBitsReversed(static_cast<uint32_t>(symbol - 256), 7);
    } else {
        writer.writeBitsReversed(static_cast<uint32_t>(0xC0 + symbol - 280), 8);
    }
}

int lengthCodeOf(int length, int& extraBits, int& extraValue) {
    for (int i = 0; i < 29; ++i) {
        const int base = kLenBase[i];
        const int next = (i + 1 < 29) ? kLenBase[i + 1] : 259;
        if (length >= base && length < next) {
            extraBits = kLenExtra[i];
            extraValue = length - base;
            return 257 + i;
        }
    }
    extraBits = 0;
    extraValue = 0;
    return 285;
}

int distanceCodeOf(int distance, int& extraBits, int& extraValue) {
    for (int i = 0; i < 30; ++i) {
        const int base = kDistBase[i];
        const int next = (i + 1 < 30) ? kDistBase[i + 1] : 32769;
        if (distance >= base && distance < next) {
            extraBits = kDistExtra[i];
            extraValue = distance - base;
            return i;
        }
    }
    extraBits = 0;
    extraValue = 0;
    return 29;
}

std::string deflateRawImpl(const std::string& input) {
    BitWriter writer;
    writer.out.reserve(input.size() + input.size() / 8 + 16);
    writer.writeBits(1, 1);  // BFINAL
    writer.writeBits(1, 2);  // BTYPE = fixed Huffman
    const size_t n = input.size();
    // Hash chains over 3-byte prefixes for LZ77 matching.
    constexpr int kHashBits = 15;
    constexpr int kHashSize = 1 << kHashBits;
    std::vector<int> head(static_cast<size_t>(kHashSize), -1);
    std::vector<int> prev(n, -1);
    auto hashAt = [&](size_t pos) -> int {
        const uint32_t h = (static_cast<uint8_t>(input[pos]) << 10) ^
                           (static_cast<uint8_t>(input[pos + 1]) << 5) ^
                           static_cast<uint8_t>(input[pos + 2]);
        return static_cast<int>(h & (kHashSize - 1));
    };
    size_t pos = 0;
    while (pos < n) {
        int bestLen = 0;
        int bestDist = 0;
        if (pos + kMinMatch <= n) {
            const int h = hashAt(pos);
            int candidate = head[static_cast<size_t>(h)];
            prev[pos] = candidate;
            head[static_cast<size_t>(h)] = static_cast<int>(pos);
            int chain = 0;
            while (candidate >= 0 && chain < 64) {
                const int dist = static_cast<int>(pos) - candidate;
                if (dist <= 0 || dist > kWindow) break;
                const size_t maxLen = std::min<size_t>(kMaxMatch, n - pos);
                size_t len = 0;
                while (len < maxLen &&
                       input[static_cast<size_t>(candidate) + len] == input[pos + len])
                    ++len;
                if (static_cast<int>(len) > bestLen) {
                    bestLen = static_cast<int>(len);
                    bestDist = dist;
                    if (len == maxLen) break;
                }
                candidate = prev[static_cast<size_t>(candidate)];
                ++chain;
            }
        }
        if (bestLen >= kMinMatch) {
            int lenExtraBits = 0, lenExtraValue = 0;
            const int lenSym = lengthCodeOf(bestLen, lenExtraBits, lenExtraValue);
            writeFixedLiteral(writer, lenSym);
            if (lenExtraBits > 0)
                writer.writeBits(static_cast<uint32_t>(lenExtraValue), lenExtraBits);
            int distExtraBits = 0, distExtraValue = 0;
            const int distSym = distanceCodeOf(bestDist, distExtraBits, distExtraValue);
            writer.writeBitsReversed(static_cast<uint32_t>(distSym), 5);
            if (distExtraBits > 0)
                writer.writeBits(static_cast<uint32_t>(distExtraValue), distExtraBits);
            // Insert the skipped positions into the hash chains.
            for (int k = 1; k < bestLen; ++k) {
                const size_t skip = pos + static_cast<size_t>(k);
                if (skip + kMinMatch <= n) {
                    const int h = hashAt(skip);
                    prev[skip] = head[static_cast<size_t>(h)];
                    head[static_cast<size_t>(h)] = static_cast<int>(skip);
                }
            }
            pos += static_cast<size_t>(bestLen);
        } else {
            writeFixedLiteral(writer, static_cast<uint8_t>(input[pos]));
            ++pos;
        }
    }
    writeFixedLiteral(writer, 256);  // end of block
    writer.flush();
    return writer.out;
}

// zlib / gzip helpers ---------------------------------------------------------
void putU32LE(std::string& out, uint32_t value) {
    out.push_back(static_cast<char>(value & 0xFFu));
    out.push_back(static_cast<char>((value >> 8) & 0xFFu));
    out.push_back(static_cast<char>((value >> 16) & 0xFFu));
    out.push_back(static_cast<char>((value >> 24) & 0xFFu));
}

uint32_t getU32LE(const uint8_t* data) {
    return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
}

// RFC 1950 stores the Adler-32 trailer most significant byte first.
void putU32BE(std::string& out, uint32_t value) {
    out.push_back(static_cast<char>((value >> 24) & 0xFFu));
    out.push_back(static_cast<char>((value >> 16) & 0xFFu));
    out.push_back(static_cast<char>((value >> 8) & 0xFFu));
    out.push_back(static_cast<char>(value & 0xFFu));
}

uint32_t getU32BE(const uint8_t* data) {
    return (static_cast<uint32_t>(data[0]) << 24) | (static_cast<uint32_t>(data[1]) << 16) |
           (static_cast<uint32_t>(data[2]) << 8) | static_cast<uint32_t>(data[3]);
}

bool zlibWrap(const std::string& payload, const std::string& plain, std::string& out) {
    out.clear();
    out.push_back(static_cast<char>(0x78));
    out.push_back(static_cast<char>(0x9C));
    out += payload;
    putU32BE(out, adler32Of(reinterpret_cast<const uint8_t*>(plain.data()), plain.size()));
    return true;
}

// Returns the deflate body (header and 4-byte Adler-32 trailer excluded).
bool zlibUnwrap(const std::string& input, const uint8_t*& payload, size_t& payloadLen) {
    if (input.size() < 6) return false;
    const uint8_t* data = reinterpret_cast<const uint8_t*>(input.data());
    const uint8_t cmf = data[0];
    const uint8_t flg = data[1];
    if ((cmf & 0x0F) != 8) return false;                 // must be deflate
    if (((static_cast<uint32_t>(cmf) << 8) | flg) % 31 != 0) return false;
    if (flg & 0x20) return false;                        // preset dictionary not supported
    payload = data + 2;
    payloadLen = input.size() - 6;
    return true;
}

bool gzipWrap(const std::string& payload, const std::string& plain, std::string& out) {
    out.clear();
    out.push_back(static_cast<char>(0x1F));
    out.push_back(static_cast<char>(0x8B));
    out.push_back(static_cast<char>(0x08));
    out.push_back(static_cast<char>(0x00));  // flags
    putU32LE(out, 0);                        // mtime
    out.push_back(static_cast<char>(0x00));  // xfl
    out.push_back(static_cast<char>(0xFF));  // OS unknown
    out += payload;
    putU32LE(out, crc32Bytes(plain));
    putU32LE(out, static_cast<uint32_t>(plain.size() & 0xFFFFFFFFu));
    return true;
}

}  // namespace

bool deflateRaw(const std::string& input, std::string& out) {
    out = deflateRawImpl(input);
    return true;
}

bool inflateRaw(const std::string& input, size_t maxOutput, std::string& out) {
    if (maxOutput == 0) maxOutput = kMaxOutputDefault;
    return inflateStream(reinterpret_cast<const uint8_t*>(input.data()), input.size(),
                         maxOutput, out, nullptr);
}

uint32_t crc32Bytes(const std::string& data) {
    initCrc();
    uint32_t crc = 0xFFFFFFFFu;
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(data.data());
    for (size_t i = 0; i < data.size(); ++i)
        crc = crcTable[(crc ^ bytes[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

uint32_t adler32Bytes(const std::string& data) {
    return adler32Of(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

bool zlibCompress(const std::string& input, std::string& out) {
    std::string payload;
    if (!deflateRaw(input, payload)) return false;
    return zlibWrap(payload, input, out);
}

bool zlibDecompress(const std::string& input, size_t maxOutput, std::string& out) {
    const uint8_t* payload = nullptr;
    size_t payloadLen = 0;
    if (!zlibUnwrap(input, payload, payloadLen)) return false;
    if (maxOutput == 0) maxOutput = kMaxOutputDefault;
    std::string plain;
    // `payload` is the deflate body only; the Adler-32 trailer follows it.
    if (!inflateStream(payload, payloadLen, maxOutput, plain, nullptr)) return false;
    const uint32_t expected = getU32BE(payload + payloadLen);
    if (adler32Bytes(plain) != expected) return false;
    out.swap(plain);
    return true;
}

bool gzipCompress(const std::string& input, std::string& out) {
    std::string payload;
    if (!deflateRaw(input, payload)) return false;
    return gzipWrap(payload, input, out);
}

bool gzipDecompress(const std::string& input, size_t maxOutput, std::string& out) {
    if (input.size() < 18) return false;
    const uint8_t* data = reinterpret_cast<const uint8_t*>(input.data());
    if (data[0] != 0x1F || data[1] != 0x8B || data[2] != 0x08) return false;
    const uint8_t flags = data[3];
    size_t headerLen = 10;
    if (flags & 0x04) {  // FEXTRA
        if (headerLen + 2 > input.size()) return false;
        const size_t xlen = static_cast<size_t>(data[headerLen]) |
                            (static_cast<size_t>(data[headerLen + 1]) << 8);
        headerLen += 2 + xlen;
    }
    if (flags & 0x08) {  // FNAME
        while (headerLen < input.size() && data[headerLen] != 0) ++headerLen;
        ++headerLen;
    }
    if (flags & 0x10) {  // FCOMMENT
        while (headerLen < input.size() && data[headerLen] != 0) ++headerLen;
        ++headerLen;
    }
    if (flags & 0x02) headerLen += 2;  // FHCRC
    if (headerLen + 8 > input.size()) return false;
    if (maxOutput == 0) maxOutput = kMaxOutputDefault;
    std::string plain;
    size_t consumed = 0;
    if (!inflateStream(data + headerLen, input.size() - headerLen - 8, maxOutput, plain, &consumed))
        return false;
    const uint8_t* trailer = data + headerLen + consumed;
    if (trailer + 8 > data + input.size()) return false;
    const uint32_t expectedCrc = getU32LE(trailer);
    const uint32_t expectedSize = getU32LE(trailer + 4);
    if (crc32Bytes(plain) != expectedCrc) return false;
    if ((static_cast<uint32_t>(plain.size()) & 0xFFFFFFFFu) != expectedSize) return false;
    out.swap(plain);
    return true;
}

}  // namespace mkod_rt

// ---------------------------------------------------------------------------
// Flat C ABI used by std/compress.mkod
// ---------------------------------------------------------------------------
extern "C" void mk_rt_set_last_error(const char* message);

namespace {
std::string* deflateStrOut(void* pointer) {
    return static_cast<std::string*>(pointer);
}
}  // namespace

extern "C" {

int32_t mk_deflate_raw(const void* data, int64_t length, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data), static_cast<size_t>(length));
    std::string packed;
    if (!mkod_rt::deflateRaw(input, packed)) {
        mk_rt_set_last_error("deflate failed");
        return 0;
    }
    if (out_bytes != nullptr) *deflateStrOut(out_bytes) = packed;
    return 1;
}

int32_t mk_inflate_raw(const void* data, int64_t length, int64_t max_output, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data), static_cast<size_t>(length));
    const size_t limit = max_output > 0 ? static_cast<size_t>(max_output) : 0;
    std::string plain;
    if (!mkod_rt::inflateRaw(input, limit, plain)) {
        mk_rt_set_last_error("inflate failed or output limit exceeded");
        return 0;
    }
    if (out_bytes != nullptr) *deflateStrOut(out_bytes) = plain;
    return 1;
}

int32_t mk_zlib_compress(const void* data, int64_t length, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data), static_cast<size_t>(length));
    std::string packed;
    if (!mkod_rt::zlibCompress(input, packed)) {
        mk_rt_set_last_error("zlib compression failed");
        return 0;
    }
    if (out_bytes != nullptr) *deflateStrOut(out_bytes) = packed;
    return 1;
}

int32_t mk_zlib_decompress(const void* data, int64_t length, int64_t max_output, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data), static_cast<size_t>(length));
    const size_t limit = max_output > 0 ? static_cast<size_t>(max_output) : 0;
    std::string plain;
    if (!mkod_rt::zlibDecompress(input, limit, plain)) {
        mk_rt_set_last_error("zlib decompression failed or output limit exceeded");
        return 0;
    }
    if (out_bytes != nullptr) *deflateStrOut(out_bytes) = plain;
    return 1;
}

int32_t mk_gzip_compress(const void* data, int64_t length, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data), static_cast<size_t>(length));
    std::string packed;
    if (!mkod_rt::gzipCompress(input, packed)) {
        mk_rt_set_last_error("gzip compression failed");
        return 0;
    }
    if (out_bytes != nullptr) *deflateStrOut(out_bytes) = packed;
    return 1;
}

int32_t mk_gzip_decompress(const void* data, int64_t length, int64_t max_output, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data), static_cast<size_t>(length));
    const size_t limit = max_output > 0 ? static_cast<size_t>(max_output) : 0;
    std::string plain;
    if (!mkod_rt::gzipDecompress(input, limit, plain)) {
        mk_rt_set_last_error("gzip decompression failed or output limit exceeded");
        return 0;
    }
    if (out_bytes != nullptr) *deflateStrOut(out_bytes) = plain;
    return 1;
}

}  // extern "C"
