// rt_zip.cpp - MKOD runtime: ZIP archive reader and writer (std.zip).
//
// MKOD 1.0.2: stored (method 0) and DEFLATE (method 8) entries, zip-bomb limits.
// MKOD 1.0.3 completes the format:
//   - Zip64: reading and writing > 65535 entries, sizes and offsets > 4 GiB;
//   - data descriptors (general purpose bit 3), UTF-8 names (bit 11) and a
//     fallback code page for old archives without the flag;
//   - DOS time/date stamps, CRC-32 verification, duplicate names, archive
//     comment, clear errors for encrypted entries and unknown methods;
//   - path safety on extraction (absolute paths, drive letters, '..',
//     reserved Windows device names, invalid characters) and zip-bomb limits
//     on size, ratio, total extracted size and entry count;
//   - `add_file` streams a file from disk in chunks (stored entries).
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "rt_deflate.hpp"

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
std::wstring utf8ToWide(const std::string& text) {
    if (text.empty()) return std::wstring();
    const int count = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                          nullptr, 0);
    if (count <= 0) return std::wstring();
    std::wstring wide(static_cast<size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), count);
    return wide;
}

std::string wideToUtf8(const std::wstring& text) {
    if (text.empty()) return std::string();
    const int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (count <= 0) return std::string();
    std::string out(static_cast<size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), count,
                        nullptr, nullptr);
    return out;
}

std::string& strOut(void* out) {
    static std::string fallback;
    if (out == nullptr) return fallback;
    return *static_cast<std::string*>(out);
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
void appendU64(std::string& out, uint64_t v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((v >> (i * 8)) & 0xFF));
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
uint64_t readU64(const std::string& data, size_t offset) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        if (offset + static_cast<size_t>(i) >= data.size()) return 0;
        value |= static_cast<uint64_t>(static_cast<unsigned char>(data[offset + i])) << (i * 8);
    }
    return value;
}

bool readWholeFile(const std::string& path, std::string& data) {
    HANDLE file = CreateFileW(utf8ToWide(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 512ll * 1024 * 1024) {
        CloseHandle(file);
        return false;
    }
    data.resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    const bool ok = data.empty() ||
                    (ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &read, nullptr) &&
                     read == data.size());
    CloseHandle(file);
    return ok;
}

