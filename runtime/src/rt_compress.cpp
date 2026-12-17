// rt_compress.cpp - MKOD runtime: MSZIP compression (Windows Compression API)
// plus Base64 and hex codecs.
//
// The Windows Compression API (Cabinet.dll) ships with every Windows install, so
// programs get real LZ77/Huffman (MSZIP) compression without a third-party
// dependency. Base64/hex are implemented here so binary data can travel through
// text channels byte-exactly.
#include <windows.h>
#include <compressapi.h>

#include <cstdint>
#include <string>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

const char base64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int decodeBase64Char(char value) {
    if (value >= 'A' && value <= 'Z') return value - 'A';
    if (value >= 'a' && value <= 'z') return value - 'a' + 26;
    if (value >= '0' && value <= '9') return value - '0' + 52;
    if (value == '+') return 62;
    if (value == '/') return 63;
    if (value == '=') return -2;
    return -1;
}

std::string base64Encode(const std::string& input) {
    std::string out;
    out.reserve((input.size() + 2) / 3 * 4);
    size_t index = 0;
    while (index + 3 <= input.size()) {
        const uint32_t triple = (static_cast<uint8_t>(input[index]) << 16) |
                                (static_cast<uint8_t>(input[index + 1]) << 8) |
                                static_cast<uint8_t>(input[index + 2]);
        out.push_back(base64Alphabet[(triple >> 18) & 0x3Fu]);
        out.push_back(base64Alphabet[(triple >> 12) & 0x3Fu]);
        out.push_back(base64Alphabet[(triple >> 6) & 0x3Fu]);
        out.push_back(base64Alphabet[triple & 0x3Fu]);
        index += 3;
    }
    const size_t rest = input.size() - index;
    if (rest == 1) {
        const uint32_t value = static_cast<uint8_t>(input[index]) << 16;
        out.push_back(base64Alphabet[(value >> 18) & 0x3Fu]);
        out.push_back(base64Alphabet[(value >> 12) & 0x3Fu]);
        out += "==";
    } else if (rest == 2) {
        const uint32_t value = (static_cast<uint8_t>(input[index]) << 16) |
                               (static_cast<uint8_t>(input[index + 1]) << 8);
        out.push_back(base64Alphabet[(value >> 18) & 0x3Fu]);
        out.push_back(base64Alphabet[(value >> 12) & 0x3Fu]);
        out.push_back(base64Alphabet[(value >> 6) & 0x3Fu]);
        out.push_back('=');
    }
    return out;
}

bool base64Decode(const std::string& input, std::string& out) {
    out.clear();
    uint32_t buffer = 0;
    int bits = 0;
    for (const char value : input) {
        if (value == '\r' || value == '\n' || value == ' ' || value == '\t') continue;
        const int decoded = decodeBase64Char(value);
        if (decoded == -2) break;
        if (decoded < 0) return false;
        buffer = (buffer << 6) | static_cast<uint32_t>(decoded);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buffer >> bits) & 0xFFu));
        }
    }
    return true;
}

std::string hexEncode(const std::string& input) {
    const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(input.size() * 2);
    for (const char value : input) {
        const auto byte = static_cast<uint8_t>(value);
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 0x0F]);
    }
    return out;
}

bool hexDecode(const std::string& input, std::string& out) {
    out.clear();
    auto nibble = [](char value) -> int {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        return -1;
    };
    if (input.size() % 2 != 0) return false;
    for (size_t index = 0; index + 1 < input.size(); index += 2) {
        const int high = nibble(input[index]);
        const int low = nibble(input[index + 1]);
        if (high < 0 || low < 0) return false;
        out.push_back(static_cast<char>((high << 4) | low));
    }
    return true;
}

bool compressBytes(const std::string& input, std::string& out) {
    if (input.empty()) {
        out.clear();
        return true;
    }
    COMPRESSOR_HANDLE compressor = nullptr;
    if (CreateCompressor(COMPRESS_ALGORITHM_MSZIP, nullptr, &compressor) == FALSE) {
        mk_rt_set_last_error("CreateCompressor failed");
        return false;
    }
    SIZE_T bound = 0;
    Compress(compressor, input.data(), input.size(), nullptr, 0, &bound);
    std::vector<char> buffer(bound > 0 ? bound + 1024 : input.size() * 2 + 1024);
    SIZE_T written = 0;
    bool ok = false;
    for (int attempt = 0; attempt < 5 && !ok; ++attempt) {
        if (Compress(compressor, input.data(), input.size(), buffer.data(), buffer.size(),
                     &written) != FALSE) {
            ok = true;
            break;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) break;
        buffer.resize(buffer.size() * 2 + 1024);
    }
    CloseCompressor(compressor);
    if (!ok) {
        mk_rt_set_last_error("MSZIP compression failed");
        return false;
    }
    out.assign(buffer.data(), written);
    return true;
}

