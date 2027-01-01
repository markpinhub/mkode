// rt_deflate.cpp - MKOD runtime: own DEFLATE (RFC 1951) encoder/decoder plus
// zlib (RFC 1950) and gzip (RFC 1952) wrappers.
//
// No third-party code is linked. The decoder understands stored, fixed and
// dynamic Huffman blocks, runs iteratively (no recursion) and enforces an
// output cap plus a decompression-ratio guard so a malicious stream cannot
// exhaust memory.
//
// MKOD 1.0.3 encoder: LZ77 with hash chains, lazy matching and per-block
// selection between stored, fixed-Huffman and dynamic-Huffman blocks; levels
// 0-9 (0 = stored, 1 = fastest, 9 = best, default 6).

#include "rt_deflate.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <queue>
#include <string>
#include <vector>

namespace mkod_rt {
namespace {

constexpr int kWindow = 32768;
constexpr int kMaxMatch = 258;
constexpr int kMinMatch = 3;
constexpr int kMaxBits = 15;
constexpr size_t kMaxOutputDefault = 64ull * 1024 * 1024;
constexpr size_t kDefaultMaxRatio = 1000;  // output/input, 0 disables the guard
constexpr size_t kRatioSlack = 1024;       // always allow small payloads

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

// Upper bound on the output a stream may produce: the explicit size limit and
// the ratio guard (ratio * input + slack). A ratio of 0 disables the guard.
size_t outputCeiling(size_t inLen, size_t maxOut, size_t maxRatio) {
    if (maxRatio == 0) return maxOut;
    const size_t byRatio = maxRatio > (SIZE_MAX - kRatioSlack) / (inLen + 1)
                               ? SIZE_MAX
                               : maxRatio * (inLen + 1) + kRatioSlack;
    return std::min(maxOut, byRatio);
}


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
// Deflate (encoder): LZ77 with hash chains and lazy matching, per-block
// selection between stored, fixed-Huffman and dynamic-Huffman blocks.
// ---------------------------------------------------------------------------
struct BitWriter {
    std::string out;
    uint32_t bitBuf = 0;
    int bitCount = 0;