bool writeWholeFile(const std::string& path, const std::string& data) {
    HANDLE file = CreateFileW(utf8ToWide(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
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

// Converts a byte string in `codePage` to UTF-8.
std::string codePageToUtf8(const std::string& bytes, unsigned codePage) {
    if (bytes.empty()) return std::string();
    const int wideCount = MultiByteToWideChar(codePage, 0, bytes.data(),
                                              static_cast<int>(bytes.size()), nullptr, 0);
    if (wideCount <= 0) return bytes;
    std::wstring wide(static_cast<size_t>(wideCount), L'\0');
    MultiByteToWideChar(codePage, 0, bytes.data(), static_cast<int>(bytes.size()), wide.data(),
                        wideCount);
    return wideToUtf8(wide);
}

// True when `text` is valid UTF-8 (used to pick the name encoding on write).
bool isValidUtf8(const std::string& text) {
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        int extra = 0;
        if (c < 0x80) extra = 0;
        else if ((c & 0xE0) == 0xC0) extra = 1;
        else if ((c & 0xF0) == 0xE0) extra = 2;
        else if ((c & 0xF8) == 0xF0) extra = 3;
        else return false;
        if (i + static_cast<size_t>(extra) >= text.size()) return false;
        for (int k = 1; k <= extra; ++k) {
            if ((static_cast<unsigned char>(text[i + static_cast<size_t>(k)]) & 0xC0) != 0x80)
                return false;
        }
        i += 1 + static_cast<size_t>(extra);
    }
    return true;
}

// --- DOS time/date ---------------------------------------------------------
uint16_t dosDateFromSystem(const SYSTEMTIME& st) {
    if (st.wYear < 1980) return static_cast<uint16_t>((1 << 5) | 1);
    return static_cast<uint16_t>(((st.wYear - 1980) << 9) | ((st.wMonth & 15) << 5) |
                                 (st.wDay & 31));
}
uint16_t dosTimeFromSystem(const SYSTEMTIME& st) {
    return static_cast<uint16_t>(((st.wHour & 31) << 11) | ((st.wMinute & 63) << 5) |
                                 ((st.wSecond / 2) & 31));
}
void currentDosTime(uint16_t& dosTime, uint16_t& dosDate) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    dosTime = dosTimeFromSystem(st);
    dosDate = dosDateFromSystem(st);
}

// ---------------------------------------------------------------------------
// Reader
// ---------------------------------------------------------------------------
struct ZipEntryInfo {
    std::string name;
    uint16_t method = 0;
    uint16_t flags = 0;
    uint16_t dosTime = 0;
    uint16_t dosDate = 0;
    uint32_t crc = 0;
    uint64_t compSize = 0;
    uint64_t uncompSize = 0;
    uint64_t localOffset = 0;
    uint64_t externalAttr = 0;
};

struct ZipArchive {
    std::string data;
    std::vector<ZipEntryInfo> entries;
    std::string comment;
    bool zip64 = false;
};

// Zip-bomb protection: per entry, ratio, total extracted size and entry count.
struct ZipLimits {
    size_t maxEntrySize = 64ull * 1024 * 1024;
    size_t maxRatio = 200;
    uint64_t maxTotalSize = 1024ull * 1024 * 1024;
    size_t maxEntries = 100000;
    unsigned fallbackCodePage = 437;
};
ZipLimits zipLimits;

// Parses a Zip64 extended information extra field (0x0001). The fields appear
// only for values that were 0xFFFFFFFF in the fixed header, in this order:
// uncompressed size, compressed size, local header offset, disk start.
void applyZip64Extra(const std::string& data, size_t extraStart, size_t extraLen,
                     ZipEntryInfo& info) {
    size_t pos = extraStart;
    const size_t end = extraStart + extraLen;
    while (pos + 4 <= end) {
        const uint16_t id = readU16(data, pos);
        const uint16_t size = readU16(data, pos + 2);
        if (pos + 4 + size > end) break;
        if (id == 0x0001) {
            size_t off = pos + 4;
            if (info.uncompSize == 0xFFFFFFFFull && off + 8 <= pos + 4 + size) {
                info.uncompSize = readU64(data, off);
                off += 8;
            }
            if (info.compSize == 0xFFFFFFFFull && off + 8 <= pos + 4 + size) {
                info.compSize = readU64(data, off);
                off += 8;
            }
            if (info.localOffset == 0xFFFFFFFFull && off + 8 <= pos + 4 + size) {
                info.localOffset = readU64(data, off);
                off += 8;
            }
        }
        pos += 4 + size;
    }
}


// Locates the end-of-central-directory record and parses the central directory
// (including the Zip64 end-of-central-directory record and locator).
bool parseZipArchive(const std::string& path, ZipArchive& archive, std::string& error) {
    archive = ZipArchive();
    if (!readWholeFile(path, archive.data)) {
        error = "cannot read the ZIP file";
        return false;
    }
    const std::string& data = archive.data;
    if (data.size() < 22) {
        error = "not a ZIP archive (file is too small)";
        return false;
    }
    // The EOCD comment can be up to 65535 bytes long.
    const size_t searchLimit = data.size() > 65557 ? data.size() - 65557 : 0;
    size_t eocd = std::string::npos;
    for (size_t i = data.size() - 22;; --i) {
        if (readU32(data, i) == 0x06054b50u) {
            const uint16_t commentLen = readU16(data, i + 20);
            if (i + 22 + commentLen == data.size()) {
                eocd = i;
                break;
            }
            if (eocd == std::string::npos) eocd = i;  // tolerate trailing bytes
        }
        if (i <= searchLimit) break;
    }
    if (eocd == std::string::npos) {
        error = "not a ZIP archive (end of central directory not found)";
        return false;
    }
    archive.comment = data.substr(eocd + 22, std::min<size_t>(readU16(data, eocd + 20),
                                                              data.size() - (eocd + 22)));
    uint64_t totalEntries = readU16(data, eocd + 10);
    uint64_t cdSize = readU32(data, eocd + 12);
    uint64_t cdOffset = readU32(data, eocd + 16);
    // Zip64: a locator sits immediately before the EOCD and points at the
    // Zip64 end-of-central-directory record.
    if (eocd >= 20 && readU32(data, eocd - 20) == 0x07064b50u) {
        const uint64_t z64Offset = readU64(data, eocd - 12);
        if (z64Offset + 56 <= data.size() && readU32(data, static_cast<size_t>(z64Offset)) == 0x06064b50u) {
            archive.zip64 = true;
            totalEntries = readU64(data, static_cast<size_t>(z64Offset) + 32);
            cdSize = readU64(data, static_cast<size_t>(z64Offset) + 40);
            cdOffset = readU64(data, static_cast<size_t>(z64Offset) + 48);
        }
    }
    if (totalEntries > zipLimits.maxEntries) {
        error = "archive has too many entries";
        return false;
    }
    if (cdOffset > data.size() || cdSize > data.size() - cdOffset) {
        error = "corrupt ZIP central directory";
        return false;
    }
    size_t pos = static_cast<size_t>(cdOffset);
    const size_t cdEnd = static_cast<size_t>(cdOffset + cdSize);
    archive.entries.reserve(static_cast<size_t>(std::min<uint64_t>(totalEntries, 65536)));
    for (uint64_t index = 0; index < totalEntries; ++index) {
        if (pos + 46 > cdEnd || readU32(data, pos) != 0x02014b50u) {
            error = "corrupt ZIP central directory entry";
            return false;
        }
        ZipEntryInfo info;
        info.flags = readU16(data, pos + 8);
        info.method = readU16(data, pos + 10);
        info.dosTime = readU16(data, pos + 12);
        info.dosDate = readU16(data, pos + 14);
        info.crc = readU32(data, pos + 16);
        info.compSize = readU32(data, pos + 20);
        info.uncompSize = readU32(data, pos + 24);
        const uint16_t nameLen = readU16(data, pos + 28);
        const uint16_t extraLen = readU16(data, pos + 30);
        const uint16_t commentLen = readU16(data, pos + 32);
        info.externalAttr = readU32(data, pos + 38);
        info.localOffset = readU32(data, pos + 42);
        if (pos + 46 + nameLen + extraLen + commentLen > cdEnd) {
            error = "corrupt ZIP central directory entry";
            return false;
        }
        const std::string rawName = data.substr(pos + 46, nameLen);
        applyZip64Extra(data, pos + 46 + nameLen, extraLen, info);
        // Bit 11 marks UTF-8 names. Without it, decode using the configured
        // fallback code page (CP437 by default, as recommended by the spec).
        if ((info.flags & 0x0800) != 0 || isValidUtf8(rawName))
            info.name = rawName;
        else
            info.name = codePageToUtf8(rawName, zipLimits.fallbackCodePage);
        for (char& c : info.name)
            if (c == '\\') c = '/';
        archive.entries.push_back(std::move(info));
        pos += 46 + nameLen + extraLen + commentLen;
    }
    return true;
}


// Finds the entry with `name`. Duplicate names are allowed by the format; the
// last matching entry wins (the same rule as most extractors).
const ZipEntryInfo* findEntry(const ZipArchive& archive, const std::string& name) {
    const ZipEntryInfo* found = nullptr;
    for (const ZipEntryInfo& entry : archive.entries)
        if (entry.name == name) found = &entry;
    return found;
}

bool zipEntryWithinLimits(const ZipEntryInfo& info, std::string& error) {
    if ((info.flags & 0x0001) != 0) {
        error = "encrypted ZIP entries are not supported";
        return false;
    }
    if (info.method != 0 && info.method != 8) {
        error = "unsupported compression method (only stored and deflate are supported)";
        return false;
    }
    if (info.uncompSize > zipLimits.maxEntrySize) {
        error = "entry exceeds the configured size limit";
        return false;
    }
    if (info.method == 8) {
        const uint64_t compressed = info.compSize == 0 ? 1 : info.compSize;
        if (info.uncompSize / compressed > zipLimits.maxRatio) {
            error = "entry exceeds the configured compression ratio limit";
            return false;
        }
    }
    return true;
}

// Reads and verifies one entry. `limit` overrides the per-entry size limit
// when it is smaller (used by extract_all to honour the total budget).
bool zipReadEntryFrom(const ZipArchive& archive, const ZipEntryInfo& info, std::string& out,
                      std::string& error, uint64_t limit) {
    if (!zipEntryWithinLimits(info, error)) return false;
    const std::string& data = archive.data;
    if (info.localOffset + 30 > data.size() ||
        readU32(data, static_cast<size_t>(info.localOffset)) != 0x04034b50u) {
        error = "invalid local file header";
        return false;
    }
    const size_t local = static_cast<size_t>(info.localOffset);
    const uint16_t localFlags = readU16(data, local + 6);
    if ((localFlags & 0x0001) != 0) {
        error = "encrypted ZIP entries are not supported";
        return false;
    }
    const uint16_t nameLen = readU16(data, local + 26);
    const uint16_t extraLen = readU16(data, local + 28);
    const size_t start = local + 30 + nameLen + extraLen;
    if (start > data.size() || info.compSize > data.size() - start) {
        error = "truncated entry data";
        return false;
    }
    const size_t effective = static_cast<size_t>(
        std::min<uint64_t>(limit == 0 ? zipLimits.maxEntrySize : limit, zipLimits.maxEntrySize));
    if (info.uncompSize > effective) {
        error = "entry exceeds the configured size limit";
        return false;
    }
    const std::string payload = data.substr(start, static_cast<size_t>(info.compSize));
    if (info.method == 0) {
        if (payload.size() != info.uncompSize) {
            error = "entry size mismatch";
            return false;
        }
        if (mkod_rt::crc32Bytes(payload) != info.crc) {
            error = "entry CRC mismatch";
            return false;
        }
        out = payload;
        return true;
    }
    // Method 8: raw deflate, capped by the entry limit and the ratio guard.
    std::string plain;
    if (!mkod_rt::inflateRawLimited(payload, effective, zipLimits.maxRatio, plain)) {
        error = "inflate failed (corrupt data or size limit exceeded)";
        return false;
    }
    if (plain.size() != info.uncompSize) {
        error = "entry size mismatch";
        return false;
    }
    if (mkod_rt::crc32Bytes(plain) != info.crc) {
        error = "entry CRC mismatch";
        return false;
    }
    out.swap(plain);
    return true;
}


// True for names Windows refuses or that could escape the destination folder.
bool isReservedWindowsName(const std::string& component) {
    std::string base = component;
    // Strip trailing dots and spaces (Windows treats "CON." like "CON").
    while (!base.empty() && (base.back() == '.' || base.back() == ' ')) base.pop_back();
    const size_t dot = base.find('.');
    if (dot != std::string::npos) base = base.substr(0, dot);
    for (char& c : base) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    static const char* const kReserved[] = {"CON", "PRN", "AUX", "NUL", "COM1", "COM2",
                                            "COM3", "COM4", "COM5", "COM6", "COM7", "COM8",
                                            "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5",
                                            "LPT6", "LPT7", "LPT8", "LPT9"};
    for (const char* name : kReserved)
        if (base == name) return true;
    return false;
}

// Validates an archive entry name for extraction. On success `clean` holds a
// relative path using forward slashes.
bool safeEntryPath(const std::string& name, std::string& clean, std::string& error) {
    std::string path = name;
    for (char& c : path)
        if (c == '\\') c = '/';
    if (path.empty()) {
        error = "empty entry name";
        return false;
    }
    if (path[0] == '/') {
        error = "absolute entry path is not allowed";
        return false;
    }
    if (path.size() >= 2 && path[1] == ':') {
        error = "entry path with a drive letter is not allowed";
        return false;
    }
    clean.clear();
    size_t start = 0;
    while (start <= path.size()) {
        size_t slash = path.find('/', start);
        if (slash == std::string::npos) slash = path.size();
        const std::string component = path.substr(start, slash - start);
        if (!component.empty()) {
            if (component == "..") {
                error = "entry path with '..' is not allowed";
                return false;
            }
            if (component == ".") {
                start = slash + 1;
                continue;
            }
            if (isReservedWindowsName(component)) {
                error = "entry path uses a reserved Windows device name";
                return false;
            }
            for (char c : component) {
                const unsigned char u = static_cast<unsigned char>(c);
                if (u < 0x20 || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' ||
                    c == '>' || c == '|') {
                    error = "entry path contains characters that are invalid on Windows";
                    return false;
                }
            }
            if (component.back() == '.' || component.back() == ' ') {
                error = "entry name has a trailing dot or space";
                return false;
            }
            if (!clean.empty()) clean.push_back('/');
            clean += component;
        }
        start = slash + 1;
    }
    if (clean.empty()) {
        error = "empty entry name";
        return false;
    }
    return true;
}


// ---------------------------------------------------------------------------
// Writer
// ---------------------------------------------------------------------------
struct ZipWriterEntry {
    std::string name;
    std::string data;     // payload as stored in the archive (raw or deflated)
    uint32_t crc = 0;
    uint64_t offset = 0;
    uint64_t size = 0;     // uncompressed size
    uint64_t compSize = 0; // stored payload size
    uint16_t method = 0;   // 0 = stored, 8 = deflate
    uint16_t dosTime = 0;
    uint16_t dosDate = 0;
    uint16_t flags = 0;
    bool zip64 = false;    // local header needs Zip64 extra fields
};

struct ZipWriterHandle {
    std::string path;
    std::vector<ZipWriterEntry> entries;
    std::string comment;
    // Streaming output: local headers and payloads are written as entries are
    // added, so a large archive never has to be held in memory at once.
    HANDLE file = INVALID_HANDLE_VALUE;
    uint64_t written = 0;
    bool failed = false;

    bool open() {
        if (file != INVALID_HANDLE_VALUE) return true;
        file = CreateFileW(utf8ToWide(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
        return file != INVALID_HANDLE_VALUE;
    }
    bool write(const char* data, size_t length) {
        if (length == 0) return true;
        if (file == INVALID_HANDLE_VALUE) return false;
        DWORD done = 0;
        if (WriteFile(file, data, static_cast<DWORD>(length), &done, nullptr) == 0 ||
            done != length) {
            failed = true;
            return false;
        }
        written += length;
        return true;
    }
    void close() {
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
            file = INVALID_HANDLE_VALUE;
        }
    }
};

// Normalises an entry name for writing: forward slashes, no leading slash.
bool normaliseEntryName(const char* name, std::string& out) {
    if (name == nullptr) return false;
    std::string value(name);
    for (char& c : value)
        if (c == '\\') c = '/';
    while (!value.empty() && value[0] == '/') value.erase(value.begin());
    if (value.empty()) return false;
    out = value;
    return true;
}

// Adds an entry. `level` < 0 means "store without compression"; 0-9 compresses
// with that DEFLATE level and falls back to stored when compression does not
// make the payload smaller.
int32_t zipWriterAdd(void* handle, const char* name, const void* data, int64_t length,
                     int32_t level) {
    auto* writer = static_cast<ZipWriterHandle*>(handle);
    if (writer == nullptr) return 0;
    std::string entryName;
    if (!normaliseEntryName(name, entryName)) return 0;
    if (length < 0) length = 0;
    if (!writer->open()) return 0;
    ZipWriterEntry entry;
    entry.name = entryName;
    entry.size = static_cast<uint64_t>(length);
    const std::string original =
        (data != nullptr && length > 0) ? std::string(static_cast<const char*>(data),
                                                       static_cast<size_t>(length))
                                        : std::string();
    entry.crc = mkod_rt::crc32Bytes(original);
    if (level >= 0 && !original.empty()) {
        std::string packed;
        if (mkod_rt::deflateRawLevel(original, level, packed) && packed.size() < original.size()) {
            entry.data = std::move(packed);
            entry.method = 8;
        } else {
            entry.data = original;
            entry.method = 0;
        }
    } else {
        entry.data = original;
        entry.method = 0;
    }
    entry.compSize = entry.data.size();
    currentDosTime(entry.dosTime, entry.dosDate);
    // Bit 11 (UTF-8 names) when the name is valid UTF-8; otherwise the name is
    // written as-is without the flag (legacy code page).
    entry.flags = isValidUtf8(entry.name) ? 0x0800 : 0;
    entry.offset = writer->written;
    entry.zip64 = entry.size > 0xFFFFFFFEull || entry.compSize > 0xFFFFFFFEull ||
                  entry.offset > 0xFFFFFFFEull;
    // Local file header.
    std::string header;
    appendU32(header, 0x04034b50u);
    appendU16(header, entry.zip64 ? 45 : 20);  // version needed
    appendU16(header, entry.flags);
    appendU16(header, entry.method);
    appendU16(header, entry.dosTime);
    appendU16(header, entry.dosDate);
    appendU32(header, entry.crc);
    appendU32(header, entry.zip64 ? 0xFFFFFFFFu : static_cast<uint32_t>(entry.compSize));
    appendU32(header, entry.zip64 ? 0xFFFFFFFFu : static_cast<uint32_t>(entry.size));
    appendU16(header, static_cast<uint16_t>(entry.name.size()));
    appendU16(header, entry.zip64 ? 20 : 0);
    header += entry.name;
    if (entry.zip64) {
        appendU16(header, 0x0001);
        appendU16(header, 16);
        appendU64(header, entry.size);
        appendU64(header, entry.compSize);
    }
    if (!writer->write(header.data(), header.size()) ||
        !writer->write(entry.data.data(), entry.data.size())) {
        return 0;
    }
    writer->entries.push_back(std::move(entry));
    return 1;
}


// Incremental CRC-32 so a file can be streamed in chunks.
uint32_t crc32Step(uint32_t crc, const char* data, size_t length) {
    static uint32_t table[256];
    static bool filled = false;
    if (!filled) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        filled = true;
    }
    for (size_t i = 0; i < length; ++i)
        crc = table[(crc ^ static_cast<unsigned char>(data[i])) & 0xFFu] ^ (crc >> 8);
    return crc;
}

// Adds a file from disk. Stored entries are streamed in 64 KiB chunks so the
// file never has to fit in memory; deflated entries (level 0-9) are read into
// memory first (bounded by kAddFileMemoryLimit) and stored when too large.
constexpr uint64_t kAddFileMemoryLimit = 256ull * 1024 * 1024;

int32_t zipWriterAddFile(void* handle, const char* diskPath, const char* name, int32_t level) {
    auto* writer = static_cast<ZipWriterHandle*>(handle);
    if (writer == nullptr || diskPath == nullptr || *diskPath == '\0') return 0;
    std::string entryName;
    if (!normaliseEntryName(name != nullptr && *name != '\0' ? name : diskPath, entryName)) return 0;
    HANDLE source = CreateFileW(utf8ToWide(diskPath).c_str(), GENERIC_READ, FILE_SHARE_READ,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (source == INVALID_HANDLE_VALUE) {
        mk_rt_set_last_error("cannot open the file to add");
        return 0;
    }
    LARGE_INTEGER info{};
    if (!GetFileSizeEx(source, &info) || info.QuadPart < 0) {
        CloseHandle(source);
        mk_rt_set_last_error("cannot determine the file size");
        return 0;
    }
    const uint64_t size = static_cast<uint64_t>(info.QuadPart);
    if (level >= 0 && size <= kAddFileMemoryLimit) {
        std::string content(static_cast<size_t>(size), '\0');
        DWORD read = 0;
        const bool ok = content.empty() ||
                        (ReadFile(source, content.data(), static_cast<DWORD>(content.size()),
                                  &read, nullptr) && read == content.size());
        CloseHandle(source);
        if (!ok) {
            mk_rt_set_last_error("cannot read the file to add");
            return 0;
        }
        return zipWriterAdd(handle, entryName.c_str(), content.data(),
                            static_cast<int64_t>(content.size()), level);
    }
    // Stored (or too large to compress in memory): stream the payload.
    if (!writer->open()) {
        CloseHandle(source);
        mk_rt_set_last_error("cannot create the archive file");
        return 0;
    }
    ZipWriterEntry entry;
    entry.name = entryName;
    entry.size = size;
    entry.compSize = size;
    entry.method = 0;
    currentDosTime(entry.dosTime, entry.dosDate);
    entry.flags = isValidUtf8(entry.name) ? 0x0800 : 0;
    entry.offset = writer->written;
    entry.zip64 = size > 0xFFFFFFFEull || entry.offset > 0xFFFFFFFEull;
    // Stream the file once to compute the CRC, then again to copy it.
    std::vector<char> buffer(65536);
    uint32_t crc = 0xFFFFFFFFu;
    for (;;) {
        DWORD read = 0;
        if (ReadFile(source, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) == 0) {
            CloseHandle(source);
            mk_rt_set_last_error("cannot read the file to add");
            return 0;
        }
        if (read == 0) break;
        crc = crc32Step(crc, buffer.data(), read);
    }
    entry.crc = crc ^ 0xFFFFFFFFu;
    LARGE_INTEGER zero{};
    SetFilePointerEx(source, zero, nullptr, FILE_BEGIN);
    std::string header;
    appendU32(header, 0x04034b50u);
    appendU16(header, entry.zip64 ? 45 : 20);
    appendU16(header, entry.flags);
    appendU16(header, entry.method);
    appendU16(header, entry.dosTime);
    appendU16(header, entry.dosDate);
    appendU32(header, entry.crc);
    appendU32(header, entry.zip64 ? 0xFFFFFFFFu : static_cast<uint32_t>(entry.compSize));
    appendU32(header, entry.zip64 ? 0xFFFFFFFFu : static_cast<uint32_t>(entry.size));
    appendU16(header, static_cast<uint16_t>(entry.name.size()));
    appendU16(header, entry.zip64 ? 20 : 0);
    header += entry.name;
    if (entry.zip64) {
        appendU16(header, 0x0001);
        appendU16(header, 16);
        appendU64(header, entry.size);
        appendU64(header, entry.compSize);
    }
    if (!writer->write(header.data(), header.size())) {
        CloseHandle(source);
        return 0;
    }
    for (;;) {
        DWORD read = 0;
        if (ReadFile(source, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) == 0) {
            CloseHandle(source);
            return 0;
        }
        if (read == 0) break;
        if (!writer->write(buffer.data(), read)) {
            CloseHandle(source);
            return 0;
        }
    }
    CloseHandle(source);
    writer->entries.push_back(std::move(entry));
    return 1;
}


// Writes the central directory and the end records, then closes the file.
int32_t zipWriterFinish(ZipWriterHandle* writer) {
    if (writer == nullptr) return 0;
    if (!writer->open()) return 0;
    const uint64_t cdOffset = writer->written;
    const bool needZip64 = writer->entries.size() > 0xFFFE ||
                           cdOffset > 0xFFFFFFFEull || writer->written > 0xFFFFFFFEull;
    std::string cd;
    for (const ZipWriterEntry& entry : writer->entries) {
        const bool bigSize = entry.size > 0xFFFFFFFEull || entry.compSize > 0xFFFFFFFEull;
        const bool bigOffset = entry.offset > 0xFFFFFFFEull;
        appendU32(cd, 0x02014b50u);
        appendU16(cd, 45);  // version made by (4.5 = Zip64 capable)
        appendU16(cd, (entry.zip64 || bigSize || bigOffset) ? 45 : 20);
        appendU16(cd, entry.flags);
        appendU16(cd, entry.method);
        appendU16(cd, entry.dosTime);
        appendU16(cd, entry.dosDate);
        appendU32(cd, entry.crc);
        appendU32(cd, bigSize ? 0xFFFFFFFFu : static_cast<uint32_t>(entry.compSize));
        appendU32(cd, bigSize ? 0xFFFFFFFFu : static_cast<uint32_t>(entry.size));
        appendU16(cd, static_cast<uint16_t>(entry.name.size()));
        const bool extra = bigSize || bigOffset;
        appendU16(cd, extra ? 28 : 0);
        appendU16(cd, 0);  // comment length
        appendU16(cd, 0);  // disk number start
        appendU16(cd, 0);  // internal attributes
        appendU32(cd, 0);  // external attributes
        appendU32(cd, bigOffset ? 0xFFFFFFFFu : static_cast<uint32_t>(entry.offset));
        cd += entry.name;
        if (extra) {
            appendU16(cd, 0x0001);
            appendU16(cd, static_cast<uint16_t>(bigSize && bigOffset ? 24 : 16));
            if (bigSize) {
                appendU64(cd, entry.size);
                appendU64(cd, entry.compSize);
            }
            if (bigOffset) appendU64(cd, entry.offset);
        }
    }
    if (!writer->write(cd.data(), cd.size())) return 0;
    const uint64_t cdSize = writer->written - cdOffset;
    if (needZip64) {
        // Zip64 end of central directory record + locator.
        const uint64_t z64Offset = writer->written;
        std::string z64;
        appendU32(z64, 0x06064b50u);
        appendU64(z64, 44);  // size of the remaining record
        appendU16(z64, 45);
        appendU16(z64, 45);
        appendU32(z64, 0);
        appendU32(z64, 0);
        appendU64(z64, writer->entries.size());
        appendU64(z64, writer->entries.size());
        appendU64(z64, cdSize);
        appendU64(z64, cdOffset);
        if (!writer->write(z64.data(), z64.size())) return 0;
        std::string loc;
        appendU32(loc, 0x07064b50u);
        appendU32(loc, 0);
        appendU64(loc, z64Offset);
        appendU32(loc, 1);
        if (!writer->write(loc.data(), loc.size())) return 0;
    }
    std::string eocd;
    appendU32(eocd, 0x06054b50u);
    appendU16(eocd, 0);
    appendU16(eocd, 0);
    appendU16(eocd, writer->entries.size() > 0xFFFE
                         ? 0xFFFF
                         : static_cast<uint16_t>(writer->entries.size()));
    appendU16(eocd, writer->entries.size() > 0xFFFE
                         ? 0xFFFF
                         : static_cast<uint16_t>(writer->entries.size()));
    appendU32(eocd, cdSize > 0xFFFFFFFEull ? 0xFFFFFFFFu : static_cast<uint32_t>(cdSize));
    appendU32(eocd, cdOffset > 0xFFFFFFFEull ? 0xFFFFFFFFu : static_cast<uint32_t>(cdOffset));
    appendU16(eocd, static_cast<uint16_t>(writer->comment.size()));
    eocd += writer->comment;
    const bool ok = writer->write(eocd.data(), eocd.size()) && !writer->failed;
    writer->close();
    return ok ? 1 : 0;
}


}  // namespace

// ---------------------------------------------------------------------------
// Flat C ABI used by std/zip.mkod
// ---------------------------------------------------------------------------
extern "C" {

// --- writer ---------------------------------------------------------------
void* mk_zip_writer_open(const char* path) {
    if (path == nullptr || *path == '\0') return nullptr;
    auto* writer = new ZipWriterHandle();
    writer->path = path;
    return writer;
}

// Adds a stored (uncompressed) entry.
int32_t mk_zip_writer_add(void* handle, const char* name, const void* data, int64_t length) {
    return zipWriterAdd(handle, name, data, length, -1);
}

// Adds an entry compressed with DEFLATE level 6 (falls back to stored).
int32_t mk_zip_writer_add_deflated(void* handle, const char* name, const void* data,
                                   int64_t length) {
    return zipWriterAdd(handle, name, data, length, 6);
}

// Adds an entry with an explicit DEFLATE level (0-9; 0 = stored).
int32_t mk_zip_writer_add_ex(void* handle, const char* name, const void* data, int64_t length,
                             int32_t level) {
    if (level < 0) level = 0;
    if (level > 9) level = 9;
    if (level == 0) return zipWriterAdd(handle, name, data, length, -1);
    return zipWriterAdd(handle, name, data, length, level);
}

// Adds a file from disk; stored entries stream in chunks.
int32_t mk_zip_writer_add_file(void* handle, const char* name, const char* diskPath,
                               int32_t level) {
    if (level < 0) level = 0;
    if (level > 9) level = 9;
    return zipWriterAddFile(handle, diskPath, name, level == 0 ? -1 : level);
}

// Sets the archive comment (written into the end-of-central-directory record).
int32_t mk_zip_writer_set_comment(void* handle, const char* comment) {
    auto* writer = static_cast<ZipWriterHandle*>(handle);
    if (writer == nullptr) return 0;
    const std::string text = comment == nullptr ? std::string() : std::string(comment);
    if (text.size() > 65535) {
        mk_rt_set_last_error("archive comment is longer than 65535 bytes");
        return 0;
    }
    writer->comment = text;
    return 1;
}

int32_t mk_zip_writer_finish(void* handle) {
    auto* writer = static_cast<ZipWriterHandle*>(handle);
    if (writer == nullptr) return 0;
    const int32_t ok = zipWriterFinish(writer);
    delete writer;
    return ok;
}

void mk_zip_writer_free(void* handle) {
    auto* writer = static_cast<ZipWriterHandle*>(handle);
    if (writer == nullptr) return;
    writer->close();
    delete writer;
}

// --- reader ---------------------------------------------------------------
int32_t mk_zip_list(const char* path, void* outNames) {
    if (path == nullptr || outNames == nullptr) return -1;
    auto& names = *static_cast<std::vector<std::string>*>(outNames);
    names.clear();
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) {
        mk_rt_set_last_error(error.c_str());
        return -1;
    }
    for (const ZipEntryInfo& entry : archive.entries) names.push_back(entry.name);
    return static_cast<int32_t>(names.size());
}

int32_t mk_zip_has(const char* path, const char* name) {
    if (path == nullptr || name == nullptr) return 0;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) return 0;
    return findEntry(archive, name) != nullptr ? 1 : 0;
}