bool decompressBytes(const std::string& input, std::string& out) {
    if (input.empty()) {
        out.clear();
        return true;
    }
    DECOMPRESSOR_HANDLE decompressor = nullptr;
    if (CreateDecompressor(COMPRESS_ALGORITHM_MSZIP, nullptr, &decompressor) == FALSE) {
        mk_rt_set_last_error("CreateDecompressor failed");
        return false;
    }
    SIZE_T size = 0;
    Decompress(decompressor, input.data(), input.size(), nullptr, 0, &size);
    std::vector<char> buffer(size > 0 ? size + 1024 : input.size() * 4 + 1024);
    SIZE_T written = 0;
    bool ok = false;
    for (int attempt = 0; attempt < 6 && !ok; ++attempt) {
        if (Decompress(decompressor, input.data(), input.size(), buffer.data(), buffer.size(),
                       &written) != FALSE) {
            ok = true;
            break;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) break;
        buffer.resize(buffer.size() * 2 + 1024);
    }
    CloseDecompressor(decompressor);
    if (!ok) {
        mk_rt_set_last_error("MSZIP decompression failed");
        return false;
    }
    out.assign(buffer.data(), written);
    return true;
}

}  // namespace

extern "C" {

int32_t mk_b64_encode(const void* data, int64_t length, void* out_text) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data),
                            static_cast<size_t>(length));
    if (out_text != nullptr) *static_cast<std::string*>(out_text) = base64Encode(input);
    return 1;
}

int32_t mk_b64_decode(const char* text, void* out_bytes) {
    if (text == nullptr) return 0;
    std::string decoded;
    if (!base64Decode(text, decoded)) return 0;
    if (out_bytes != nullptr) *static_cast<std::string*>(out_bytes) = decoded;
    return 1;
}

int32_t mk_hex_encode(const void* data, int64_t length, void* out_text) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data),
                            static_cast<size_t>(length));
    if (out_text != nullptr) *static_cast<std::string*>(out_text) = hexEncode(input);
    return 1;
}

int32_t mk_hex_decode(const char* text, void* out_bytes) {
    if (text == nullptr) return 0;
    std::string decoded;
    if (!hexDecode(text, decoded)) return 0;
    if (out_bytes != nullptr) *static_cast<std::string*>(out_bytes) = decoded;
    return 1;
}

// MSZIP-compresses the bytes and returns them as a Base64 string.
int32_t mk_zip_pack(const void* data, int64_t length, void* out_base64) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data),
                            static_cast<size_t>(length));
    std::string compressed;
    if (!compressBytes(input, compressed)) return 0;
    if (out_base64 != nullptr) *static_cast<std::string*>(out_base64) =
        base64Encode(compressed);
    return 1;
}

int32_t mk_zip_unpack(const char* text, void* out_bytes) {
    if (text == nullptr) return 0;
    std::string compressed;
    if (!base64Decode(text, compressed)) {
        mk_rt_set_last_error("invalid Base64 payload");
        return 0;
    }
    std::string plain;
    if (!decompressBytes(compressed, plain)) return 0;
    if (out_bytes != nullptr) *static_cast<std::string*>(out_bytes) = plain;
    return 1;
}

int32_t mk_zip_pack_bytes(const void* data, int64_t length, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data),
                            static_cast<size_t>(length));
    std::string compressed;
    if (!compressBytes(input, compressed)) return 0;
    if (out_bytes != nullptr) *static_cast<std::string*>(out_bytes) = compressed;
    return 1;
}

int32_t mk_zip_unpack_bytes(const void* data, int64_t length, void* out_bytes) {
    if (length < 0 || (data == nullptr && length > 0)) return 0;
    const std::string input(static_cast<const char*>(data),
                            static_cast<size_t>(length));
    std::string plain;
    if (!decompressBytes(input, plain)) return 0;
    if (out_bytes != nullptr) *static_cast<std::string*>(out_bytes) = plain;
    return 1;
}

}  // extern "C"