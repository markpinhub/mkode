// rt_deflate.hpp - internal MKOD runtime helpers for DEFLATE (RFC 1951),
// zlib (RFC 1950) and gzip (RFC 1952). Shared by rt_deflate.cpp (std.compress),
// rt_zip.cpp (ZIP method 8) and the external C API.
//
// MKOD 1.0.3 adds compression levels 0-9 (0 = stored, 1 = fastest, 9 = best,
// default 6), lazy LZ77 matching and dynamic Huffman blocks, plus a
// decompression-ratio guard that complements the explicit output size limit.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace mkod_rt {

// Raw DEFLATE (no zlib/gzip wrapper), level 6.
bool deflateRaw(const std::string& input, std::string& out);
// Raw DEFLATE with an explicit level: 0 stored, 1..9 compressed (default 6).
bool deflateRawLevel(const std::string& input, int level, std::string& out);

// Decoders. `maxOutput` is the hard output limit (0 = 64 MiB); `maxRatio` caps
// output/input (0 = the configured default, see deflateMaxRatio()).
bool inflateRaw(const std::string& input, size_t maxOutput, std::string& out);
bool inflateRawLimited(const std::string& input, size_t maxOutput, size_t maxRatio,
                       std::string& out);

uint32_t crc32Bytes(const std::string& data);
uint32_t adler32Bytes(const std::string& data);

bool zlibCompress(const std::string& input, std::string& out);
bool zlibCompressLevel(const std::string& input, int level, std::string& out);
bool zlibDecompress(const std::string& input, size_t maxOutput, std::string& out);
bool zlibDecompressLimited(const std::string& input, size_t maxOutput, size_t maxRatio,
                           std::string& out);

bool gzipCompress(const std::string& input, std::string& out);
// gzip with the optional original file name (FNAME) and mtime header fields.
bool gzipCompressEx(const std::string& input, const std::string& name, uint32_t mtime,
                    int level, std::string& out);
bool gzipDecompress(const std::string& input, size_t maxOutput, std::string& out);
bool gzipDecompressLimited(const std::string& input, size_t maxOutput, size_t maxRatio,
                           std::string& out);

// Default decompression ratio guard (output/input). 0 disables it.
void deflateSetMaxRatio(size_t ratio);
size_t deflateMaxRatio();

}  // namespace mkod_rt