// Number of entries with this name (duplicates are allowed in ZIP).
int32_t mk_zip_name_count(const char* path, const char* name) {
    if (path == nullptr || name == nullptr) return 0;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) return 0;
    int32_t count = 0;
    for (const ZipEntryInfo& entry : archive.entries)
        if (entry.name == name) ++count;
    return count;
}


int32_t mk_zip_read_text(const char* path, const char* name, void* outText) {
    if (path == nullptr || name == nullptr || outText == nullptr) return 0;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) {
        mk_rt_set_last_error(error.c_str());
        return 0;
    }
    const ZipEntryInfo* info = findEntry(archive, name);
    if (info == nullptr) {
        mk_rt_set_last_error("entry not found");
        return 0;
    }
    std::string data;
    if (!zipReadEntryFrom(archive, *info, data, error, 0)) {
        mk_rt_set_last_error(error.c_str());
        return 0;
    }
    strOut(outText) = std::move(data);
    return 1;
}

int32_t mk_zip_read_bytes(const char* path, const char* name, void* outBytes) {
    if (path == nullptr || name == nullptr || outBytes == nullptr) return 0;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) {
        mk_rt_set_last_error(error.c_str());
        return 0;
    }
    const ZipEntryInfo* info = findEntry(archive, name);
    if (info == nullptr) {
        mk_rt_set_last_error("entry not found");
        return 0;
    }
    std::string data;
    if (!zipReadEntryFrom(archive, *info, data, error, 0)) {
        mk_rt_set_last_error(error.c_str());
        return 0;
    }
    auto& bytes = *static_cast<std::vector<uint8_t>*>(outBytes);
    bytes.assign(data.begin(), data.end());
    return 1;
}

