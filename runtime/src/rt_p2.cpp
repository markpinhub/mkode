// rt_p2.cpp - runtime backing for the MKOD 1.0.2 P2 standard library modules:
// terminal, encoding, crypto, XML, regex, ZIP, dialogs, clipboard, registry.
#include <windows.h>
#include <bcrypt.h>
#include <commdlg.h>
#include <shlobj.h>

#include "rt_deflate.hpp"
#include "rt_regex.hpp"

extern "C" void mk_rt_set_last_error(const char* message);

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <regex>
#include <string>
#include <vector>

namespace {

std::wstring utf8ToWide(const char* text, int64_t length = -1) {
    if (text == nullptr) return std::wstring();
    if (length < 0) length = static_cast<int64_t>(std::strlen(text));
    if (length == 0) return std::wstring();
    const int count = MultiByteToWideChar(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0);
    if (count <= 0) return std::wstring();
    std::wstring wide(static_cast<size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, static_cast<int>(length), wide.data(), count);
    return wide;
}

std::string wideToUtf8(const wchar_t* text, int length = -1) {
    if (text == nullptr) return std::string();
    if (length < 0) length = static_cast<int>(wcslen(text));
    if (length == 0) return std::string();
    const int count = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
    if (count <= 0) return std::string();
    std::string out(static_cast<size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, length, out.data(), count, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(const std::string& text) { return utf8ToWide(text.data(), static_cast<int64_t>(text.size())); }
std::string wideToUtf8(const std::wstring& text) { return wideToUtf8(text.data(), static_cast<int>(text.size())); }

std::string& strOut(void* out) {
    static std::string fallback;
    if (out == nullptr) return fallback;
    return *static_cast<std::string*>(out);
}

// ---------------------------------------------------------------------------
// CRC-32 (ZIP polynomial 0xEDB88320)
// ---------------------------------------------------------------------------
uint32_t crc32Update(uint32_t crc, const unsigned char* data, size_t length) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }
    for (size_t i = 0; i < length; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc;
}
uint32_t crc32Of(const std::string& data) {
    return crc32Update(0xFFFFFFFFu, reinterpret_cast<const unsigned char*>(data.data()), data.size()) ^ 0xFFFFFFFFu;
}

void appendU16(std::string& out, uint16_t v) {
    out.push_back(static_cast<char>(v & 0xFF));
    out.push_back(static_cast<char>((v >> 8) & 0xFF));
}
void appendU32(std::string& out, uint32_t v) {
    out.push_back(static_cast<char>(v & 0xFF));
    out.push_back(static_cast<char>((v >> 8) & 0xFF));
    out.push_back(static_cast<char>((v >> 16) & 0xFF));
    out.push_back(static_cast<char>((v >> 24) & 0xFF));
}
uint16_t readU16(const std::string& data, size_t offset) {
    if (offset + 2 > data.size()) return 0;
    return static_cast<uint16_t>(static_cast<unsigned char>(data[offset]) |
                                 (static_cast<unsigned char>(data[offset + 1]) << 8));
}
uint32_t readU32(const std::string& data, size_t offset) {
    if (offset + 4 > data.size()) return 0;
    return static_cast<uint32_t>(static_cast<unsigned char>(data[offset])) |
           (static_cast<uint32_t>(static_cast<unsigned char>(data[offset + 1])) << 8) |
           (static_cast<uint32_t>(static_cast<unsigned char>(data[offset + 2])) << 16) |
           (static_cast<uint32_t>(static_cast<unsigned char>(data[offset + 3])) << 24);
}
bool writeWholeFile(const std::string& path, const std::string& data) {
    std::wstring wide = utf8ToWide(path);
    HANDLE file = CreateFileW(wide.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = true;
    if (!data.empty()) {
        ok = WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) != 0 &&
             written == data.size();
    }
    CloseHandle(file);
    return ok;
}
bool readWholeFile(const std::string& path, std::string& data) {
    std::wstring wide = utf8ToWide(path);
    HANDLE file = CreateFileW(wide.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 512ll * 1024 * 1024) {
        CloseHandle(file);
        return false;
    }
    data.resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    bool ok = data.empty() || (ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &read, nullptr) != 0);
    CloseHandle(file);
    return ok;
}

}  // namespace

extern "C" {

// ---------------------------------------------------------------------------
// std.term
// ---------------------------------------------------------------------------
int32_t mk_term_enable_vt() {
    HANDLE handle = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE || !GetConsoleMode(handle, &mode)) return 0;
    if ((mode & 0x0004) != 0) return 1;
    return SetConsoleMode(handle, mode | 0x0004) ? 1 : 0;
}
int32_t mk_term_cols() {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) return 80;
    const int cols = info.srWindow.Right - info.srWindow.Left + 1;
    return cols > 0 ? cols : 80;
}
int32_t mk_term_rows() {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) return 25;
    const int rows = info.srWindow.Bottom - info.srWindow.Top + 1;
    return rows > 0 ? rows : 25;
}

// ---------------------------------------------------------------------------
// std.encoding
// ---------------------------------------------------------------------------
int32_t mk_enc_utf8_to_utf16(const char* text, int64_t length, void* outVec) {
    if (outVec == nullptr) return 0;
    auto& out = *static_cast<std::vector<uint16_t>*>(outVec);
    out.clear();
    if (text == nullptr || length <= 0) return 1;
    const int count = MultiByteToWideChar(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0);
    if (count <= 0) return 0;
    std::wstring wide(static_cast<size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, static_cast<int>(length), wide.data(), count);
    out.reserve(wide.size());
    for (wchar_t c : wide) out.push_back(static_cast<uint16_t>(c));
    return 1;
}

int32_t mk_enc_utf16_to_utf8(const void* vec, void* outStr) {
    if (outStr == nullptr) return 0;
    const auto* data = static_cast<const std::vector<uint16_t>*>(vec);
    if (data == nullptr || data->empty()) { strOut(outStr).clear(); return 1; }
    std::wstring wide(data->begin(), data->end());
    const int count = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (count <= 0) return 0;
    std::string text(static_cast<size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), text.data(),
                        count, nullptr, nullptr);
    strOut(outStr) = std::move(text);
    return 1;
}

int32_t mk_enc_cp1251_to_utf8(const char* data, int64_t length, void* outStr) {
    if (outStr == nullptr) return 0;
    if (data == nullptr || length <= 0) { strOut(outStr).clear(); return 1; }
    const int wideCount = MultiByteToWideChar(1251, 0, data, static_cast<int>(length), nullptr, 0);
    if (wideCount <= 0) return 0;
    std::wstring wide(static_cast<size_t>(wideCount), L'\0');
    MultiByteToWideChar(1251, 0, data, static_cast<int>(length), wide.data(), wideCount);
    strOut(outStr) = wideToUtf8(wide);
    return 1;
}

int32_t mk_enc_utf8_to_cp1251(const char* text, int64_t length, void* outStr) {
    if (outStr == nullptr) return 0;
    if (text == nullptr || length <= 0) { strOut(outStr).clear(); return 1; }
    const int wideCount = MultiByteToWideChar(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0);
    if (wideCount <= 0) return 0;
    std::wstring wide(static_cast<size_t>(wideCount), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, static_cast<int>(length), wide.data(), wideCount);
    const int outCount = WideCharToMultiByte(1251, 0, wide.data(), wideCount, nullptr, 0, nullptr, nullptr);
    if (outCount <= 0) return 0;
    std::string out(static_cast<size_t>(outCount), '\0');
    WideCharToMultiByte(1251, 0, wide.data(), wideCount, out.data(), outCount, nullptr, nullptr);
    strOut(outStr) = std::move(out);
    return 1;
}

}  // extern "C"

