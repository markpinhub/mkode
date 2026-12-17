// rt_fs.cpp - MKOD runtime: files, directories, paths and file search.
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

fs::path toPath(const char* utf8) {
    if (utf8 == nullptr) return fs::path();
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (length <= 1) return fs::path();
    std::wstring wide(static_cast<size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide.data(), length);
    return fs::path(wide);
}

std::string fromPath(const fs::path& path) {
    const std::wstring wide = path.wstring();
    if (wide.empty()) return std::string();
    const int length =
        WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return std::string();
    std::string utf8(static_cast<size_t>(length - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, utf8.data(), length, nullptr, nullptr);
    return utf8;
}

void setError(const std::error_code& ec) {
    if (!ec) return;
    mk_rt_set_last_error(ec.message().c_str());
}

std::string readAll(const fs::path& path, bool& ok) {
    std::ifstream in(path, std::ios::binary);
    ok = static_cast<bool>(in);
    if (!ok) return std::string();
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}  // namespace

extern "C" {

int32_t mk_fs_exists(const char* path) {
    std::error_code ec;
    return fs::exists(toPath(path), ec) ? 1 : 0;
}

int32_t mk_fs_is_file(const char* path) {
    std::error_code ec;
    return fs::is_regular_file(toPath(path), ec) ? 1 : 0;
}

int32_t mk_fs_is_dir(const char* path) {
    std::error_code ec;
    return fs::is_directory(toPath(path), ec) ? 1 : 0;
}

int64_t mk_fs_size(const char* path) {
    std::error_code ec;
    const auto size = fs::file_size(toPath(path), ec);
    return ec ? -1 : static_cast<int64_t>(size);
}

int64_t mk_fs_mtime_ms(const char* path) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(toPath(path).c_str(), GetFileExInfoStandard, &data)) return -1;
    ULARGE_INTEGER value;
    value.LowPart = data.ftLastWriteTime.dwLowDateTime;
    value.HighPart = data.ftLastWriteTime.dwHighDateTime;
    return static_cast<int64_t>(value.QuadPart / 10000ull) - 11644473600000ll;
}

int32_t mk_fs_read(const char* path, void* out) {
    if (out == nullptr) return 0;
    bool ok = false;
    std::string data = readAll(toPath(path), ok);
    if (!ok) {
        mk_rt_set_last_error("cannot read file");
        return 0;
    }
    *static_cast<std::string*>(out) = std::move(data);
    return 1;
}

int32_t mk_fs_write(const char* path, const char* data, int64_t length) {
    const fs::path target = toPath(path);
    if (target.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(target.parent_path(), ec);
    }
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    if (!out) return 0;
    const int64_t size = length < 0 ? static_cast<int64_t>(std::strlen(data)) : length;
    if (size > 0) out.write(data, static_cast<std::streamsize>(size));
    return out ? 1 : 0;
}

int32_t mk_fs_append(const char* path, const char* data, int64_t length) {
    const fs::path target = toPath(path);
    if (target.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(target.parent_path(), ec);
    }
    std::ofstream out(target, std::ios::binary | std::ios::app);
    if (!out) return 0;
    const int64_t size = length < 0 ? static_cast<int64_t>(std::strlen(data)) : length;
    if (size > 0) out.write(data, static_cast<std::streamsize>(size));
    return out ? 1 : 0;
}

int32_t mk_fs_remove(const char* path) {
    std::error_code ec;
    const auto removed = fs::remove(toPath(path), ec);
    return ec ? 0 : (removed ? 1 : 0);
}

int32_t mk_fs_rename(const char* from, const char* to) {
    std::error_code ec;
    fs::rename(toPath(from), toPath(to), ec);
    setError(ec);
    return ec ? 0 : 1;
}

int32_t mk_fs_copy(const char* from, const char* to, int32_t overwrite) {
    std::error_code ec;
    const fs::path target = toPath(to);
    if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
    const auto options = overwrite ? fs::copy_options::overwrite_existing : fs::copy_options::none;
    fs::copy_file(toPath(from), target, options, ec);
    setError(ec);
    return ec ? 0 : 1;
}

int32_t mk_fs_mkdir(const char* path) {
    std::error_code ec;
    fs::create_directories(toPath(path), ec);
    setError(ec);
    return ec ? 0 : 1;
}

int32_t mk_fs_rmdir(const char* path) {
    std::error_code ec;
    fs::remove_all(toPath(path), ec);
    setError(ec);
    return ec ? 0 : 1;
}