    void writeBits(uint32_t value, int count) {
        bitBuf |= (value & ((1u << count) - 1u)) << bitCount;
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
    void alignToByte() {
        if (bitCount > 0) {
            out.push_back(static_cast<char>(bitBuf & 0xFFu));
            bitBuf = 0;
            bitCount = 0;
        }
    }
    void flush() {
        if (bitCount > 0) {
            out.push_back(static_cast<char>(bitBuf & 0xFFu));
            bitBuf = 0;
            bitCount = 0;
        }
    }
};

struct Token {
    uint16_t len = 0;   // 0 = literal, otherwise match length 3..258
    uint16_t dist = 0;  // match distance 1..32768
    uint8_t lit = 0;    // literal byte when len == 0
};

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


// Builds length-limited Huffman code lengths from symbol frequencies.
// Unused symbols keep length 0; `lens` is resized to freq.size().
void buildCodeLengths(const std::vector<uint32_t>& freq, int maxBits, std::vector<uint8_t>& lens) {
    const int n = static_cast<int>(freq.size());
    lens.assign(static_cast<size_t>(n), 0);
    std::vector<int> used;
    for (int i = 0; i < n; ++i)
        if (freq[static_cast<size_t>(i)] != 0) used.push_back(i);
    if (used.empty()) return;
    if (used.size() == 1) {
        lens[static_cast<size_t>(used[0])] = 1;
        return;
    }
    // Sort ascending by frequency (ties by symbol index for determinism).
    std::sort(used.begin(), used.end(), [&](int a, int b) {
        const uint32_t fa = freq[static_cast<size_t>(a)];
        const uint32_t fb = freq[static_cast<size_t>(b)];
        if (fa != fb) return fa < fb;
        return a < b;
    });
    const int m = static_cast<int>(used.size());
    // Huffman tree with a min-heap over node weights. Node ids 0..m-1 are the
    // leaves in ascending frequency order; m.. are internal nodes.
    std::vector<int> left(static_cast<size_t>(2 * m), -1);
    std::vector<int> right(static_cast<size_t>(2 * m), -1);
    std::vector<uint64_t> weight(static_cast<size_t>(2 * m), 0);
    for (int i = 0; i < m; ++i) weight[static_cast<size_t>(i)] = freq[static_cast<size_t>(used[static_cast<size_t>(i)])];
    using HeapItem = std::pair<uint64_t, int>;
    std::priority_queue<HeapItem, std::vector<HeapItem>, std::greater<HeapItem>> heap;
    for (int i = 0; i < m; ++i) heap.push({weight[static_cast<size_t>(i)], i});
    int nextNode = m;
    while (heap.size() > 1) {
        const HeapItem a = heap.top();
        heap.pop();
        const HeapItem b = heap.top();
        heap.pop();
        weight[static_cast<size_t>(nextNode)] = a.first + b.first;
        left[static_cast<size_t>(nextNode)] = a.second;
        right[static_cast<size_t>(nextNode)] = b.second;
        heap.push({weight[static_cast<size_t>(nextNode)], nextNode});
        ++nextNode;
    }
    const int root = heap.top().second;
    // Iterative depth walk (no recursion on tree depth).
    struct Frame {
        int node;
        int depth;
    };
    std::vector<Frame> stack;
    stack.push_back({root, 0});
    int blCount[kMaxBits + 1] = {};
    int overflow = 0;
    std::vector<int> leafDepth(static_cast<size_t>(m), 0);
    while (!stack.empty()) {
        const Frame f = stack.back();
        stack.pop_back();
        if (f.node < m) {
            leafDepth[static_cast<size_t>(f.node)] = f.depth;
            continue;
        }
        stack.push_back({left[static_cast<size_t>(f.node)], f.depth + 1});
        stack.push_back({right[static_cast<size_t>(f.node)], f.depth + 1});
    }
    for (int i = 0; i < m; ++i) {
        int depth = leafDepth[static_cast<size_t>(i)];
        if (depth > maxBits) {
            depth = maxBits;
            ++overflow;
        }
        ++blCount[depth];
    }
    // Redistribute over-long codes (same repair as zlib's gen_bitlen).
    while (overflow > 0) {
        int bits = maxBits - 1;
        while (bits > 0 && blCount[bits] == 0) --bits;
        if (bits == 0) break;
        blCount[bits]--;
        blCount[bits + 1] += 2;
        blCount[maxBits]--;
        overflow -= 2;
    }
    // The least frequent symbols get the longest codes.
    size_t cursor = 0;
    for (int len = maxBits; len >= 1; --len) {
        for (int k = 0; k < blCount[len] && cursor < used.size(); ++k, ++cursor)
            lens[static_cast<size_t>(used[cursor])] = static_cast<uint8_t>(len);
    }
}

// Canonical DEFLATE codes for the given code lengths.
void buildCodes(const std::vector<uint8_t>& lens, std::vector<uint32_t>& codes) {
    codes.assign(lens.size(), 0);
    int blCount[kMaxBits + 1] = {};
    for (uint8_t len : lens)
        if (len != 0) ++blCount[len];
    uint32_t nextCode[kMaxBits + 1] = {};
    uint32_t code = 0;
    for (int bits = 1; bits <= kMaxBits; ++bits) {
        code = (code + static_cast<uint32_t>(blCount[bits - 1])) << 1;
        nextCode[bits] = code;
    }
    for (size_t i = 0; i < lens.size(); ++i)
        if (lens[i] != 0) codes[i] = nextCode[lens[i]]++;
}


// Code-length alphabet order used by dynamic blocks (RFC 1951, 3.2.7).
const int kClOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5,
                          11, 4, 12, 3, 13, 2, 14, 1, 15};

struct CodeTable {
    std::vector<uint8_t> litLen;
    std::vector<uint32_t> litCode;
    std::vector<uint8_t> distLen;
    std::vector<uint32_t> distCode;
};

void buildFixedTable(CodeTable& table) {
    table.litLen.assign(288, 0);
    for (int i = 0; i < 144; ++i) table.litLen[static_cast<size_t>(i)] = 8;
    for (int i = 144; i < 256; ++i) table.litLen[static_cast<size_t>(i)] = 9;
    for (int i = 256; i < 280; ++i) table.litLen[static_cast<size_t>(i)] = 7;
    for (int i = 280; i < 288; ++i) table.litLen[static_cast<size_t>(i)] = 8;
    table.distLen.assign(30, 5);
    buildCodes(table.litLen, table.litCode);
    buildCodes(table.distLen, table.distCode);
}

// Dynamic code table plus its serialised header (code-length RLE).
struct DynamicTable {
    CodeTable codes;
    std::vector<uint8_t> clLen;  // 19 entries
    std::vector<uint32_t> clCode;
    std::vector<uint8_t> rleSyms;
    std::vector<uint8_t> rleExtraBits;
    std::vector<uint8_t> rleExtraValue;
    int hlit = 257;
    int hdist = 1;
    int hclen = 4;
};

// RLE-encodes the combined code-length sequence (RFC 1951, 3.2.7).
void rleCodeLengths(const std::vector<uint8_t>& seq, DynamicTable& table) {
    size_t i = 0;
    while (i < seq.size()) {
        const uint8_t value = seq[i];
        size_t run = 1;
        while (i + run < seq.size() && seq[i + run] == value) ++run;
        if (value == 0) {
            size_t left = run;
            while (left >= 11) {
                const size_t take = std::min<size_t>(left, 138);
                table.rleSyms.push_back(18);
                table.rleExtraBits.push_back(7);
                table.rleExtraValue.push_back(static_cast<uint8_t>(take - 11));
                left -= take;
            }
            if (left >= 3) {
                table.rleSyms.push_back(17);
                table.rleExtraBits.push_back(3);
                table.rleExtraValue.push_back(static_cast<uint8_t>(left - 3));
                left = 0;
            }
            while (left > 0) {
                table.rleSyms.push_back(0);
                table.rleExtraBits.push_back(0);
                table.rleExtraValue.push_back(0);
                --left;
            }
        } else {
            table.rleSyms.push_back(value);
            table.rleExtraBits.push_back(0);
            table.rleExtraValue.push_back(0);
            size_t left = run - 1;
            while (left >= 3) {
                const size_t take = std::min<size_t>(left, 6);
                table.rleSyms.push_back(16);
                table.rleExtraBits.push_back(2);
                table.rleExtraValue.push_back(static_cast<uint8_t>(take - 3));
                left -= take;
            }
            while (left > 0) {
                table.rleSyms.push_back(value);
                table.rleExtraBits.push_back(0);
                table.rleExtraValue.push_back(0);
                --left;
            }
        }
        i += run;
    }
}


// Builds a dynamic table for the given token frequencies. Returns false when
// no valid table could be produced (the caller then uses a fixed block).
bool buildDynamicTable(const std::vector<uint32_t>& litFreq, const std::vector<uint32_t>& distFreq,
                       DynamicTable& table) {
    std::vector<uint32_t> freq = litFreq;
    freq[256] += 1;  // end-of-block symbol
    buildCodeLengths(freq, kMaxBits, table.codes.litLen);
    std::vector<uint8_t> dlen;
    buildCodeLengths(distFreq, kMaxBits, dlen);
    bool anyDist = false;
    for (uint32_t f : distFreq)
        if (f != 0) anyDist = true;
    if (!anyDist) {
        // A single unused distance code keeps the tree complete and valid.
        dlen.assign(30, 0);
        dlen[0] = 1;
    }
    table.codes.distLen = dlen;
    int hlit = 286;
    while (hlit > 257 && table.codes.litLen[static_cast<size_t>(hlit - 1)] == 0) --hlit;
    int hdist = 30;
    while (hdist > 1 && dlen[static_cast<size_t>(hdist - 1)] == 0) --hdist;
    if (hlit > 286 || hdist > 30) return false;
    std::vector<uint8_t> seq;
    seq.reserve(static_cast<size_t>(hlit + hdist));
    for (int i = 0; i < hlit; ++i) seq.push_back(table.codes.litLen[static_cast<size_t>(i)]);
    for (int i = 0; i < hdist; ++i) seq.push_back(dlen[static_cast<size_t>(i)]);
    rleCodeLengths(seq, table);
    std::vector<uint32_t> clFreq(19, 0);
    for (uint8_t sym : table.rleSyms) clFreq[sym]++;
    buildCodeLengths(clFreq, 7, table.clLen);
    buildCodes(table.clLen, table.clCode);
    int hclen = 19;
    while (hclen > 4 && table.clLen[static_cast<size_t>(kClOrder[hclen - 1])] == 0) --hclen;
    table.hlit = hlit;
    table.hdist = hdist;
    table.hclen = hclen;
    buildCodes(table.codes.litLen, table.codes.litCode);
    buildCodes(table.codes.distLen, table.codes.distCode);
    return true;
}

// Number of bits the token payload needs with the given table.
uint64_t tokenBits(const std::vector<Token>& tokens, const CodeTable& table) {
    uint64_t bits = table.litLen[256];  // end of block
    for (const Token& token : tokens) {
        if (token.len == 0) {
            bits += table.litLen[token.lit];
            continue;
        }
        int extraBits = 0, extraValue = 0;
        const int sym = lengthCodeOf(token.len, extraBits, extraValue);
        int dExtraBits = 0, dExtraValue = 0;
        const int dsym = distanceCodeOf(token.dist, dExtraBits, dExtraValue);
        bits += table.litLen[static_cast<size_t>(sym)] + static_cast<uint64_t>(extraBits);
        bits += table.distLen[static_cast<size_t>(dsym)] + static_cast<uint64_t>(dExtraBits);
    }
    return bits;
}

uint64_t dynamicHeaderBits(const DynamicTable& table) {
    uint64_t bits = 5 + 5 + 4 + static_cast<uint64_t>(table.hclen) * 3;
    for (size_t i = 0; i < table.rleSyms.size(); ++i) {
        bits += table.clLen[table.rleSyms[i]];
        bits += table.rleExtraBits[i];
    }
    return bits;
}


// Writes the literal/length and distance payload of one block.
void writeTokenData(BitWriter& writer, const std::vector<Token>& tokens, const CodeTable& table) {
    auto writeSymbol = [&](int sym) {
        writer.writeBitsReversed(table.litCode[static_cast<size_t>(sym)],
                                 table.litLen[static_cast<size_t>(sym)]);
    };
    for (const Token& token : tokens) {
        if (token.len == 0) {
            writeSymbol(token.lit);
            continue;
        }
        int extraBits = 0, extraValue = 0;
        const int sym = lengthCodeOf(token.len, extraBits, extraValue);
        writeSymbol(sym);
        if (extraBits > 0) writer.writeBits(static_cast<uint32_t>(extraValue), extraBits);
        int dExtraBits = 0, dExtraValue = 0;
        const int dsym = distanceCodeOf(token.dist, dExtraBits, dExtraValue);
        writer.writeBitsReversed(table.distCode[static_cast<size_t>(dsym)],
                                 table.distLen[static_cast<size_t>(dsym)]);
        if (dExtraBits > 0) writer.writeBits(static_cast<uint32_t>(dExtraValue), dExtraBits);
    }
    writeSymbol(256);
}

void writeStoredBlock(BitWriter& writer, const char* data, size_t length, bool last) {
    writer.writeBits(last ? 1u : 0u, 1);
    writer.writeBits(0u, 2);
    writer.alignToByte();
    writer.writeBits(static_cast<uint32_t>(length & 0xFFFFu), 16);
    writer.writeBits(static_cast<uint32_t>((~length) & 0xFFFFu), 16);
    for (size_t i = 0; i < length; ++i)
        writer.writeBits(static_cast<uint8_t>(data[i]), 8);
}

void writeDynamicBlock(BitWriter& writer, const std::vector<Token>& tokens,
                       const DynamicTable& table, bool last) {
    writer.writeBits(last ? 1u : 0u, 1);
    writer.writeBits(2u, 2);
    writer.writeBits(static_cast<uint32_t>(table.hlit - 257), 5);
    writer.writeBits(static_cast<uint32_t>(table.hdist - 1), 5);
    writer.writeBits(static_cast<uint32_t>(table.hclen - 4), 4);
    for (int i = 0; i < table.hclen; ++i)
        writer.writeBits(table.clLen[static_cast<size_t>(kClOrder[i])], 3);
    for (size_t i = 0; i < table.rleSyms.size(); ++i) {
        const int sym = table.rleSyms[i];
        writer.writeBitsReversed(table.clCode[static_cast<size_t>(sym)],
                                 table.clLen[static_cast<size_t>(sym)]);
        if (table.rleExtraBits[i] > 0)
            writer.writeBits(table.rleExtraValue[i], table.rleExtraBits[i]);
    }
    writeTokenData(writer, tokens, table.codes);
}

struct LevelParams {
    int maxChain;
    int niceLen;
    bool lazy;
};

// Level 0 = stored; 1..9 trade speed for ratio (6 is the default).
LevelParams levelParams(int level) {
    switch (level) {
        case 1: return {4, 8, false};
        case 2: return {8, 16, false};
        case 3: return {16, 32, false};
        case 4: return {32, 64, true};
        case 5: return {64, 96, true};
        case 6: return {128, 128, true};
        case 7: return {256, 192, true};
        case 8: return {512, 258, true};
        case 9: return {1024, 258, true};
        default: return {128, 128, true};
    }
}


std::string deflateRawImpl(const std::string& input, int level) {
    BitWriter writer;
    if (input.empty()) {
        // A single fixed-Huffman block containing only the end-of-block code.
        writer.writeBits(1u, 1);
        writer.writeBits(1u, 2);
        writer.writeBitsReversed(0u, 7);
        writer.flush();
        return writer.out;
    }
    if (level <= 0) {
        size_t pos = 0;
        while (pos < input.size()) {
            const size_t chunk = std::min<size_t>(65535, input.size() - pos);
            writeStoredBlock(writer, input.data() + pos, chunk, pos + chunk >= input.size());
            pos += chunk;
        }
        writer.flush();
        return writer.out;
    }
    const LevelParams params = levelParams(level);
    CodeTable fixedTable;
    buildFixedTable(fixedTable);

    constexpr int kHashBits = 15;
    constexpr int kHashSize = 1 << kHashBits;
    constexpr int kHashMask = kHashSize - 1;
    constexpr int kWindowMask = kWindow - 1;
    std::vector<int> head(static_cast<size_t>(kHashSize), -1);
    std::vector<int> prev(static_cast<size_t>(kWindow), -1);
    const size_t n = input.size();
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(input.data());
    auto hashAt = [&](size_t p) -> int {
        const uint32_t h = (static_cast<uint32_t>(bytes[p]) << 10) ^
                           (static_cast<uint32_t>(bytes[p + 1]) << 5) ^
                           static_cast<uint32_t>(bytes[p + 2]);
        return static_cast<int>(h & kHashMask);
    };
    size_t inserted = 0;
    auto insertUpTo = [&](size_t limit) {
        if (limit > n) limit = n;
        while (inserted < limit) {
            if (inserted + kMinMatch <= n) {
                const int h = hashAt(inserted);
                prev[inserted & kWindowMask] = head[static_cast<size_t>(h)];
                head[static_cast<size_t>(h)] = static_cast<int>(inserted);
            }
            ++inserted;
        }
    };
    // Longest match for `pos` among the already inserted positions.
    auto findMatch = [&](size_t pos, int& outLen, int& outDist) {
        outLen = 0;
        outDist = 0;
        if (pos + kMinMatch > n) return;
        const size_t maxLen = std::min<size_t>(kMaxMatch, n - pos);
        int candidate = head[static_cast<size_t>(hashAt(pos))];
        int chain = 0;
        int bestLen = 0;
        int bestDist = 0;
        while (candidate >= 0 && chain < params.maxChain) {
            const size_t cand = static_cast<size_t>(candidate);
            if (cand >= pos) break;
            const size_t dist = pos - cand;
            if (dist > kWindow) break;
            if (bytes[cand + static_cast<size_t>(bestLen)] ==
                bytes[pos + static_cast<size_t>(bestLen)]) {
                size_t len = 0;
                while (len < maxLen && bytes[cand + len] == bytes[pos + len]) ++len;
                if (len > static_cast<size_t>(bestLen)) {
                    bestLen = static_cast<int>(len);
                    bestDist = static_cast<int>(dist);
                    if (bestLen >= params.niceLen || static_cast<size_t>(bestLen) >= maxLen) break;
                }
            }
            candidate = prev[cand & kWindowMask];
            ++chain;
        }
        if (bestLen >= kMinMatch) {
            outLen = bestLen;
            outDist = bestDist;
        }
    };


    std::vector<Token> tokens;
    tokens.reserve(16384);
    size_t blockStart = 0;
    auto flushBlock = [&](size_t rawEnd, bool last) {
        const size_t rawLen = rawEnd - blockStart;
        std::vector<uint32_t> litFreq(286, 0);
        std::vector<uint32_t> distFreq(30, 0);
        for (const Token& token : tokens) {
            if (token.len == 0) {
                litFreq[token.lit]++;
            } else {
                int extraBits = 0, extraValue = 0;
                const int sym = lengthCodeOf(token.len, extraBits, extraValue);
                litFreq[static_cast<size_t>(sym)]++;
                int dExtraBits = 0, dExtraValue = 0;
                const int dsym = distanceCodeOf(token.dist, dExtraBits, dExtraValue);
                distFreq[static_cast<size_t>(dsym)]++;
            }
        }
        const uint64_t fixedBits = 3 + tokenBits(tokens, fixedTable);
        DynamicTable dyn;
        const bool haveDynamic = buildDynamicTable(litFreq, distFreq, dyn);
        const uint64_t dynBits =
            haveDynamic ? 3 + dynamicHeaderBits(dyn) + tokenBits(tokens, dyn.codes) : ~0ull;
        const size_t padBits = static_cast<size_t>((8 - ((writer.bitCount + 3) & 7)) & 7);
        const uint64_t storedBits =
            rawLen <= 65535 ? 3 + padBits + 32 + static_cast<uint64_t>(rawLen) * 8 : ~0ull;
        if (storedBits <= fixedBits && storedBits <= dynBits) {
            writeStoredBlock(writer, input.data() + blockStart, rawLen, last);
        } else if (dynBits < fixedBits) {
            writeDynamicBlock(writer, tokens, dyn, last);
        } else {
            writer.writeBits(last ? 1u : 0u, 1);
            writer.writeBits(1u, 2);
            writeTokenData(writer, tokens, fixedTable);
        }
        tokens.clear();
        blockStart = rawEnd;
    };

    size_t pos = 0;
    const size_t blockRawTarget = 32768;
    while (pos < n) {
        insertUpTo(pos);
        int len = 0, dist = 0;
        findMatch(pos, len, dist);
        if (len >= kMinMatch) {
            if (params.lazy && len < params.niceLen && pos + 1 < n) {
                insertUpTo(pos + 1);
                int nextLen = 0, nextDist = 0;
                findMatch(pos + 1, nextLen, nextDist);
                if (nextLen > len) {
                    Token literal;
                    literal.len = 0;
                    literal.lit = bytes[pos];
                    tokens.push_back(literal);
                    ++pos;
                    if (pos - blockStart >= blockRawTarget) flushBlock(pos, false);
                    continue;
                }
            }
            Token match;
            match.len = static_cast<uint16_t>(len);
            match.dist = static_cast<uint16_t>(dist);
            tokens.push_back(match);
            pos += static_cast<size_t>(len);
        } else {
            Token literal;
            literal.len = 0;
            literal.lit = bytes[pos];
            tokens.push_back(literal);
            ++pos;
        }
        if (pos - blockStart >= blockRawTarget || tokens.size() >= 32768) flushBlock(pos, false);
    }
    flushBlock(n, true);
    writer.flush();
    return writer.out;
}


size_t gMaxRatio = kDefaultMaxRatio;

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

// zlib header FLEVEL bits follow the compression level (RFC 1950, 2.2).
uint8_t zlibFlagForLevel(int level) {
    if (level <= 1) return 0x01;
    if (level <= 5) return 0x5E;
    if (level == 6) return 0x9C;
    return 0xDA;
}

void zlibWrap(const std::string& payload, const std::string& plain, int level, std::string& out) {
    out.clear();
    out.push_back(static_cast<char>(0x78));
    out.push_back(static_cast<char>(zlibFlagForLevel(level)));
    out += payload;
    putU32BE(out, adler32Of(reinterpret_cast<const uint8_t*>(plain.data()), plain.size()));
}

// Returns the deflate body (header and 4-byte Adler-32 trailer excluded).
bool zlibUnwrap(const std::string& input, const uint8_t*& payload, size_t& payloadLen) {
    if (input.size() < 6) return false;
    const uint8_t* data = reinterpret_cast<const uint8_t*>(input.data());
    const uint8_t cmf = data[0];
    const uint8_t flg = data[1];
    if ((cmf & 0x0F) != 8) return false;  // must be deflate
    if (((static_cast<uint32_t>(cmf) << 8) | flg) % 31 != 0) return false;
    if (flg & 0x20) return false;  // preset dictionary not supported
    payload = data + 2;
    payloadLen = input.size() - 6;
    return true;
}

void gzipWrap(const std::string& payload, const std::string& plain, const std::string& name,
              uint32_t mtime, int level, std::string& out) {
    out.clear();
    out.push_back(static_cast<char>(0x1F));
    out.push_back(static_cast<char>(0x8B));
    out.push_back(static_cast<char>(0x08));
    uint8_t flags = 0;
    if (!name.empty()) flags |= 0x08;  // FNAME
    out.push_back(static_cast<char>(flags));
    putU32LE(out, mtime);
    const uint8_t xfl = level >= 9 ? 2 : (level <= 1 ? 4 : 0);
    out.push_back(static_cast<char>(xfl));
    out.push_back(static_cast<char>(0xFF));  // OS unknown
    if (!name.empty()) {
        out += name;
        out.push_back('\0');
    }
    out += payload;
    putU32LE(out, crc32Bytes(plain));
    putU32LE(out, static_cast<uint32_t>(plain.size() & 0xFFFFFFFFu));
}

}  // namespace


bool deflateRaw(const std::string& input, std::string& out) {
    return deflateRawLevel(input, 6, out);
}

bool deflateRawLevel(const std::string& input, int level, std::string& out) {
    if (level < 0) level = 0;
    if (level > 9) level = 9;
    out = deflateRawImpl(input, level);
    return true;
}

bool inflateRaw(const std::string& input, size_t maxOutput, std::string& out) {
    return inflateRawLimited(input, maxOutput, 0, out);
}

bool inflateRawLimited(const std::string& input, size_t maxOutput, size_t maxRatio,
                       std::string& out) {
    const size_t ceiling = maxOutput == 0 ? kMaxOutputDefault : maxOutput;
    const size_t ratio = maxRatio == 0 ? gMaxRatio : maxRatio;
    const size_t limit = outputCeiling(input.size(), ceiling, ratio);
    return inflateStream(reinterpret_cast<const uint8_t*>(input.data()), input.size(), limit, out,
                         nullptr);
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
    return zlibCompressLevel(input, 6, out);
}

bool zlibCompressLevel(const std::string& input, int level, std::string& out) {
    if (level < 0) level = 0;
    if (level > 9) level = 9;
    std::string payload;
    if (!deflateRawLevel(input, level, payload)) return false;
    zlibWrap(payload, input, level, out);
    return true;
}

bool zlibDecompress(const std::string& input, size_t maxOutput, std::string& out) {
    return zlibDecompressLimited(input, maxOutput, 0, out);
}

bool zlibDecompressLimited(const std::string& input, size_t maxOutput, size_t maxRatio,
                           std::string& out) {
    const uint8_t* payload = nullptr;
    size_t payloadLen = 0;
    if (!zlibUnwrap(input, payload, payloadLen)) return false;
    const size_t ceiling = maxOutput == 0 ? kMaxOutputDefault : maxOutput;
    const size_t ratio = maxRatio == 0 ? gMaxRatio : maxRatio;
    const size_t limit = outputCeiling(input.size(), ceiling, ratio);
    std::string plain;
    if (!inflateStream(payload, payloadLen, limit, plain, nullptr)) return false;
    const uint32_t expected = getU32BE(payload + payloadLen);
    if (adler32Bytes(plain) != expected) return false;
    out.swap(plain);
    return true;
}


bool gzipCompress(const std::string& input, std::string& out) {
    return gzipCompressEx(input, std::string(), 0, 6, out);
}

bool gzipCompressEx(const std::string& input, const std::string& name, uint32_t mtime, int level,
                    std::string& out) {
    if (level < 0) level = 0;
    if (level > 9) level = 9;
    // FNAME is a NUL-terminated ISO-8859-1 string; reject NULs in the name.
    std::string safeName;
    for (char c : name) {
        if (c == '\0') break;
        safeName.push_back(c);
    }
    std::string payload;
    if (!deflateRawLevel(input, level, payload)) return false;
    gzipWrap(payload, input, safeName, mtime, level, out);
    return true;
}

bool gzipDecompress(const std::string& input, size_t maxOutput, std::string& out) {
    return gzipDecompressLimited(input, maxOutput, 0, out);
}

bool gzipDecompressLimited(const std::string& input, size_t maxOutput, size_t maxRatio,
                           std::string& out) {
    if (input.size() < 18) return false;
    const uint8_t* data = reinterpret_cast<const uint8_t*>(input.data());
    if (data[0] != 0x1F || data[1] != 0x8B || data[2] != 0x08) return false;
    const uint8_t flags = data[3];
    if (flags & 0xE0) return false;  // reserved flag bits must be zero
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
    const size_t ceiling = maxOutput == 0 ? kMaxOutputDefault : maxOutput;
    const size_t ratio = maxRatio == 0 ? gMaxRatio : maxRatio;
    const size_t limit = outputCeiling(input.size(), ceiling, ratio);
    std::string plain;
    size_t consumed = 0;
    if (!inflateStream(data + headerLen, input.size() - headerLen - 8, limit, plain, &consumed))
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

void deflateSetMaxRatio(size_t ratio) { gMaxRatio = ratio; }
size_t deflateMaxRatio() { return gMaxRatio; }

}  // namespace mkod_rt


// ---------------------------------------------------------------------------
// Flat C ABI used by std/compress.mkod and std/zip.mkod
// ---------------------------------------------------------------------------
extern "C" void mk_rt_set_last_error(const char* message);

namespace {
std::string* deflateStrOut(void* pointer) {
    return static_cast<std::string*>(pointer);
}
}  // namespace

extern "C" {

int32_t mk_deflate_raw_level(const void* data, int64_t length, int32_t level, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data), static_cast<size_t>(length));
    std::string packed;
    if (!mkod_rt::deflateRawLevel(input, level, packed)) {
        mk_rt_set_last_error("deflate failed");
        return 0;
    }
    if (out_bytes != nullptr) *deflateStrOut(out_bytes) = packed;
    return 1;
}