namespace {

std::string hexOf(const unsigned char* data, size_t size) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 0x0F]);
    }
    return out;
}

bool bcryptHash(const wchar_t* algorithm, const void* data, size_t length, bool hmac,
                const void* key, size_t keyLength, std::string& outHex) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    const ULONG flags = hmac ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0;
    if (BCryptOpenAlgorithmProvider(&alg, algorithm, nullptr, flags) < 0) return false;
    DWORD digestLength = 0;
    DWORD written = 0;
    if (BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&digestLength),
                          sizeof(digestLength), &written, 0) < 0 || digestLength == 0 || digestLength > 64) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return false;
    }
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = false;
    if (BCryptCreateHash(alg, &hash, nullptr, 0,
                         hmac ? static_cast<PUCHAR>(const_cast<void*>(key)) : nullptr,
                         hmac ? static_cast<ULONG>(keyLength) : 0, 0) >= 0) {
        unsigned char digest[64];
        if (BCryptHashData(hash, static_cast<PUCHAR>(const_cast<void*>(data)),
                           static_cast<ULONG>(length), 0) >= 0 &&
            BCryptFinishHash(hash, digest, digestLength, 0) >= 0) {
            outHex = hexOf(digest, digestLength);
            ok = true;
        }
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool bcryptPbkdf2(const void* password, size_t passwordLength, const void* salt, size_t saltLength,
                  uint32_t iterations, size_t length, std::string& outHex) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                    BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0) return false;
    if (length == 0 || length > 1024) { BCryptCloseAlgorithmProvider(alg, 0); return false; }
    std::vector<unsigned char> derived(length, 0);
    const NTSTATUS status = BCryptDeriveKeyPBKDF2(
        alg, static_cast<PUCHAR>(const_cast<void*>(password)), static_cast<ULONG>(passwordLength),
        static_cast<PUCHAR>(const_cast<void*>(salt)), static_cast<ULONG>(saltLength),
        static_cast<ULONGLONG>(iterations), derived.data(), static_cast<ULONG>(length), 0);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (status < 0) return false;
    outHex = hexOf(derived.data(), derived.size());
    return true;
}

}  // namespace

extern "C" {

int32_t mk_crypto_sha1(const char* data, int64_t length, void* outHex) {
    if (outHex == nullptr || data == nullptr) return 0;
    const size_t size = length < 0 ? std::strlen(data) : static_cast<size_t>(length);
    std::string dig;
    if (!bcryptHash(BCRYPT_SHA1_ALGORITHM, data, size, false, nullptr, 0, dig)) return 0;
    strOut(outHex) = std::move(dig);
    return 1;
}
int32_t mk_crypto_sha256(const char* data, int64_t length, void* outHex) {
    if (outHex == nullptr || data == nullptr) return 0;
    const size_t size = length < 0 ? std::strlen(data) : static_cast<size_t>(length);
    std::string dig;
    if (!bcryptHash(BCRYPT_SHA256_ALGORITHM, data, size, false, nullptr, 0, dig)) return 0;
    strOut(outHex) = std::move(dig);
    return 1;
}
int32_t mk_crypto_sha512(const char* data, int64_t length, void* outHex) {
    if (outHex == nullptr || data == nullptr) return 0;
    const size_t size = length < 0 ? std::strlen(data) : static_cast<size_t>(length);
    std::string dig;
    if (!bcryptHash(BCRYPT_SHA512_ALGORITHM, data, size, false, nullptr, 0, dig)) return 0;
    strOut(outHex) = std::move(dig);
    return 1;
}
int32_t mk_crypto_hmac_sha256(const char* key, int64_t keyLength, const char* data, int64_t dataLength, void* outHex) {
    if (outHex == nullptr || key == nullptr || data == nullptr) return 0;
    const size_t klen = keyLength < 0 ? std::strlen(key) : static_cast<size_t>(keyLength);
    const size_t dlen = dataLength < 0 ? std::strlen(data) : static_cast<size_t>(dataLength);
    std::string dig;
    if (!bcryptHash(BCRYPT_SHA256_ALGORITHM, data, dlen, true, key, klen, dig)) return 0;
    strOut(outHex) = std::move(dig);
    return 1;
}
int32_t mk_crypto_hmac_sha512(const char* key, int64_t keyLength, const char* data, int64_t dataLength, void* outHex) {
    if (outHex == nullptr || key == nullptr || data == nullptr) return 0;
    const size_t klen = keyLength < 0 ? std::strlen(key) : static_cast<size_t>(keyLength);
    const size_t dlen = dataLength < 0 ? std::strlen(data) : static_cast<size_t>(dataLength);
    std::string dig;
    if (!bcryptHash(BCRYPT_SHA512_ALGORITHM, data, dlen, true, key, klen, dig)) return 0;
    strOut(outHex) = std::move(dig);
    return 1;
}
int32_t mk_crypto_pbkdf2_sha256(const char* password, int64_t passwordLength, const char* salt, int64_t saltLength,
                                int32_t iterations, int32_t length, void* outHex) {
    if (outHex == nullptr || password == nullptr || salt == nullptr || iterations <= 0 || length <= 0) return 0;
    const size_t plen = passwordLength < 0 ? std::strlen(password) : static_cast<size_t>(passwordLength);
    const size_t slen = saltLength < 0 ? std::strlen(salt) : static_cast<size_t>(saltLength);
    std::string dig;
    if (!bcryptPbkdf2(password, plen, salt, slen, static_cast<uint32_t>(iterations),
                      static_cast<size_t>(length), dig)) return 0;
    strOut(outHex) = std::move(dig);
    return 1;
}
int32_t mk_crypto_constant_time_eq(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) return 0;
    const size_t la = std::strlen(a), lb = std::strlen(b);
    if (la != lb) return 0;
    unsigned char diff = 0;
    for (size_t i = 0; i < la; ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0 ? 1 : 0;
}

}  // extern "C"

namespace {

struct XmlNode {
    std::string name;
    std::string text;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::vector<XmlNode*> children;
    ~XmlNode() { for (XmlNode* child : children) delete child; }
};

std::string decodeXmlEntities(const std::string& raw) {
    std::string out;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] != '&') { out.push_back(raw[i]); continue; }
        const size_t semi = raw.find(';', i + 1);
        if (semi == std::string::npos) { out.push_back('&'); continue; }
        const std::string ent = raw.substr(i + 1, semi - i - 1);
        bool handled = true;
        if (ent == "amp") out.push_back('&');
        else if (ent == "lt") out.push_back('<');
        else if (ent == "gt") out.push_back('>');
        else if (ent == "quot") out.push_back('"');
        else if (ent == "apos") out.push_back('\'');
        else if (!ent.empty() && ent[0] == '#') {
            unsigned long code = 0;
            if (ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X')) code = std::strtoul(ent.c_str() + 2, nullptr, 16);
            else code = std::strtoul(ent.c_str() + 1, nullptr, 10);
            if (code <= 0x7F) out.push_back(static_cast<char>(code));
            else if (code <= 0x7FF) {
                out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
            } else if (code <= 0xFFFF) {
                out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
            } else {
                out.push_back(static_cast<char>(0xF0 | (code >> 18)));
                out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
            }
        } else handled = false;
        if (!handled) { out.push_back('&'); continue; }
        i = semi;
    }
    return out;
}