int32_t mk_fs_list(const char* dir, void* names) {
    if (names == nullptr) return 0;
    std::error_code ec;
    auto& out = *static_cast<std::vector<std::string>*>(names);
    out.clear();
    for (const fs::directory_entry& entry : fs::directory_iterator(toPath(dir), ec)) {
        out.push_back(fromPath(entry.path().filename()));
    }
    setError(ec);
    return ec ? 0 : static_cast<int32_t>(out.size());
}

int32_t mk_fs_list_recursive(const char* dir, const char* pattern, void* names) {
    if (names == nullptr) return 0;
    std::error_code ec;
    auto& out = *static_cast<std::vector<std::string>*>(names);
    out.clear();
    const std::string match = pattern == nullptr ? std::string("*") : std::string(pattern);
    for (const fs::directory_entry& entry : fs::recursive_directory_iterator(toPath(dir), ec)) {
        if (!entry.is_regular_file()) continue;
        const std::string name = fromPath(entry.path().filename());
        if (match != "*" && match.size() > 1 && match[0] == '*') {
            const std::string suffix = match.substr(1);
            if (name.size() < suffix.size() ||
                name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) {
                continue;
            }
        } else if (match != "*" && name != match) {
            continue;
        }
        out.push_back(fromPath(entry.path()));
    }
    setError(ec);
    return ec ? 0 : static_cast<int32_t>(out.size());
}

void mk_fs_cwd(void* out) {
    if (out == nullptr) return;
    std::error_code ec;
    *static_cast<std::string*>(out) = fromPath(fs::current_path(ec));
}

int32_t mk_fs_set_cwd(const char* path) {
    std::error_code ec;
    fs::current_path(toPath(path), ec);
    setError(ec);
    return ec ? 0 : 1;
}

void mk_fs_temp_dir(void* out) {
    if (out == nullptr) return;
    wchar_t buffer[MAX_PATH + 1];
    const DWORD length = GetTempPathW(MAX_PATH, buffer);
    *static_cast<std::string*>(out) =
        fromPath(fs::path(std::wstring(buffer, buffer + length)));
}

void mk_fs_exe_path(void* out) {
    if (out == nullptr) return;
    wchar_t buffer[32768];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, 32768);
    *static_cast<std::string*>(out) = fromPath(fs::path(std::wstring(buffer, buffer + length)));
}

void mk_fs_full_path(const char* path, void* out) {
    if (out == nullptr) return;
    std::error_code ec;
    *static_cast<std::string*>(out) = fromPath(fs::absolute(toPath(path), ec).lexically_normal());
}

void mk_path_join(const char* left, const char* right, void* out) {
    if (out == nullptr) return;
    fs::path result = toPath(left);
    result /= toPath(right);
    *static_cast<std::string*>(out) = fromPath(result);
}

void mk_path_parent(const char* path, void* out) {
    if (out == nullptr) return;
    *static_cast<std::string*>(out) = fromPath(toPath(path).parent_path());
}

void mk_path_file_name(const char* path, void* out) {
    if (out == nullptr) return;
    *static_cast<std::string*>(out) = fromPath(toPath(path).filename());
}

void mk_path_file_stem(const char* path, void* out) {
    if (out == nullptr) return;
    *static_cast<std::string*>(out) = fromPath(toPath(path).stem());
}

void mk_path_extension(const char* path, void* out) {
    if (out == nullptr) return;
    std::string extension = fromPath(toPath(path).extension());
    if (!extension.empty() && extension[0] == '.') extension.erase(0, 1);
    *static_cast<std::string*>(out) = extension;
}

int32_t mk_fs_read_bytes(const char* path, void* out) {
    if (out == nullptr) return 0;
    bool ok = false;
    const std::string data = readAll(toPath(path), ok);
    if (!ok) return 0;
    auto& bytes = *static_cast<std::vector<std::uint8_t>*>(out);
    bytes.assign(data.begin(), data.end());
    return 1;
}

int32_t mk_fs_write_bytes(const char* path, void* bytes) {
    if (bytes == nullptr) return 0;
    const auto& buffer = *static_cast<std::vector<std::uint8_t>*>(bytes);
    const fs::path target = toPath(path);
    if (target.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(target.parent_path(), ec);
    }
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    if (!out) return 0;
    if (!buffer.empty()) {
        out.write(reinterpret_cast<const char*>(buffer.data()),
                  static_cast<std::streamsize>(buffer.size()));
    }
    return out ? 1 : 0;
}

}  // extern "C"