int32_t mk_deflate_raw(const void* data, int64_t length, void* out_bytes) {
    return mk_deflate_raw_level(data, length, 6, out_bytes);
}

int32_t mk_inflate_raw_limited(const void* data, int64_t length, int64_t max_output,
                               int64_t max_ratio, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data), static_cast<size_t>(length));
    const size_t limit = max_output > 0 ? static_cast<size_t>(max_output) : 0;
    const size_t ratio = max_ratio > 0 ? static_cast<size_t>(max_ratio) : 0;
    std::string plain;
    if (!mkod_rt::inflateRawLimited(input, limit, ratio, plain)) {
        mk_rt_set_last_error("inflate failed, invalid data or output limit exceeded");
        return 0;
    }
    if (out_bytes != nullptr) *deflateStrOut(out_bytes) = plain;
    return 1;
}

int32_t mk_inflate_raw(const void* data, int64_t length, int64_t max_output, void* out_bytes) {
    return mk_inflate_raw_limited(data, length, max_output, 0, out_bytes);
}

int32_t mk_zlib_compress_level(const void* data, int64_t length, int32_t level, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data), static_cast<size_t>(length));
    std::string packed;
    if (!mkod_rt::zlibCompressLevel(input, level, packed)) {
        mk_rt_set_last_error("zlib compression failed");
        return 0;
    }
    if (out_bytes != nullptr) *deflateStrOut(out_bytes) = packed;
    return 1;
}