int32_t mk_zip_extract_file(const char* path, const char* name, const char* outPath) {
    if (path == nullptr || name == nullptr || outPath == nullptr) return 0;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) {
        mk_rt_set_last_error(error.c_str());
        return 0;
    }
    const ZipEntryInfo* info = findEntry(archive, name);
    if (info == nullptr) {
        mk_rt_set_last_error("entry not found");
        return 0;
    }
    std::string data;
    if (!zipReadEntryFrom(archive, *info, data, error, 0)) {
        mk_rt_set_last_error(error.c_str());
        return 0;
    }
    std::error_code ec;
    std::filesystem::path target(utf8ToWide(outPath));
    if (target.has_parent_path()) std::filesystem::create_directories(target.parent_path(), ec);
    if (!writeWholeFile(outPath, data)) {
        mk_rt_set_last_error("cannot write the extracted file");
        return 0;
    }
    return 1;
}

int32_t mk_zip_extract_all(const char* path, const char* destDir) {
    if (path == nullptr || destDir == nullptr) return 0;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) {
        mk_rt_set_last_error(error.c_str());
        return 0;
    }
    const std::filesystem::path root(utf8ToWide(destDir));
    uint64_t total = 0;
    size_t count = 0;
    for (const ZipEntryInfo& entry : archive.entries) {
        if (entry.name.empty() || entry.name.back() == '/') continue;  // directory entry
        if (++count > zipLimits.maxEntries) {
            mk_rt_set_last_error("archive has too many entries");
            return 0;
        }
        std::string clean;
        if (!safeEntryPath(entry.name, clean, error)) {
            mk_rt_set_last_error(error.c_str());
            return 0;
        }
        if (entry.uncompSize > zipLimits.maxTotalSize - total) {
            mk_rt_set_last_error("archive exceeds the configured total size limit");
            return 0;
        }
        std::string data;
        if (!zipReadEntryFrom(archive, entry, data, error, zipLimits.maxTotalSize - total)) {
            mk_rt_set_last_error(error.c_str());
            return 0;
        }
        total += data.size();
        std::error_code ec;
        const std::filesystem::path target = root / std::filesystem::path(utf8ToWide(clean));
        if (target.has_parent_path()) std::filesystem::create_directories(target.parent_path(), ec);
        if (!writeWholeFile(wideToUtf8(target.wstring()), data)) {
            mk_rt_set_last_error("cannot write an extracted file");
            return 0;
        }
    }
    return 1;
}


