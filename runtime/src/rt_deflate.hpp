// rt_deflate.hpp - internal MKOD runtime helpers for DEFLATE (RFC 1951),
// zlib (RFC 1950) and gzip (RFC 1952). Shared by rt_deflate.cpp (std.compress),
// rt_p2.cpp (ZIP method 8) and the external C API.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace mkod_rt {

// Raw DEFLATE (no zlib/gzip wrapper). The encoder is a greedy LZ77 matcher
// with fixed Huffman codes; the decoder supports stored, fixed and dynamic
// blocks and runs iteratively with a hard output limit.
bool deflateRaw(const std::string& input, std::string& out);
bool inflateRaw(const std::string& input, size_t maxOutput, std::string& out);

uint32_t crc32Bytes(const std::string& data);
uint32_t adler32Bytes(const std::string& data);

bool zlibCompress(const std::string& input, std::string& out);
bool zlibDecompress(const std::string& input, size_t maxOutput, std::string& out);
bool gzipCompress(const std::string& input, std::string& out);
bool gzipDecompress(const std::string& input, size_t maxOutput, std::string& out);

}  // namespace mkod_rt