class XmlParser {
public:
    explicit XmlParser(const std::string& text) : s_(text) {}
    XmlNode* parse() {
        if (s_.size() >= 3 && static_cast<unsigned char>(s_[0]) == 0xEF) pos_ = 3;
        skipMisc();
        if (pos_ >= s_.size() || s_[pos_] != '<') return nullptr;
        return parseElement();
    }
private:
    bool startsWith(const char* text) const {
        const size_t len = std::strlen(text);
        return pos_ + len <= s_.size() && s_.compare(pos_, len, text) == 0;
    }
    void skipWs() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_])) != 0) ++pos_;
    }
    void skipMisc() {
        for (;;) {
            skipWs();
            if (startsWith("<?")) {
                const size_t end = s_.find("?>", pos_ + 2);
                if (end == std::string::npos) { pos_ = s_.size(); return; }
                pos_ = end + 2; continue;
            }
            if (startsWith("<!--")) {
                const size_t end = s_.find("-->", pos_ + 4);
                if (end == std::string::npos) { pos_ = s_.size(); return; }
                pos_ = end + 3; continue;
            }
            if (startsWith("<!")) {
                const size_t end = s_.find('>', pos_ + 2);
                if (end == std::string::npos) { pos_ = s_.size(); return; }
                pos_ = end + 1; continue;
            }
            break;
        }
    }
    std::string parseName() {
        const size_t start = pos_;
        while (pos_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[pos_]);
            if (std::isalnum(c) != 0 || c == '_' || c == ':' || c == '-' || c == '.') ++pos_;
            else break;
        }
        return s_.substr(start, pos_ - start);
    }
    XmlNode* parseElement() {
        if (pos_ >= s_.size() || s_[pos_] != '<') return nullptr;
        ++pos_;
        std::string name = parseName();
        if (name.empty()) return nullptr;
        auto* node = new XmlNode();
        node->name = name;
        for (;;) {
            skipWs();
            if (startsWith("/>")) { pos_ += 2; return node; }
            if (pos_ < s_.size() && s_[pos_] == '>') { ++pos_; break; }
            std::string attrName = parseName();
            if (attrName.empty()) { delete node; return nullptr; }
            skipWs();
            if (pos_ >= s_.size() || s_[pos_] != '=') { delete node; return nullptr; }
            ++pos_; skipWs();
            if (pos_ >= s_.size() || (s_[pos_] != '"' && s_[pos_] != '\'')) { delete node; return nullptr; }
            const char quote = s_[pos_++];
            const size_t end = s_.find(quote, pos_);
            if (end == std::string::npos) { delete node; return nullptr; }
            node->attrs.emplace_back(attrName, decodeXmlEntities(s_.substr(pos_, end - pos_)));
            pos_ = end + 1;
        }
        for (;;) {
            if (pos_ >= s_.size()) { delete node; return nullptr; }
            if (startsWith("</")) {
                pos_ += 2;
                std::string closeName = parseName();
                skipWs();
                if (closeName != node->name || pos_ >= s_.size() || s_[pos_] != '>') {
                    delete node; return nullptr;
                }
                ++pos_;
                return node;
            }
            if (startsWith("<!--")) {
                const size_t end = s_.find("-->", pos_ + 4);
                if (end == std::string::npos) { delete node; return nullptr; }
                pos_ = end + 3; continue;
            }
            if (startsWith("<![CDATA[")) {
                const size_t end = s_.find("]]>", pos_ + 9);
                if (end == std::string::npos) { delete node; return nullptr; }
                node->text += s_.substr(pos_ + 9, end - pos_ - 9);
                pos_ = end + 3; continue;
            }
            if (s_[pos_] == '<') {
                XmlNode* child = parseElement();
                if (child == nullptr) { delete node; return nullptr; }
                node->children.push_back(child);
                continue;
            }
            const size_t next = s_.find('<', pos_);
            const size_t end = next == std::string::npos ? s_.size() : next;
            node->text += decodeXmlEntities(s_.substr(pos_, end - pos_));
            pos_ = end;
        }
    }
    const std::string& s_;
    size_t pos_ = 0;
};

XmlNode* findXmlNode(XmlNode* node, const std::string& name) {
    if (node == nullptr) return nullptr;
    if (node->name == name) return node;
    for (XmlNode* child : node->children) {
        XmlNode* found = findXmlNode(child, name);
        if (found != nullptr) return found;
    }
    return nullptr;
}

}  // namespace