int32_t mk_zlib_compress(const void* data, int64_t length, void* out_bytes) {
    return mk_zlib_compress_level(data, length, 6, out_bytes);
}

int32_t mk_zlib_decompress_limited(const void* data, int64_t length, int64_t max_output,
                                   int64_t max_ratio, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data), static_cast<size_t>(length));
    const size_t limit = max_output > 0 ? static_cast<size_t>(max_output) : 0;
    const size_t ratio = max_ratio > 0 ? static_cast<size_t>(max_ratio) : 0;
    std::string plain;
    if (!mkod_rt::zlibDecompressLimited(input, limit, ratio, plain)) {
        mk_rt_set_last_error("zlib decompression failed, invalid data or output limit exceeded");
        return 0;
    }
    if (out_bytes != nullptr) *deflateStrOut(out_bytes) = plain;
    return 1;
}

int32_t mk_zlib_decompress(const void* data, int64_t length, int64_t max_output, void* out_bytes) {
    return mk_zlib_decompress_limited(data, length, max_output, 0, out_bytes);
}


int32_t mk_gzip_compress_ex(const void* data, int64_t length, const char* name, int64_t mtime,
                            int32_t level, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data), static_cast<size_t>(length));
    std::string packed;
    const std::string fileName = name == nullptr ? std::string() : std::string(name);
    const uint32_t time = mtime < 0 ? 0u : static_cast<uint32_t>(mtime & 0xFFFFFFFFll);
    if (!mkod_rt::gzipCompressEx(input, fileName, time, level, packed)) {
        mk_rt_set_last_error("gzip compression failed");
        return 0;
    }
    if (out_bytes != nullptr) *deflateStrOut(out_bytes) = packed;
    return 1;
}