// --- metadata and limits ---------------------------------------------------
// Limits: 0 or negative keeps the current value. Defaults: 64 MiB per entry,
// 200:1 ratio, 1 GiB total extracted size, 100000 entries.
int32_t mk_zip_set_limits(int64_t maxEntrySize, int64_t maxRatio) {
    if (maxEntrySize > 0) zipLimits.maxEntrySize = static_cast<size_t>(maxEntrySize);
    if (maxRatio > 0) zipLimits.maxRatio = static_cast<size_t>(maxRatio);
    return 1;
}

int32_t mk_zip_set_limits_ex(int64_t maxTotalSize, int64_t maxEntries) {
    if (maxTotalSize > 0) zipLimits.maxTotalSize = static_cast<uint64_t>(maxTotalSize);
    if (maxEntries > 0) zipLimits.maxEntries = static_cast<size_t>(maxEntries);
    return 1;
}

// Fallback code page for names without the UTF-8 flag (default 437).
int32_t mk_zip_set_code_page(int32_t codePage) {
    if (codePage <= 0) return 0;
    zipLimits.fallbackCodePage = static_cast<unsigned>(codePage);
    return 1;
}

// Compression method of an entry: 0 stored, 8 deflate, -1 missing/unreadable.
int32_t mk_zip_entry_method(const char* path, const char* name) {
    if (path == nullptr || name == nullptr) return -1;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) return -1;
    const ZipEntryInfo* info = findEntry(archive, name);
    return info == nullptr ? -1 : static_cast<int32_t>(info->method);
}