extern "C" {

void* mk_xml_parse(const char* text, int64_t length) {
    if (text == nullptr) return nullptr;
    std::string source = length < 0 ? std::string(text) : std::string(text, static_cast<size_t>(length));
    XmlParser parser(source);
    return parser.parse();
}
void mk_xml_free(void* node) { delete static_cast<XmlNode*>(node); }
int32_t mk_xml_valid(void* node) { return node != nullptr ? 1 : 0; }
void mk_xml_tag(void* node, void* outStr) {
    auto* n = static_cast<const XmlNode*>(node);
    strOut(outStr) = n == nullptr ? std::string() : n->name;
}
void mk_xml_text(void* node, void* outStr) {
    auto* n = static_cast<const XmlNode*>(node);
    strOut(outStr) = n == nullptr ? std::string() : n->text;
}
int32_t mk_xml_child_count(void* node) {
    auto* n = static_cast<const XmlNode*>(node);
    return n == nullptr ? 0 : static_cast<int32_t>(n->children.size());
}
void* mk_xml_child(void* node, int32_t index) {
    auto* n = static_cast<XmlNode*>(node);
    if (n == nullptr || index < 0 || static_cast<size_t>(index) >= n->children.size()) return nullptr;
    return n->children[static_cast<size_t>(index)];
}
int32_t mk_xml_attr_count(void* node) {
    auto* n = static_cast<const XmlNode*>(node);
    return n == nullptr ? 0 : static_cast<int32_t>(n->attrs.size());
}
void mk_xml_attr_name(void* node, int32_t index, void* outStr) {
    auto* n = static_cast<const XmlNode*>(node);
    if (n == nullptr || index < 0 || static_cast<size_t>(index) >= n->attrs.size()) {
        strOut(outStr).clear();
        return;
    }
    strOut(outStr) = n->attrs[static_cast<size_t>(index)].first;
}
void mk_xml_attr_value(void* node, int32_t index, void* outStr) {
    auto* n = static_cast<const XmlNode*>(node);
    if (n == nullptr || index < 0 || static_cast<size_t>(index) >= n->attrs.size()) {
        strOut(outStr).clear();
        return;
    }
    strOut(outStr) = n->attrs[static_cast<size_t>(index)].second;
}
int32_t mk_xml_attr(void* node, const char* name, void* outStr) {
    auto* n = static_cast<const XmlNode*>(node);
    if (n == nullptr || name == nullptr) return 0;
    for (const auto& attr : n->attrs) {
        if (attr.first == name) { strOut(outStr) = attr.second; return 1; }
    }
    strOut(outStr).clear();
    return 0;
}
void* mk_xml_find(void* node, const char* name) {
    if (node == nullptr || name == nullptr) return nullptr;
    return findXmlNode(static_cast<XmlNode*>(node), name);
}

int32_t mk_regex_valid(const char* pattern) {
    if (pattern == nullptr) return 0;
    mkod_rt::RegexProgram* program = mkod_rt::regexCompile(pattern);
    const bool ok = mkod_rt::regexValid(program);
    mkod_rt::regexFree(program);
    return ok ? 1 : 0;
}
int32_t mk_regex_matches(const char* pattern, const char* text) {
    if (pattern == nullptr || text == nullptr) return 0;
    mkod_rt::RegexProgram* program = mkod_rt::regexCompile(pattern);
    mkod_rt::RegexMatch match;
    const bool ok = mkod_rt::regexMatchFull(program, text, match);
    mkod_rt::regexFree(program);
    return ok ? 1 : 0;
}
int32_t mk_regex_contains(const char* pattern, const char* text) {
    if (pattern == nullptr || text == nullptr) return 0;
    mkod_rt::RegexProgram* program = mkod_rt::regexCompile(pattern);
    mkod_rt::RegexMatch match;
    const int found = mkod_rt::regexSearch(program, text, 0, match);
    mkod_rt::regexFree(program);
    return found >= 0 ? 1 : 0;
}
int32_t mk_regex_find(const char* pattern, const char* text) {
    if (pattern == nullptr || text == nullptr) return -1;
    mkod_rt::RegexProgram* program = mkod_rt::regexCompile(pattern);
    mkod_rt::RegexMatch match;
    const int found = mkod_rt::regexSearch(program, text, 0, match);
    mkod_rt::regexFree(program);
    return found;
}
int32_t mk_regex_find_from(const char* pattern, const char* text, int32_t from) {
    if (pattern == nullptr || text == nullptr) return -1;
    const std::string source(text);
    if (from < 0) from = 0;
    if (from > static_cast<int32_t>(source.size())) return -1;
    mkod_rt::RegexProgram* program = mkod_rt::regexCompile(pattern);
    mkod_rt::RegexMatch match;
    const int found = mkod_rt::regexSearch(program, source, static_cast<size_t>(from), match);
    mkod_rt::regexFree(program);
    return found;
}
int32_t mk_regex_find_all(const char* pattern, const char* text, void* outNames) {
    if (outNames == nullptr) return 0;
    auto& out = *static_cast<std::vector<std::string>*>(outNames);
    out.clear();
    if (pattern == nullptr || text == nullptr) return 0;
    mkod_rt::RegexProgram* program = mkod_rt::regexCompile(pattern);
    mkod_rt::regexFindAll(program, text, out);
    mkod_rt::regexFree(program);
    return static_cast<int32_t>(out.size());
}
int32_t mk_regex_split(const char* pattern, const char* text, void* outNames) {
    if (outNames == nullptr) return 0;
    auto& out = *static_cast<std::vector<std::string>*>(outNames);
    out.clear();
    if (pattern == nullptr || text == nullptr) return 0;
    mkod_rt::RegexProgram* program = mkod_rt::regexCompile(pattern);
    mkod_rt::regexSplit(program, text, out);
    mkod_rt::regexFree(program);
    return static_cast<int32_t>(out.size());
}
int32_t mk_regex_replace(const char* pattern, const char* text, const char* replacement, int32_t all, void* outText) {
    if (outText == nullptr) return 0;
    std::string result = text == nullptr ? std::string() : std::string(text);
    if (pattern == nullptr || text == nullptr || replacement == nullptr) {
        strOut(outText) = std::move(result);
        return 1;
    }
    mkod_rt::RegexProgram* program = mkod_rt::regexCompile(pattern);
    std::string replaced;
    mkod_rt::regexReplace(program, text, replacement, all != 0, replaced);
    mkod_rt::regexFree(program);
    strOut(outText) = std::move(replaced);
    return 1;
}

// --- compiled patterns and step limit (MKOD 1.0.2) ---------------------------
void* mk_regex_compile(const char* pattern) {
    if (pattern == nullptr) return nullptr;
    return mkod_rt::regexCompile(pattern);
}
void mk_regex_free(void* handle) {
    if (handle != nullptr) mkod_rt::regexFree(static_cast<mkod_rt::RegexProgram*>(handle));
}
int32_t mk_regex_ok(void* handle) {
    return mkod_rt::regexValid(static_cast<const mkod_rt::RegexProgram*>(handle)) ? 1 : 0;
}
int32_t mk_regex_error_text(void* handle, void* outText) {
    auto* program = static_cast<const mkod_rt::RegexProgram*>(handle);
    strOut(outText) = mkod_rt::regexError(program);
    return strOut(outText).empty() ? 0 : 1;
}
int32_t mk_regex_error_pos(void* handle) {
    auto* program = static_cast<const mkod_rt::RegexProgram*>(handle);
    return program == nullptr ? -1 : mkod_rt::regexErrorPos(program);
}
int32_t mk_regex_group_count(void* handle) {
    auto* program = static_cast<const mkod_rt::RegexProgram*>(handle);
    return program == nullptr ? 0 : mkod_rt::regexGroupCount(program);
}
int32_t mk_regex_find_at(void* handle, const char* text, int32_t start, void* outMatch) {
    auto* program = static_cast<const mkod_rt::RegexProgram*>(handle);
    if (program == nullptr || text == nullptr) {
        strOut(outMatch).clear();
        return -1;
    }
    const std::string source(text);
    const size_t from = start < 0 ? 0 : static_cast<size_t>(start);
    mkod_rt::RegexMatch match;
    const int found = mkod_rt::regexSearch(program, source, from, match);
    if (found < 0) {
        strOut(outMatch).clear();
        return -1;
    }
    strOut(outMatch) = source.substr(static_cast<size_t>(found), match.end - static_cast<size_t>(found));
    return found;
}
int32_t mk_regex_match_full(void* handle, const char* text) {
    auto* program = static_cast<const mkod_rt::RegexProgram*>(handle);
    if (program == nullptr || text == nullptr) return 0;
    mkod_rt::RegexMatch match;
    return mkod_rt::regexMatchFull(program, text, match) ? 1 : 0;
}
int32_t mk_regex_groups(void* handle, const char* text, int32_t start, void* outNames) {
    if (outNames == nullptr) return 0;
    auto& out = *static_cast<std::vector<std::string>*>(outNames);
    out.clear();
    auto* program = static_cast<const mkod_rt::RegexProgram*>(handle);
    if (program == nullptr || text == nullptr) return 0;
    const std::string source(text);
    const size_t from = start < 0 ? 0 : static_cast<size_t>(start);
    mkod_rt::RegexMatch match;
    const int found = mkod_rt::regexSearch(program, source, from, match);
    if (found < 0) return 0;
    const int groups = mkod_rt::regexGroupCount(program);
    for (int g = 0; g <= groups; ++g) {
        const size_t base = static_cast<size_t>(g) * 2;
        if (base + 1 >= match.groups.size()) {
            out.emplace_back();
            continue;
        }
        const int gs = match.groups[base];
        const int ge = match.groups[base + 1];
        if (gs < 0 || ge < gs) {
            out.emplace_back();
        } else {
            out.push_back(source.substr(static_cast<size_t>(gs), static_cast<size_t>(ge - gs)));
        }
    }
    return static_cast<int32_t>(out.size());
}
void mk_regex_step_limit(int64_t steps) { mkod_rt::regexSetStepLimit(steps); }
void mk_regex_reset_step_limit() { mkod_rt::regexResetStepLimit(); }
int64_t mk_regex_get_step_limit() { return mkod_rt::regexStepLimit(); }

}  // extern "C"