int32_t mk_gzip_compress(const void* data, int64_t length, void* out_bytes) {
    return mk_gzip_compress_ex(data, length, nullptr, 0, 6, out_bytes);
}

int32_t mk_gzip_decompress_limited(const void* data, int64_t length, int64_t max_output,
                                   int64_t max_ratio, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data), static_cast<size_t>(length));
    const size_t limit = max_output > 0 ? static_cast<size_t>(max_output) : 0;
    const size_t ratio = max_ratio > 0 ? static_cast<size_t>(max_ratio) : 0;
    std::string plain;
    if (!mkod_rt::gzipDecompressLimited(input, limit, ratio, plain)) {
        mk_rt_set_last_error("gzip decompression failed, invalid data or output limit exceeded");
        return 0;
    }
    if (out_bytes != nullptr) *deflateStrOut(out_bytes) = plain;
    return 1;
}

int32_t mk_gzip_decompress(const void* data, int64_t length, int64_t max_output, void* out_bytes) {
    return mk_gzip_decompress_limited(data, length, max_output, 0, out_bytes);
}

// Decompression ratio guard used by all decoders (0 disables it).
void mk_compress_set_max_ratio(int64_t ratio) {
    mkod_rt::deflateSetMaxRatio(ratio <= 0 ? 0 : static_cast<size_t>(ratio));
}