// Uncompressed size of an entry, or -1.
int64_t mk_zip_entry_size(const char* path, const char* name) {
    if (path == nullptr || name == nullptr) return -1;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) return -1;
    const ZipEntryInfo* info = findEntry(archive, name);
    return info == nullptr ? -1 : static_cast<int64_t>(info->uncompSize);
}

// Compressed (stored) size of an entry, or -1.
int64_t mk_zip_entry_compressed_size(const char* path, const char* name) {
    if (path == nullptr || name == nullptr) return -1;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) return -1;
    const ZipEntryInfo* info = findEntry(archive, name);
    return info == nullptr ? -1 : static_cast<int64_t>(info->compSize);
}

// CRC-32 stored in the central directory, or -1.
int64_t mk_zip_entry_crc(const char* path, const char* name) {
    if (path == nullptr || name == nullptr) return -1;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) return -1;
    const ZipEntryInfo* info = findEntry(archive, name);
    return info == nullptr ? -1 : static_cast<int64_t>(info->crc);
}

// DOS modification time as "YYYY-MM-DD HH:MM:SS", or "" when missing.
int32_t mk_zip_entry_time(const char* path, const char* name, void* outText) {
    if (path == nullptr || name == nullptr || outText == nullptr) return 0;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) return 0;
    const ZipEntryInfo* info = findEntry(archive, name);
    if (info == nullptr) return 0;
    const int year = 1980 + ((info->dosDate >> 9) & 0x7F);
    const int month = (info->dosDate >> 5) & 0x0F;
    const int day = info->dosDate & 0x1F;
    const int hour = (info->dosTime >> 11) & 0x1F;
    const int minute = (info->dosTime >> 5) & 0x3F;
    const int second = (info->dosTime & 0x1F) * 2;
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d %02d:%02d:%02d", year, month, day, hour,
                  minute, second);
    strOut(outText) = buffer;
    return 1;
}

// Archive comment ("" when none).
int32_t mk_zip_archive_comment(const char* path, void* outText) {
    if (path == nullptr || outText == nullptr) return 0;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) return 0;
    strOut(outText) = archive.comment;
    return 1;
}

// True (1) when the archive uses Zip64 structures.
int32_t mk_zip_is_zip64(const char* path) {
    if (path == nullptr) return 0;
    ZipArchive archive;
    std::string error;
    if (!parseZipArchive(path, archive, error)) return 0;
    return archive.zip64 ? 1 : 0;
}

}  // extern "C"