namespace {

struct ZipWriterEntry {
    std::string name;
    std::string data;      // payload as stored in the archive (raw or deflated)
    std::string original;  // uncompressed data, kept only while the archive is open
    uint32_t crc = 0;
    uint32_t offset = 0;
    uint32_t size = 0;        // uncompressed size
    uint32_t compSize = 0;    // stored payload size
    uint16_t method = 0;      // 0 = stored, 8 = deflate
};
struct ZipWriterHandle {
    std::string path;
    std::vector<ZipWriterEntry> entries;
};
struct ZipEntryInfo {
    std::string name;
    uint16_t method = 0;
    uint32_t crc = 0;
    uint32_t compSize = 0;
    uint32_t uncompSize = 0;
    uint32_t localOffset = 0;
};

// Zip-bomb protection. Limits are configurable from std.zip and apply to every
// entry read or extracted. The defaults allow a 64 MiB entry and a 200:1 ratio.
struct ZipLimits {
    size_t maxEntrySize = 64ull * 1024 * 1024;
    size_t maxRatio = 200;
};
ZipLimits zipLimits;

bool zipEntryWithinLimits(const ZipEntryInfo& info, std::string& error) {
    if (info.method != 0 && info.method != 8) {
        error = "unsupported compression method";
        return false;
    }
    if (info.uncompSize > zipLimits.maxEntrySize) {
        error = "entry exceeds the configured size limit";
        return false;
    }
    if (info.method == 8) {
        // A tiny compressed payload must not expand past the ratio limit.
        const size_t compressed = info.compSize == 0 ? 1 : info.compSize;
        if (static_cast<size_t>(info.uncompSize) / compressed > zipLimits.maxRatio) {
            error = "entry exceeds the configured compression ratio limit";
            return false;
        }
    }
    return true;
}

bool parseZipFile(const std::string& path, std::vector<ZipEntryInfo>& entries) {
    entries.clear();
    std::string data;
    if (!readWholeFile(path, data) || data.size() < 22) return false;
    const size_t limit = data.size() > 65557 ? data.size() - 65557 : 0;
    size_t eocd = std::string::npos;
    for (size_t i = data.size() - 22;; --i) {
        if (readU32(data, i) == 0x06054b50u) { eocd = i; break; }
        if (i <= limit) break;
    }
    if (eocd == std::string::npos) return false;
    const uint16_t count = readU16(data, eocd + 10);
    const uint32_t cdOffset = readU32(data, eocd + 16);
    size_t pos = cdOffset;
    for (uint16_t i = 0; i < count; ++i) {
        if (pos + 46 > data.size() || readU32(data, pos) != 0x02014b50u) return false;
        ZipEntryInfo info;
        info.method = readU16(data, pos + 10);
        info.crc = readU32(data, pos + 16);
        info.compSize = readU32(data, pos + 20);
        info.uncompSize = readU32(data, pos + 24);
        const uint16_t nameLen = readU16(data, pos + 28);
        const uint16_t extraLen = readU16(data, pos + 30);
        const uint16_t commentLen = readU16(data, pos + 32);
        info.localOffset = readU32(data, pos + 42);
        if (pos + 46 + nameLen > data.size()) return false;
        info.name = data.substr(pos + 46, nameLen);
        entries.push_back(std::move(info));
        pos += 46 + nameLen + extraLen + commentLen;
    }
    return true;
}

bool zipReadEntry(const std::string& path, const std::string& name, std::string& out,
                  std::string* error = nullptr) {
    auto fail = [&](const char* message) {
        if (error != nullptr) *error = message;
        return false;
    };
    std::vector<ZipEntryInfo> entries;
    if (!parseZipFile(path, entries)) return fail("cannot read ZIP central directory");
    std::string data;
    if (!readWholeFile(path, data)) return fail("cannot read ZIP file");
    for (const ZipEntryInfo& info : entries) {
        if (info.name != name) continue;
        std::string limitError;
        if (!zipEntryWithinLimits(info, limitError)) return fail(limitError.c_str());
        if (info.localOffset + 30 > data.size() || readU32(data, info.localOffset) != 0x04034b50u)
            return fail("invalid local file header");
        const uint16_t nameLen = readU16(data, info.localOffset + 26);
        const uint16_t extraLen = readU16(data, info.localOffset + 28);
        const size_t start = static_cast<size_t>(info.localOffset) + 30 + nameLen + extraLen;
        if (start + info.compSize > data.size()) return fail("truncated entry data");
        const std::string payload = data.substr(start, info.compSize);
        if (info.method == 0) {
            out = payload;
            return true;
        }
        // Method 8: raw deflate. Cap the output at the configured size limit so a
        // forged header cannot force a huge allocation.
        const size_t limit = zipLimits.maxEntrySize;
        std::string plain;
        if (!mkod_rt::inflateRaw(payload, limit, plain)) return fail("inflate failed");
        if (plain.size() != info.uncompSize) return fail("entry size mismatch");
        if (crc32Of(plain) != info.crc) return fail("entry CRC mismatch");
        out.swap(plain);
        return true;
    }
    return fail("entry not found");
}

}  // namespace