int64_t mk_compress_get_max_ratio() {
    return static_cast<int64_t>(mkod_rt::deflateMaxRatio());
}

// --- file helpers (MKOD 1.0.3) ---------------------------------------------
// `kind`: 0 = raw DEFLATE, 1 = zlib, 2 = gzip. Files are read and written with
// the Win32 wide API so Unicode paths work.
namespace {

bool readFileBytes(const char* path, std::string& out, size_t maxSize) {
    if (path == nullptr || *path == '\0') return false;
    const int needed = MultiByteToWideChar(CP_UTF8, 0, path, -1, nullptr, 0);
    if (needed <= 1) return false;
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wide.data(), needed);
    HANDLE file = CreateFileW(wide.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        static_cast<uint64_t>(size.QuadPart) > maxSize) {
        CloseHandle(file);
        return false;
    }
    out.resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    const bool ok = out.empty() ||
                    (ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &read, nullptr) &&
                     read == out.size());
    CloseHandle(file);
    return ok;
}

bool writeFileBytes(const char* path, const std::string& data) {
    if (path == nullptr || *path == '\0') return false;
    const int needed = MultiByteToWideChar(CP_UTF8, 0, path, -1, nullptr, 0);
    if (needed <= 1) return false;
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wide.data(), needed);
    HANDLE file = CreateFileW(wide.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = data.empty() ||
                    (WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written,
                               nullptr) &&
                     written == data.size());
    CloseHandle(file);
    return ok;
}

