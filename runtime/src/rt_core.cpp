// rt_core.cpp - MKOD runtime: process start-up, arguments, environment,
// error reporting and the shared helpers of the C ABI (MarkK 1.0).
//
// Every entry point below has C linkage and only uses C-compatible types:
//   - strings are NUL terminated UTF-8 (`const char*`),
//   - out-parameters are `void*` pointing at MKOD values (`str` -> std::string,
//     `[T]` -> std::vector<T>) which the generated code and this library agree
//     on because both are compiled by the same MSVC toolchain,
//   - handles are `void*`.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

std::vector<std::string>& argumentStorage() {
    static std::vector<std::string> args;
    return args;
}

std::string& lastErrorStorage() {
    static std::string message;
    return message;
}

// Writes UTF-8 text to a standard handle in a way every Windows console host
// understands: WriteConsoleW for real consoles (independent of the active code
// page) and a conversion to the console code page when the stream is captured
// by a pipe (Windows PowerShell 5.1 and cmd.exe decode native output with the
// console code page).
void writeUtf8ToHandle(HANDLE handle, const std::string& utf8) {
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE || utf8.empty()) return;
    DWORD mode = 0;
    if (GetConsoleMode(handle, &mode) != 0) {
        const int length =
            MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (length > 0) {
            std::wstring wide(static_cast<std::size_t>(length), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(),
                                length);
            std::size_t offset = 0;
            while (offset < wide.size()) {
                const DWORD chunk = static_cast<DWORD>(
                    (wide.size() - offset) < 16384 ? (wide.size() - offset) : 16384);
                DWORD written = 0;
                if (WriteConsoleW(handle, wide.data() + offset, chunk, &written, nullptr) == 0 ||
                    written == 0) {
                    break;
                }
                offset += written;
            }
            return;
        }
    }
    const UINT codePage = GetConsoleOutputCP();
    if (codePage != 0 && codePage != CP_UTF8) {
        const int length =
            MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        if (length > 0) {
            std::wstring wide(static_cast<std::size_t>(length), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(),
                                length);
            const int converted = WideCharToMultiByte(codePage, 0, wide.data(), length, nullptr, 0,
                                                      nullptr, nullptr);
            if (converted > 0) {
                std::string encoded(static_cast<std::size_t>(converted), '\0');
                WideCharToMultiByte(codePage, 0, wide.data(), length, encoded.data(), converted,
                                    nullptr, nullptr);
                DWORD written = 0;
                WriteFile(handle, encoded.data(), static_cast<DWORD>(encoded.size()), &written,
                          nullptr);
                return;
            }
        }
    }
    DWORD written = 0;
    WriteFile(handle, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
}

void writeStdout(const std::string& utf8) {
    writeUtf8ToHandle(GetStdHandle(STD_OUTPUT_HANDLE), utf8);
}

}  // namespace

extern "C" {

void mk_rt_init(int argc, char** argv) {
    // MKOD strings are UTF-8; the console writers below translate them for the
    // active console host, so the global code page is left untouched.
    std::vector<std::string>& args = argumentStorage();
    args.clear();
    for (int i = 0; i < argc; ++i) args.emplace_back(argv[i] ? argv[i] : "");
}

void mk_rt_exit(int32_t code) { std::exit(static_cast<int>(code)); }

void mk_rt_print_i32(int32_t value) { writeStdout(std::to_string(value) + "\n"); }

void mk_rt_print_i64(int64_t value) { writeStdout(std::to_string(value) + "\n"); }

void mk_rt_print_f32(float value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%f\n", static_cast<double>(value));
    writeStdout(buffer);
}

void mk_rt_print_f64(double value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%f\n", value);
    writeStdout(buffer);
}

void mk_rt_print_line(const char* text) {
    writeStdout(text == nullptr ? std::string("\n") : std::string(text) + "\n");
}

void mk_rt_write(const char* text) {
    if (text != nullptr) writeStdout(text);
}

int32_t mk_rt_arg_count() { return static_cast<int32_t>(argumentStorage().size()); }

int32_t mk_rt_arg(int32_t index, void* out) {
    std::vector<std::string>& args = argumentStorage();
    if (index < 0 || static_cast<std::size_t>(index) >= args.size()) return 0;
    if (out != nullptr) *static_cast<std::string*>(out) = args[static_cast<std::size_t>(index)];
    return 1;
}

int32_t mk_rt_env_get(const char* name, void* out) {
    if (name == nullptr) return 0;
    const DWORD needed = GetEnvironmentVariableA(name, nullptr, 0);
    if (needed == 0) return 0;
    std::string value(needed, '\0');
    const DWORD written = GetEnvironmentVariableA(name, value.data(), needed);
    if (written == 0) return 0;
    value.resize(written);
    if (out != nullptr) *static_cast<std::string*>(out) = value;
    return 1;
}

int32_t mk_rt_env_set(const char* name, const char* value) {
    if (name == nullptr) return 0;
    return SetEnvironmentVariableA(name, value) != 0 ? 1 : 0;
}

int32_t mk_rt_env_unset(const char* name) {
    if (name == nullptr) return 0;
    return SetEnvironmentVariableA(name, nullptr) != 0 ? 1 : 0;
}

int64_t mk_rt_last_error() { return static_cast<int64_t>(GetLastError()); }

void mk_rt_error_text(int64_t code, void* out) {
    LPSTR buffer = nullptr;
    const DWORD length = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(code), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPSTR>(&buffer), 0, nullptr);
    std::string message;
    if (length != 0 && buffer != nullptr) {
        message.assign(buffer, length);
        while (!message.empty() && (message.back() == '\n' || message.back() == '\r')) {
            message.pop_back();
        }
    }
    if (buffer != nullptr) LocalFree(buffer);
    if (message.empty()) message = "Windows error " + std::to_string(code);
    if (out != nullptr) *static_cast<std::string*>(out) = message;
}

void mk_rt_set_last_error(const char* message) {
    lastErrorStorage() = message == nullptr ? std::string() : std::string(message);
}

void mk_rt_get_last_message(void* out) {
    if (out != nullptr) *static_cast<std::string*>(out) = lastErrorStorage();
}

}  // extern "C"