extern "C" {

void* mk_zip_writer_open(const char* path) {
    if (path == nullptr || *path == '\0') return nullptr;
    auto* writer = new ZipWriterHandle();
    writer->path = path;
    return writer;
}

int32_t mk_zip_writer_add(void* handle, const char* name, const void* data, int64_t length) {
    auto* writer = static_cast<ZipWriterHandle*>(handle);
    if (writer == nullptr || name == nullptr) return 0;
    std::string entryName(name);
    std::replace(entryName.begin(), entryName.end(), '\\', '/');
    while (!entryName.empty() && entryName[0] == '/') entryName.erase(entryName.begin());
    if (entryName.empty()) return 0;
    ZipWriterEntry entry;
    entry.name = entryName;
    if (data != nullptr && length > 0)
        entry.original.assign(static_cast<const char*>(data), static_cast<size_t>(length));
    entry.data = entry.original;
    entry.size = static_cast<uint32_t>(entry.original.size());
    entry.compSize = entry.size;
    entry.method = 0;
    entry.crc = crc32Of(entry.original);
    writer->entries.push_back(std::move(entry));
    return 1;
}

// Adds an entry compressed with deflate (method 8). Falls back to stored when
// deflate does not make the payload smaller.
int32_t mk_zip_writer_add_deflated(void* handle, const char* name, const void* data,
                                   int64_t length) {
    auto* writer = static_cast<ZipWriterHandle*>(handle);
    if (writer == nullptr || name == nullptr) return 0;
    std::string entryName(name);
    std::replace(entryName.begin(), entryName.end(), '\\', '/');
    while (!entryName.empty() && entryName[0] == '/') entryName.erase(entryName.begin());
    if (entryName.empty()) return 0;
    ZipWriterEntry entry;
    entry.name = entryName;
    if (data != nullptr && length > 0)
        entry.original.assign(static_cast<const char*>(data), static_cast<size_t>(length));
    entry.size = static_cast<uint32_t>(entry.original.size());
    entry.crc = crc32Of(entry.original);
    std::string packed;
    if (!entry.original.empty() && mkod_rt::deflateRaw(entry.original, packed) &&
        packed.size() < entry.original.size()) {
        entry.data = packed;
        entry.compSize = static_cast<uint32_t>(packed.size());
        entry.method = 8;
    } else {
        entry.data = entry.original;
        entry.compSize = entry.size;
        entry.method = 0;
    }
    writer->entries.push_back(std::move(entry));
    return 1;
}

int32_t mk_zip_writer_finish(void* handle) {
    auto* writer = static_cast<ZipWriterHandle*>(handle);
    if (writer == nullptr) return 0;
    std::string out;
    for (ZipWriterEntry& entry : writer->entries) {
        entry.offset = static_cast<uint32_t>(out.size());
        appendU32(out, 0x04034b50u);
        appendU16(out, 20);
        appendU16(out, 0x0800);
        appendU16(out, entry.method);
        appendU16(out, 0);
        appendU16(out, 0);
        appendU32(out, entry.crc);
        appendU32(out, entry.compSize);
        appendU32(out, entry.size);
        appendU16(out, static_cast<uint16_t>(entry.name.size()));
        appendU16(out, 0);
        out += entry.name;
        out += entry.data;
    }
    const uint32_t cdOffset = static_cast<uint32_t>(out.size());
    for (const ZipWriterEntry& entry : writer->entries) {
        appendU32(out, 0x02014b50u);
        appendU16(out, 20);
        appendU16(out, 20);
        appendU16(out, 0x0800);
        appendU16(out, entry.method);
        appendU16(out, 0);
        appendU16(out, 0);
        appendU32(out, entry.crc);
        appendU32(out, entry.compSize);
        appendU32(out, entry.size);
        appendU16(out, static_cast<uint16_t>(entry.name.size()));
        appendU16(out, 0);
        appendU16(out, 0);
        appendU16(out, 0);
        appendU16(out, 0);
        appendU32(out, 0);
        appendU32(out, entry.offset);
        out += entry.name;
    }
    const uint32_t cdSize = static_cast<uint32_t>(out.size()) - cdOffset;
    appendU32(out, 0x06054b50u);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, static_cast<uint16_t>(writer->entries.size()));
    appendU16(out, static_cast<uint16_t>(writer->entries.size()));
    appendU32(out, cdSize);
    appendU32(out, cdOffset);
    appendU16(out, 0);
    const bool ok = writeWholeFile(writer->path, out);
    delete writer;
    return ok ? 1 : 0;
}

void mk_zip_writer_free(void* handle) { delete static_cast<ZipWriterHandle*>(handle); }

int32_t mk_zip_list(const char* path, void* outNames) {
    if (path == nullptr || outNames == nullptr) return -1;
    auto& names = *static_cast<std::vector<std::string>*>(outNames);
    names.clear();
    std::vector<ZipEntryInfo> entries;
    if (!parseZipFile(path, entries)) return -1;
    for (const ZipEntryInfo& entry : entries) names.push_back(entry.name);
    return static_cast<int32_t>(names.size());
}
int32_t mk_zip_has(const char* path, const char* name) {
    if (path == nullptr || name == nullptr) return 0;
    std::vector<ZipEntryInfo> entries;
    if (!parseZipFile(path, entries)) return 0;
    for (const ZipEntryInfo& entry : entries) if (entry.name == name) return 1;
    return 0;
}
int32_t mk_zip_read_text(const char* path, const char* name, void* outText) {
    if (path == nullptr || name == nullptr || outText == nullptr) return 0;
    std::string data;
    std::string error;
    if (!zipReadEntry(path, name, data, &error)) {
        mk_rt_set_last_error(error.c_str());
        return 0;
    }
    strOut(outText) = std::move(data);
    return 1;
}
int32_t mk_zip_read_bytes(const char* path, const char* name, void* outBytes) {
    if (path == nullptr || name == nullptr || outBytes == nullptr) return 0;
    std::string data;
    std::string error;
    if (!zipReadEntry(path, name, data, &error)) {
        mk_rt_set_last_error(error.c_str());
        return 0;
    }
    auto& bytes = *static_cast<std::vector<uint8_t>*>(outBytes);
    bytes.assign(data.begin(), data.end());
    return 1;
}
int32_t mk_zip_extract_file(const char* path, const char* name, const char* outPath) {
    if (path == nullptr || name == nullptr || outPath == nullptr) return 0;
    std::string data;
    std::string error;
    if (!zipReadEntry(path, name, data, &error)) {
        mk_rt_set_last_error(error.c_str());
        return 0;
    }
    std::error_code ec;
    std::filesystem::path target(outPath);
    if (target.has_parent_path()) std::filesystem::create_directories(target.parent_path(), ec);
    return writeWholeFile(outPath, data) ? 1 : 0;
}
int32_t mk_zip_extract_all(const char* path, const char* destDir) {
    if (path == nullptr || destDir == nullptr) return 0;
    std::vector<ZipEntryInfo> entries;
    if (!parseZipFile(path, entries)) return 0;
    bool ok = true;
    for (const ZipEntryInfo& entry : entries) {
        std::string name = entry.name;
        std::replace(name.begin(), name.end(), '\\', '/');
        if (name.empty() || name.back() == '/') continue;
        if (name[0] == '/' || (name.size() >= 2 && name[1] == ':')) { ok = false; continue; }
        bool unsafe = false;
        size_t start = 0;
        while (start <= name.size()) {
            size_t slash = name.find('/', start);
            if (slash == std::string::npos) slash = name.size();
            if (name.substr(start, slash - start) == "..") { unsafe = true; break; }
            start = slash + 1;
        }
        if (unsafe) { ok = false; continue; }
        std::string data;
        if (!zipReadEntry(path, entry.name, data)) { ok = false; continue; }
        std::filesystem::path target = std::filesystem::path(destDir) / std::filesystem::path(name);
        std::error_code ec;
        std::filesystem::create_directories(target.parent_path(), ec);
        if (!writeWholeFile(target.string(), data)) ok = false;
    }
    return ok ? 1 : 0;
}

// --- ZIP method 8 / zip-bomb limits (MKOD 1.0.2) --------------------------
// mk_zip_set_limits: 0 or negative values keep the current limit. Limits apply
// to every subsequent read/extract call.
int32_t mk_zip_set_limits(int64_t max_entry_size, int64_t max_ratio) {
    if (max_entry_size > 0) zipLimits.maxEntrySize = static_cast<size_t>(max_entry_size);
    if (max_ratio > 0) zipLimits.maxRatio = static_cast<size_t>(max_ratio);
    return 1;
}

// Compression method of an entry: 0 (stored), 8 (deflate) or -1 when missing.
int32_t mk_zip_entry_method(const char* path, const char* name) {
    if (path == nullptr || name == nullptr) return -1;
    std::vector<ZipEntryInfo> entries;
    if (!parseZipFile(path, entries)) return -1;
    for (const ZipEntryInfo& entry : entries)
        if (entry.name == name) return static_cast<int32_t>(entry.method);
    return -1;
}

}  // extern "C"

