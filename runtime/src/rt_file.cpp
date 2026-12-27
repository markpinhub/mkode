// rt_file.cpp - MKOD runtime: streaming file handles (MarkK 1.0.5).
//
// std/file.mkod wraps these in the `File` struct: open a file once and read or
// write it in parts (chunks, lines, byte arrays), seek, tell, flush. Paths are
// UTF-8 and converted to UTF-16, so any Windows file name works. The handle is
// a C `FILE*`; it is never dereferenced here, so a closed or null handle is
// simply rejected.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

std::wstring toWide(const char* utf8) {
    if (utf8 == nullptr) return std::wstring();
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (length <= 1) return std::wstring();
    std::wstring wide(static_cast<size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide.data(), length);
    return wide;
}

std::wstring toWideMode(const char* mode) {
    std::wstring out;
    if (mode != nullptr) {
        for (const char* p = mode; *p != '\0'; ++p) out.push_back(static_cast<wchar_t>(*p));
    }
    if (out.empty()) out = L"rb";
    return out;
}

FILE* asFile(void* handle) { return static_cast<FILE*>(handle); }

}  // namespace

extern "C" {

// mode: "r", "rb", "w", "wb", "a", "ab", "r+", "w+", "a+" (fopen syntax).
// Returns null when the file cannot be opened; last_error() has the reason.
void* mk_file_open(const char* path, const char* mode) {
    if (path == nullptr) return nullptr;
    FILE* handle = nullptr;
    const std::wstring widePath = toWide(path);
    const std::wstring wideMode = toWideMode(mode);
    if (_wfopen_s(&handle, widePath.c_str(), wideMode.c_str()) != 0) {
        mk_rt_set_last_error("cannot open file");
        return nullptr;
    }
    return handle;
}

int32_t mk_file_close(void* handle) {
    if (handle == nullptr) return 1;
    return std::fclose(asFile(handle)) == 0 ? 1 : 0;
}

// Reads up to maxBytes into `buffer` (a raw pointer). Returns the byte count.
int64_t mk_file_read(void* handle, char* buffer, int64_t maxBytes) {
    if (handle == nullptr || buffer == nullptr || maxBytes <= 0) return 0;
    return static_cast<int64_t>(
        std::fread(buffer, 1, static_cast<size_t>(maxBytes), asFile(handle)));
}

// Reads up to maxBytes into a `str` out-parameter. Returns the byte count.
int64_t mk_file_read_text(void* handle, int64_t maxBytes, void* out) {
    if (out == nullptr) return 0;
    std::string* target = static_cast<std::string*>(out);
    target->clear();
    if (handle == nullptr || maxBytes <= 0) return 0;
    std::string buffer(static_cast<size_t>(maxBytes), '\0');
    const size_t read = std::fread(buffer.data(), 1, buffer.size(), asFile(handle));
    buffer.resize(read);
    *target = std::move(buffer);
    return static_cast<int64_t>(read);
}

// Reads one line into a `str` out-parameter without the line ending ("\n" or
// "\r\n"). Returns the byte count, or -1 at end of file with nothing read.
int64_t mk_file_read_line(void* handle, void* out) {
    if (out == nullptr) return -1;
    std::string* target = static_cast<std::string*>(out);
    target->clear();
    if (handle == nullptr) return -1;
    FILE* file = asFile(handle);
    std::string line;
    int ch = 0;
    bool any = false;
    while ((ch = std::fgetc(file)) != EOF) {
        any = true;
        if (ch == '\n') break;
        line.push_back(static_cast<char>(ch));
    }
    if (!any) return -1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    *target = std::move(line);
    return static_cast<int64_t>(target->size());
}

// Reads everything that is left into a `str` out-parameter.
int64_t mk_file_read_all(void* handle, void* out) {
    if (out == nullptr) return 0;
    std::string* target = static_cast<std::string*>(out);
    target->clear();
    if (handle == nullptr) return 0;
    FILE* file = asFile(handle);
    std::string data;
    char chunk[65536];
    for (;;) {
        const size_t read = std::fread(chunk, 1, sizeof(chunk), file);
        if (read == 0) break;
        data.append(chunk, read);
    }
    *target = std::move(data);
    return static_cast<int64_t>(target->size());
}

// Reads up to maxBytes into a `[u8]` out-parameter. Returns the byte count.
int64_t mk_file_read_bytes(void* handle, int64_t maxBytes, void* out) {
    if (out == nullptr) return 0;
    auto* target = static_cast<std::vector<uint8_t>*>(out);
    target->clear();
    if (handle == nullptr || maxBytes <= 0) return 0;
    std::vector<uint8_t> buffer(static_cast<size_t>(maxBytes));
    const size_t read = std::fread(buffer.data(), 1, buffer.size(), asFile(handle));
    buffer.resize(read);
    *target = std::move(buffer);
    return static_cast<int64_t>(read);
}

// Writes `length` bytes (or the whole NUL-terminated string when length < 0).
// Returns the byte count written, or -1 when the handle is null.
int64_t mk_file_write(void* handle, const char* data, int64_t length) {
    if (handle == nullptr || data == nullptr) return -1;
    const int64_t size = length < 0 ? static_cast<int64_t>(std::strlen(data)) : length;
    if (size <= 0) return 0;
    return static_cast<int64_t>(
        std::fwrite(data, 1, static_cast<size_t>(size), asFile(handle)));
}

// Writes a `[u8]` value. Returns the byte count written.
int64_t mk_file_write_bytes(void* handle, void* bytes) {
    if (handle == nullptr || bytes == nullptr) return -1;
    const auto* data = static_cast<std::vector<uint8_t>*>(bytes);
    if (data->empty()) return 0;
    return static_cast<int64_t>(
        std::fwrite(data->data(), 1, data->size(), asFile(handle)));
}

// origin: 0 = start, 1 = current position, 2 = end. Returns the new position
// or -1 when the seek failed.
int64_t mk_file_seek(void* handle, int64_t offset, int32_t origin) {
    if (handle == nullptr) return -1;
    int whence = SEEK_SET;
    if (origin == 1) whence = SEEK_CUR;
    else if (origin == 2) whence = SEEK_END;
    if (_fseeki64(asFile(handle), offset, whence) != 0) return -1;
    return _ftelli64(asFile(handle));
}

int64_t mk_file_tell(void* handle) {
    if (handle == nullptr) return -1;
    return _ftelli64(asFile(handle));
}

// Size of the open file in bytes; the read position is restored.
int64_t mk_file_size(void* handle) {
    if (handle == nullptr) return -1;
    FILE* file = asFile(handle);
    const int64_t position = _ftelli64(file);
    if (_fseeki64(file, 0, SEEK_END) != 0) return -1;
    const int64_t size = _ftelli64(file);
    if (position >= 0) _fseeki64(file, position, SEEK_SET);
    return size;
}

int32_t mk_file_flush(void* handle) {
    if (handle == nullptr) return 0;
    return std::fflush(asFile(handle)) == 0 ? 1 : 0;
}

int32_t mk_file_eof(void* handle) {
    if (handle == nullptr) return 1;
    return std::feof(asFile(handle)) != 0 ? 1 : 0;
}

int32_t mk_file_error(void* handle) {
    if (handle == nullptr) return 0;
    return std::ferror(asFile(handle)) != 0 ? 1 : 0;
}

}  // extern "C"