constexpr size_t kMaxFileInput = 512ull * 1024 * 1024;

}  // namespace

int32_t mk_compress_file(const char* inputPath, const char* outputPath, int32_t kind,
                         int32_t level) {
    std::string input;
    if (!readFileBytes(inputPath, input, kMaxFileInput)) {
        mk_rt_set_last_error("cannot read the input file");
        return 0;
    }
    std::string packed;
    bool ok = false;
    if (kind == 0) ok = mkod_rt::deflateRawLevel(input, level, packed);
    else if (kind == 1) ok = mkod_rt::zlibCompressLevel(input, level, packed);
    else if (kind == 2) ok = mkod_rt::gzipCompressEx(input, std::string(), 0, level, packed);
    else {
        mk_rt_set_last_error("unknown compression kind (0 = raw deflate, 1 = zlib, 2 = gzip)");
        return 0;
    }
    if (!ok) {
        mk_rt_set_last_error("compression failed");
        return 0;
    }
    if (!writeFileBytes(outputPath, packed)) {
        mk_rt_set_last_error("cannot write the output file");
        return 0;
    }
    return 1;
}

int32_t mk_decompress_file(const char* inputPath, const char* outputPath, int32_t kind,
                           int64_t maxOutput) {
    std::string input;
    if (!readFileBytes(inputPath, input, kMaxFileInput)) {
        mk_rt_set_last_error("cannot read the input file");
        return 0;
    }
    const size_t limit = maxOutput > 0 ? static_cast<size_t>(maxOutput) : 0;
    std::string plain;
    bool ok = false;
    if (kind == 0) ok = mkod_rt::inflateRawLimited(input, limit, 0, plain);
    else if (kind == 1) ok = mkod_rt::zlibDecompressLimited(input, limit, 0, plain);
    else if (kind == 2) ok = mkod_rt::gzipDecompressLimited(input, limit, 0, plain);
    else {
        mk_rt_set_last_error("unknown compression kind (0 = raw deflate, 1 = zlib, 2 = gzip)");
        return 0;
    }
    if (!ok) {
        mk_rt_set_last_error("decompression failed: invalid data or output limit exceeded");
        return 0;
    }
    if (!writeFileBytes(outputPath, plain)) {
        mk_rt_set_last_error("cannot write the output file");
        return 0;
    }
    return 1;
}

}  // extern "C"