namespace {

std::wstring dialogFilter(const char* filter) {
    std::wstring out;
    if (filter != nullptr && *filter != '\0') {
        const std::wstring wide = utf8ToWide(filter);
        for (wchar_t c : wide) out.push_back(c == L'|' ? L'\0' : c);
        out.push_back(L'\0');
        out.push_back(L'\0');
    } else {
        const wchar_t fallback[] = L"All files (*.*)\0*.*\0\0";
        out.assign(fallback, fallback + 22);
    }
    return out;
}

HKEY registryRoot(const char* root) {
    if (root == nullptr) return HKEY_CURRENT_USER;
    std::string r(root);
    for (char& c : r) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (r == "HKLM" || r == "HKEY_LOCAL_MACHINE") return HKEY_LOCAL_MACHINE;
    if (r == "HKCR" || r == "HKEY_CLASSES_ROOT") return HKEY_CLASSES_ROOT;
    if (r == "HKU" || r == "HKEY_USERS") return HKEY_USERS;
    if (r == "HKCC" || r == "HKEY_CURRENT_CONFIG") return HKEY_CURRENT_CONFIG;
    return HKEY_CURRENT_USER;
}

bool openRegistryKey(const char* root, const char* subkey, REGSAM access, HKEY& out) {
    out = nullptr;
    const std::wstring key = utf8ToWide(subkey == nullptr ? "" : subkey);
    return RegOpenKeyExW(registryRoot(root), key.c_str(), 0, access, &out) == ERROR_SUCCESS && out != nullptr;
}

}  // namespace

extern "C" {

int32_t mk_dialog_message(const char* title, const char* text, int32_t type) {
    UINT flags = MB_OK;
    if (type == 1) flags |= MB_ICONWARNING;
    else if (type == 2) flags |= MB_ICONERROR;
    else if (type == 3) flags |= MB_ICONQUESTION;
    else flags |= MB_ICONINFORMATION;
    const std::wstring t = utf8ToWide(title == nullptr ? "" : title);
    const std::wstring m = utf8ToWide(text == nullptr ? "" : text);
    return MessageBoxW(nullptr, m.c_str(), t.c_str(), flags) == IDOK ? 1 : 0;
}
int32_t mk_dialog_confirm(const char* title, const char* text) {
    const std::wstring t = utf8ToWide(title == nullptr ? "" : title);
    const std::wstring m = utf8ToWide(text == nullptr ? "" : text);
    return MessageBoxW(nullptr, m.c_str(), t.c_str(), MB_YESNO | MB_ICONQUESTION) == IDYES ? 1 : 0;
}
int32_t mk_dialog_open(const char* filter, const char* initialDir, void* outPath) {
    if (outPath == nullptr) return 0;
    std::wstring filterW = dialogFilter(filter);
    std::vector<wchar_t> file(4096, L'\0');
    std::wstring dirW = utf8ToWide(initialDir == nullptr ? "" : initialDir);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = nullptr;
    ofn.lpstrFilter = filterW.c_str();
    ofn.lpstrFile = file.data();
    ofn.nMaxFile = static_cast<DWORD>(file.size());
    ofn.lpstrInitialDir = dirW.empty() ? nullptr : dirW.c_str();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) { strOut(outPath).clear(); return 0; }
    strOut(outPath) = wideToUtf8(file.data());
    return 1;
}
int32_t mk_dialog_save(const char* filter, const char* defaultName, const char* initialDir, void* outPath) {
    if (outPath == nullptr) return 0;
    std::wstring filterW = dialogFilter(filter);
    std::vector<wchar_t> file(4096, L'\0');
    const std::wstring defaultW = utf8ToWide(defaultName == nullptr ? "" : defaultName);
    if (!defaultW.empty() && defaultW.size() < file.size()) std::memcpy(file.data(), defaultW.c_str(), (defaultW.size() + 1) * sizeof(wchar_t));
    std::wstring dirW = utf8ToWide(initialDir == nullptr ? "" : initialDir);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filterW.c_str();
    ofn.lpstrFile = file.data();
    ofn.nMaxFile = static_cast<DWORD>(file.size());
    ofn.lpstrInitialDir = dirW.empty() ? nullptr : dirW.c_str();
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&ofn)) { strOut(outPath).clear(); return 0; }
    strOut(outPath) = wideToUtf8(file.data());
    return 1;
}
int32_t mk_dialog_select_folder(const char* title, const char* initialDir, void* outPath) {
    if (outPath == nullptr) return 0;
    (void)initialDir;
    const std::wstring titleW = utf8ToWide(title == nullptr ? "Select folder" : title);
    BROWSEINFOW bi{};
    bi.hwndOwner = nullptr;
    bi.lpszTitle = titleW.c_str();
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (pidl == nullptr) { strOut(outPath).clear(); return 0; }
    wchar_t path[MAX_PATH]{};
    const bool ok = SHGetPathFromIDListW(pidl, path) != 0;
    CoTaskMemFree(pidl);
    if (!ok) { strOut(outPath).clear(); return 0; }
    strOut(outPath) = wideToUtf8(path);
    return 1;
}

bool openClipboardRetry() {
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (OpenClipboard(nullptr)) return true;
        Sleep(10);
    }
    return false;
}

int32_t mk_clipboard_available() {
    if (!openClipboardRetry()) return 0;
    CloseClipboard();
    return 1;
}
int32_t mk_clipboard_has_text() {
    if (!openClipboardRetry()) return 0;
    const bool has = IsClipboardFormatAvailable(CF_UNICODETEXT) != 0;
    CloseClipboard();
    return has ? 1 : 0;
}
int32_t mk_clipboard_get(void* outText) {
    if (outText == nullptr) return 0;
    strOut(outText).clear();
    if (!openClipboardRetry()) return 0;
    HANDLE data = GetClipboardData(CF_UNICODETEXT);
    bool ok = false;
    if (data != nullptr) {
        const wchar_t* text = static_cast<const wchar_t*>(GlobalLock(data));
        if (text != nullptr) {
            strOut(outText) = wideToUtf8(text);
            GlobalUnlock(data);
            ok = true;
        }
    }
    CloseClipboard();
    return ok ? 1 : 0;
}
int32_t mk_clipboard_set(const char* text) {
    if (text == nullptr) return 0;
    const std::wstring wide = utf8ToWide(text);
    if (!openClipboardRetry()) return 0;
    EmptyClipboard();
    const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (memory == nullptr) { CloseClipboard(); return 0; }
    void* target = GlobalLock(memory);
    if (target == nullptr) { GlobalFree(memory); CloseClipboard(); return 0; }
    std::memcpy(target, wide.c_str(), bytes);
    GlobalUnlock(memory);
    if (SetClipboardData(CF_UNICODETEXT, memory) == nullptr) {
        GlobalFree(memory);
        CloseClipboard();
        return 0;
    }
    CloseClipboard();
    return 1;
}
int32_t mk_clipboard_clear() {
    if (!openClipboardRetry()) return 0;
    const BOOL ok = EmptyClipboard();
    CloseClipboard();
    return ok ? 1 : 0;
}

int32_t mk_reg_read_string(const char* root, const char* subkey, const char* name, void* outStr) {
    if (outStr == nullptr || subkey == nullptr) return 0;
    HKEY key = nullptr;
    if (!openRegistryKey(root, subkey, KEY_READ, key)) return 0;
    const std::wstring valueName = utf8ToWide(name == nullptr ? "" : name);
    DWORD type = 0;
    DWORD bytes = 0;
    LSTATUS status = RegQueryValueExW(key, valueName.c_str(), nullptr, &type, nullptr, &bytes);
    if (status != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        RegCloseKey(key);
        return 0;
    }
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 2, L'\0');
    DWORD size = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    status = RegQueryValueExW(key, valueName.c_str(), nullptr, &type,
                              reinterpret_cast<LPBYTE>(buffer.data()), &size);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS) return 0;
    buffer.back() = L'\0';
    std::wstring text(buffer.data());
    if (type == REG_EXPAND_SZ && !text.empty()) {
        std::vector<wchar_t> expanded(32768, L'\0');
        const DWORD count = ExpandEnvironmentStringsW(text.c_str(), expanded.data(), 32768);
        if (count > 0 && count <= 32768) text.assign(expanded.data());
    }
    strOut(outStr) = wideToUtf8(text);
    return 1;
}

int32_t mk_reg_read_i64(const char* root, const char* subkey, const char* name, void* outValue) {
    if (subkey == nullptr) return 0;
    HKEY key = nullptr;
    if (!openRegistryKey(root, subkey, KEY_READ, key)) return 0;
    const std::wstring valueName = utf8ToWide(name == nullptr ? "" : name);
    DWORD type = 0;
    BYTE buffer[64]{};
    DWORD size = sizeof(buffer);
    const LSTATUS status = RegQueryValueExW(key, valueName.c_str(), nullptr, &type, buffer, &size);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS) return 0;
    int64_t value = 0;
    if (type == REG_QWORD && size >= 8) {
        ULONGLONG q = 0;
        std::memcpy(&q, buffer, 8);
        value = static_cast<int64_t>(q);
    } else if (type == REG_DWORD && size >= 4) {
        DWORD d = 0;
        std::memcpy(&d, buffer, 4);
        value = static_cast<int64_t>(d);
    } else if (type == REG_SZ) {
        wchar_t text[32]{};
        std::memcpy(text, buffer, std::min<size_t>(size, sizeof(buffer) - 2));
        value = _wtoi64(text);
    } else return 0;
    if (outValue != nullptr) *static_cast<int64_t*>(outValue) = value;
    return 1;
}

int32_t mk_reg_write_string(const char* root, const char* subkey, const char* name, const char* value) {
    if (subkey == nullptr || name == nullptr || value == nullptr) return 0;
    HKEY key = nullptr;
    if (RegCreateKeyExW(registryRoot(root), utf8ToWide(subkey).c_str(), 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return 0;
    const std::wstring valueName = utf8ToWide(name);
    const std::wstring text = utf8ToWide(value);
    const DWORD bytes = static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t));
    const LSTATUS status = RegSetValueExW(key, valueName.c_str(), 0, REG_SZ,
                                          reinterpret_cast<const BYTE*>(text.c_str()), bytes);
    RegCloseKey(key);
    return status == ERROR_SUCCESS ? 1 : 0;
}

int32_t mk_reg_write_i64(const char* root, const char* subkey, const char* name, int64_t value) {
    if (subkey == nullptr || name == nullptr) return 0;
    HKEY key = nullptr;
    if (RegCreateKeyExW(registryRoot(root), utf8ToWide(subkey).c_str(), 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return 0;
    const std::wstring valueName = utf8ToWide(name);
    ULONGLONG q = static_cast<ULONGLONG>(value);
    const LSTATUS status = RegSetValueExW(key, valueName.c_str(), 0, REG_QWORD,
                                          reinterpret_cast<const BYTE*>(&q), sizeof(q));
    RegCloseKey(key);
    return status == ERROR_SUCCESS ? 1 : 0;
}

int32_t mk_reg_delete_value(const char* root, const char* subkey, const char* name) {
    if (subkey == nullptr || name == nullptr) return 0;
    HKEY key = nullptr;
    if (!openRegistryKey(root, subkey, KEY_SET_VALUE, key)) return 0;
    const LSTATUS status = RegDeleteValueW(key, utf8ToWide(name).c_str());
    RegCloseKey(key);
    return status == ERROR_SUCCESS ? 1 : 0;
}

int32_t mk_reg_delete_key(const char* root, const char* subkey) {
    if (subkey == nullptr || *subkey == '\0') return 0;
    const LSTATUS status = RegDeleteTreeW(registryRoot(root), utf8ToWide(subkey).c_str());
    return status == ERROR_SUCCESS ? 1 : 0;
}

int32_t mk_reg_key_exists(const char* root, const char* subkey) {
    if (subkey == nullptr) return 0;
    HKEY key = nullptr;
    if (!openRegistryKey(root, subkey, KEY_READ, key)) return 0;
    RegCloseKey(key);
    return 1;
}

int32_t mk_reg_value_exists(const char* root, const char* subkey, const char* name) {
    if (subkey == nullptr || name == nullptr) return 0;
    HKEY key = nullptr;
    if (!openRegistryKey(root, subkey, KEY_READ, key)) return 0;
    const LSTATUS status = RegQueryValueExW(key, utf8ToWide(name).c_str(), nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(key);
    return status == ERROR_SUCCESS ? 1 : 0;
}

int32_t mk_reg_list_values(const char* root, const char* subkey, void* outNames) {
    if (subkey == nullptr || outNames == nullptr) return 0;
    auto& names = *static_cast<std::vector<std::string>*>(outNames);
    names.clear();
    HKEY key = nullptr;
    if (!openRegistryKey(root, subkey, KEY_READ, key)) return 0;
    for (DWORD index = 0;; ++index) {
        wchar_t buffer[1024]{};
        DWORD nameLength = 1024;
        DWORD type = 0;
        DWORD dataLength = 0;
        const LSTATUS status = RegEnumValueW(key, index, buffer, &nameLength, nullptr, &type, nullptr, &dataLength);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status != ERROR_SUCCESS) break;
        names.push_back(nameLength == 0 ? std::string("(default)")
                                        : wideToUtf8(buffer, static_cast<int>(nameLength)));
    }
    RegCloseKey(key);
    return static_cast<int32_t>(names.size());
}

int32_t mk_reg_list_subkeys(const char* root, const char* subkey, void* outNames) {
    if (subkey == nullptr || outNames == nullptr) return 0;
    auto& names = *static_cast<std::vector<std::string>*>(outNames);
    names.clear();
    HKEY key = nullptr;
    if (!openRegistryKey(root, subkey, KEY_READ, key)) return 0;
    for (DWORD index = 0;; ++index) {
        wchar_t buffer[1024]{};
        DWORD nameLength = 1024;
        const LSTATUS status = RegEnumKeyExW(key, index, buffer, &nameLength, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status != ERROR_SUCCESS) break;
        names.push_back(wideToUtf8(buffer, static_cast<int>(nameLength)));
    }
    RegCloseKey(key);
    return static_cast<int32_t>(names.size());
}

}  // extern "C"














