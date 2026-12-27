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
#include <bcrypt.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <charconv>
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

// Buffered UTF-8 console/file writer. Before 1.0.1 every print_line call did
// GetStdHandle + GetConsoleMode + MultiByteToWideChar + WriteFile (and built a
// temporary std::string), so 100k lines took ~1.8 s. This writer keeps a 64 KiB
// buffer for redirected stdout and a line buffer for real consoles, caches the
// console mode / code page and converts UTF-8 once per flush.
class OutputWriter {
public:
    OutputWriter() { buffer_.reserve(kBufferSize); }
    ~OutputWriter() { flush(); }

    void append(const char* data, std::size_t size, bool endOfLine) {
        if (data == nullptr || size == 0) return;
        if (!initialized_) initialize();
        buffer_.append(data, size);
        if (console_) {
            if (endOfLine || buffer_.size() >= kConsoleFlush) flush();
        } else if (buffer_.size() >= kBufferSize) {
            flush();
        }
    }

    void appendChar(char value, bool endOfLine) { append(&value, 1, endOfLine); }

    void flush() {
        if (buffer_.empty()) return;
        if (!initialized_) initialize();
        if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE) {
            if (console_) writeConsole(buffer_.data(), buffer_.size());
            else writeRedirected(buffer_.data(), buffer_.size());
        }
        buffer_.clear();
    }

private:
    static constexpr std::size_t kBufferSize = 64 * 1024;
    static constexpr std::size_t kConsoleFlush = 8 * 1024;

    void initialize() {
        initialized_ = true;
        handle_ = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        console_ = handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE &&
                   GetConsoleMode(handle_, &mode) != 0;
        codePage_ = GetConsoleOutputCP();
    }

    void writeConsole(const char* data, std::size_t size) {
        bool ascii = true;
        for (std::size_t i = 0; i < size; ++i) {
            if (static_cast<unsigned char>(data[i]) >= 0x80) { ascii = false; break; }
        }
        if (ascii) { writeAll(data, size); return; }
        const int length = MultiByteToWideChar(CP_UTF8, 0, data, static_cast<int>(size), nullptr, 0);
        if (length <= 0) { writeAll(data, size); return; }
        wide_.resize(static_cast<std::size_t>(length));
        MultiByteToWideChar(CP_UTF8, 0, data, static_cast<int>(size), wide_.data(), length);
        std::size_t offset = 0;
        while (offset < wide_.size()) {
            const DWORD chunk = static_cast<DWORD>(
                (wide_.size() - offset) < 16384 ? (wide_.size() - offset) : 16384);
            DWORD written = 0;
            if (WriteConsoleW(handle_, wide_.data() + offset, chunk, &written, nullptr) == 0 ||
                written == 0) break;
            offset += written;
        }
    }

    void writeRedirected(const char* data, std::size_t size) {
        bool ascii = true;
        for (std::size_t i = 0; i < size; ++i) {
            if (static_cast<unsigned char>(data[i]) >= 0x80) { ascii = false; break; }
        }
        if (ascii) { writeAll(data, size); return; }
        if (codePage_ != 0 && codePage_ != CP_UTF8) {
            const int length =
                MultiByteToWideChar(CP_UTF8, 0, data, static_cast<int>(size), nullptr, 0);
            if (length > 0) {
                wide_.resize(static_cast<std::size_t>(length));
                MultiByteToWideChar(CP_UTF8, 0, data, static_cast<int>(size), wide_.data(), length);
                const int converted = WideCharToMultiByte(codePage_, 0, wide_.data(), length,
                                                          nullptr, 0, nullptr, nullptr);
                if (converted > 0) {
                    encoded_.resize(static_cast<std::size_t>(converted));
                    WideCharToMultiByte(codePage_, 0, wide_.data(), length, encoded_.data(),
                                        converted, nullptr, nullptr);
                    writeAll(encoded_.data(), encoded_.size());
                    return;
                }
            }
        }
        writeAll(data, size);
    }

    void writeAll(const char* data, std::size_t size) {
        std::size_t offset = 0;
        while (offset < size) {
            const DWORD chunk =
                static_cast<DWORD>((size - offset) < 65536 ? (size - offset) : 65536);
            DWORD written = 0;
            if (WriteFile(handle_, data + offset, chunk, &written, nullptr) == 0 || written == 0)
                break;
            offset += written;
        }
    }

    HANDLE handle_ = nullptr;
    bool initialized_ = false;
    bool console_ = false;
    UINT codePage_ = 0;
    std::string buffer_;
    std::string encoded_;
    std::wstring wide_;
};

OutputWriter& output() {
    static OutputWriter writer;
    return writer;
}

void writeStdout(const char* data, std::size_t size, bool endOfLine = false) {
    output().append(data, size, endOfLine);
}

void writeStdout(const std::string& text, bool endOfLine = false) {
    output().append(text.data(), text.size(), endOfLine);
}

std::size_t formatUnsigned(char* buffer, std::uint64_t value) {
    char digits[24];
    std::size_t count = 0;
    do {
        digits[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    for (std::size_t i = 0; i < count; ++i) buffer[i] = digits[count - 1 - i];
    return count;
}

std::size_t formatInt(char* buffer, std::int64_t value) {
    if (value < 0) {
        buffer[0] = '-';
        const std::uint64_t magnitude = static_cast<std::uint64_t>(-(value + 1)) + 1;
        return 1 + formatUnsigned(buffer + 1, magnitude);
    }
    return formatUnsigned(buffer, static_cast<std::uint64_t>(value));
}

std::size_t formatFloat(char* buffer, std::size_t capacity, double value) {
    const auto result = std::to_chars(buffer, buffer + capacity, value,
                                      std::chars_format::fixed, 6);
    if (result.ec == std::errc()) return static_cast<std::size_t>(result.ptr - buffer);
    const int written = std::snprintf(buffer, capacity, "%f", value);
    return written > 0 ? static_cast<std::size_t>(written) : 0;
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

void mk_rt_exit(int32_t code) {
    output().flush();
    std::exit(static_cast<int>(code));
}

void mk_rt_stdout_flush() { output().flush(); }

// MKOD 1.0.2: `-g` debug support for the native backend. The generated code
// calls mk_nat_frame_push/mk_nat_frame_pop around every function body when
// the program was built with -g; a panic then prints the active MKOD call
// stack below the source location line (see mk_nat_debug_stack_print).
namespace {
thread_local std::vector<const char*> natFrameNames;
thread_local bool natDebugEnabled = false;
}  // namespace

static void nativePrintStack() {
    if (natFrameNames.empty()) return;
    std::fputs("  call stack:\n", stderr);
    for (std::size_t i = natFrameNames.size(); i > 0; --i) {
        std::fprintf(stderr, "    at fn %s\n", natFrameNames[i - 1]);
    }
}

extern "C" void mk_nat_debug_enable() { natDebugEnabled = true; }

extern "C" void mk_nat_frame_push(const char* name) {
    if (!natDebugEnabled || name == nullptr) return;
    if (natFrameNames.size() < 4096) natFrameNames.push_back(name);
}

extern "C" uint64_t mk_nat_frame_pop(uint64_t result) {
    if (natDebugEnabled && !natFrameNames.empty()) natFrameNames.pop_back();
    return result;
}

extern "C" void mk_nat_debug_stack_print() { nativePrintStack(); }

// Native backend panic helpers (same diagnostics as the C++ runtime).
//
// MKOD 1.0.2: the native backend passes the MKOD source location as one
// interned string "<file.mkod>:<line>:<col>|<fn>" (see native.cpp internSite)
// so the panic prints the same two lines as the MSVC backend:
//   MKOD panic: <message>
//     at <file.mkod>:<line>:<col> in fn <name>
// A null site keeps the original 1.0.1 single-line output.
static void nativePanicSite(const char* message, const char* site) {
    std::fputs("MKOD panic: ", stderr);
    std::fputs(message, stderr);
    std::fputc('\n', stderr);
    if (site != nullptr && *site != '\0') {
        const char* bar = std::strrchr(site, '|');
        const std::string where = bar == nullptr ? std::string(site) : std::string(site, bar);
        const std::string fn = bar == nullptr ? std::string() : std::string(bar + 1);
        std::fprintf(stderr, "  at %s in fn %s\n", where.c_str(),
                     fn.empty() ? "<entry>" : fn.c_str());
    }
    nativePrintStack();
    std::fflush(stderr);
    std::abort();
}

void mk_rt_panic_div_zero() {
    nativePanicSite("integer division by zero", nullptr);
}

void mk_rt_panic_mod_zero() {
    nativePanicSite("integer modulo by zero", nullptr);
}

// Located variants used by the native backend (MKOD 1.0.2). `site` is the
// interned "<file>:<line>:<col>|<fn>" string.
void mk_rt_panic_div_zero_at(const char* site) {
    nativePanicSite("integer division by zero", site);
}

void mk_rt_panic_mod_zero_at(const char* site) {
    nativePanicSite("integer modulo by zero", site);
}

// MKOD 1.0.5: a checked integer -> enum conversion (`n as Color`) that received
// a number which is not one of the enum's variant values. Same message as the
// MSVC backend's mkod::castToEnum.
void mk_rt_panic_enum(const char* enumName, int64_t value, const char* site) {
    char buffer[256];
    std::snprintf(buffer, sizeof(buffer), "invalid value %lld for enum '%s'",
                  static_cast<long long>(value), enumName != nullptr ? enumName : "?");
    nativePanicSite(buffer, site);
}

// MKOD 1.0.5 stage 4: `unwrap()` / `unwrap_err()` on the wrong variant. The
// messages match the MSVC backend's mkod::Option / mkod::Result templates.
void mk_rt_panic_unwrap_none(const char* site) {
    nativePanicSite("unwrap() on None", site);
}

void mk_rt_panic_unwrap_err(const char* site) {
    nativePanicSite("unwrap() on Err", site);
}

void mk_rt_panic_unwrap_ok(const char* site) {
    nativePanicSite("unwrap_err() on Ok", site);
}

// MKOD 1.0.5 stage 5: calling a closure whose code pointer is null. The message
// matches the MSVC backend's mkod::Fn::operator().
void mk_rt_panic_null_fn(const char* site) {
    nativePanicSite("call of a null function value", site);
}

// MKOD 1.0.5 stage 5: an extern "C" parameter of function type keeps the plain
// C function-pointer ABI, so only a named function (a closure with no captured
// environment) can be passed to it. The message matches mkod::rawFn.
void mk_rt_panic_extern_closure(const char* site) {
    nativePanicSite(
        "this function value cannot be passed to an extern \"C\" function; pass a named function",
        site);
}

void mk_rt_print_i32(int32_t value) {
    char buffer[32];
    std::size_t length = formatInt(buffer, value);
    buffer[length++] = '\n';
    writeStdout(buffer, length, true);
}

void mk_rt_print_i64(int64_t value) {
    char buffer[32];
    std::size_t length = formatInt(buffer, value);
    buffer[length++] = '\n';
    writeStdout(buffer, length, true);
}

void mk_rt_print_f32(float value) {
    char buffer[128];
    std::size_t length = formatFloat(buffer, sizeof(buffer) - 1, static_cast<double>(value));
    buffer[length++] = '\n';
    writeStdout(buffer, length, true);
}

void mk_rt_print_f64(double value) {
    char buffer[128];
    std::size_t length = formatFloat(buffer, sizeof(buffer) - 1, value);
    buffer[length++] = '\n';
    writeStdout(buffer, length, true);
}

void mk_rt_print_line(const char* text) {
    if (text != nullptr) {
        const std::size_t length = std::strlen(text);
        if (length != 0) writeStdout(text, length, false);
    }
    output().appendChar('\n', true);
}

void mk_rt_write(const char* text) {
    if (text != nullptr) writeStdout(text, std::strlen(text), false);
}

// MKOD 1.0.5: print_line(char) - writes the UTF-8 encoding of one code point
// followed by a newline.
void mk_rt_print_line_char(int32_t ch) {
    char buffer[8];
    std::size_t length = 0;
    const uint32_t cp = static_cast<uint32_t>(ch);
    if (cp < 0x80) {
        buffer[length++] = static_cast<char>(cp);
    } else if (cp < 0x800) {
        buffer[length++] = static_cast<char>(0xC0 | (cp >> 6));
        buffer[length++] = static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        buffer[length++] = static_cast<char>(0xE0 | (cp >> 12));
        buffer[length++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        buffer[length++] = static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        buffer[length++] = static_cast<char>(0xF0 | (cp >> 18));
        buffer[length++] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        buffer[length++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        buffer[length++] = static_cast<char>(0x80 | (cp & 0x3F));
    }
    writeStdout(buffer, length, false);
    output().appendChar('\n', true);
}

// ---------------------------------------------------------------------------
// std.sb - StringBuilder runtime backing
// ---------------------------------------------------------------------------
namespace {
struct StringBuilderImpl {
    std::string data;
};

StringBuilderImpl* asStringBuilder(void* handle) {
    return static_cast<StringBuilderImpl*>(handle);
}
}  // namespace

void* mk_sb_create() { return new StringBuilderImpl(); }

void mk_sb_free(void* handle) { delete asStringBuilder(handle); }

void mk_sb_clear(void* handle) {
    if (StringBuilderImpl* sb = asStringBuilder(handle)) sb->data.clear();
}

void mk_sb_append(void* handle, const char* text, int64_t length) {
    StringBuilderImpl* sb = asStringBuilder(handle);
    if (sb == nullptr || text == nullptr) return;
    if (length < 0) sb->data.append(text);
    else sb->data.append(text, static_cast<std::size_t>(length));
}

void mk_sb_append_char(void* handle, int32_t value) {
    if (StringBuilderImpl* sb = asStringBuilder(handle)) {
        sb->data.push_back(static_cast<char>(value));
    }
}

void mk_sb_append_i64(void* handle, int64_t value) {
    StringBuilderImpl* sb = asStringBuilder(handle);
    if (sb == nullptr) return;
    char buffer[32];
    sb->data.append(buffer, formatInt(buffer, value));
}

void mk_sb_append_f64(void* handle, double value) {
    StringBuilderImpl* sb = asStringBuilder(handle);
    if (sb == nullptr) return;
    char buffer[128];
    sb->data.append(buffer, formatFloat(buffer, sizeof(buffer), value));
}

int64_t mk_sb_len(void* handle) {
    StringBuilderImpl* sb = asStringBuilder(handle);
    return sb == nullptr ? 0 : static_cast<int64_t>(sb->data.size());
}

void mk_sb_to_str(void* handle, void* out) {
    if (out == nullptr) return;
    StringBuilderImpl* sb = asStringBuilder(handle);
    *static_cast<std::string*>(out) = sb == nullptr ? std::string() : sb->data;
}

// ---------------------------------------------------------------------------
// std.strings runtime helpers (formatting and parsing support)
// ---------------------------------------------------------------------------
void mk_strings_format_f64(double value, int32_t digits, void* out) {
    if (out == nullptr) return;
    if (digits < 0) digits = 0;
    if (digits > 15) digits = 15;
    char buffer[512];
    const auto result =
        std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed, digits);
    std::string text;
    if (result.ec == std::errc()) {
        text.assign(buffer, result.ptr);
    } else {
        const int written = std::snprintf(buffer, sizeof(buffer), "%.*f", static_cast<int>(digits),
                                          value);
        if (written > 0) text.assign(buffer, static_cast<std::size_t>(written));
    }
    *static_cast<std::string*>(out) = std::move(text);
}

void mk_strings_format_i64(int64_t value, int32_t base, void* out) {
    if (out == nullptr) return;
    if (base != 2 && base != 8 && base != 10 && base != 16) base = 10;
    const bool negative = value < 0;
    std::uint64_t magnitude = negative ? static_cast<std::uint64_t>(-(value + 1)) + 1
                                       : static_cast<std::uint64_t>(value);
    static const char digits[] = "0123456789abcdef";
    char buffer[80];
    std::size_t count = 0;
    do {
        buffer[count++] = digits[magnitude % static_cast<std::uint64_t>(base)];
        magnitude /= static_cast<std::uint64_t>(base);
    } while (magnitude != 0);
    std::string text;
    text.reserve(count + 1);
    if (negative) text.push_back('-');
    while (count > 0) text.push_back(buffer[--count]);
    *static_cast<std::string*>(out) = std::move(text);
}

// ---------------------------------------------------------------------------
// std.random secure backing (BCryptGenRandom)
// ---------------------------------------------------------------------------
int32_t mk_random_secure(void* data, int64_t length) {
    if (data == nullptr || length <= 0) return 0;
    const NTSTATUS status = BCryptGenRandom(nullptr, static_cast<PUCHAR>(data),
                                             static_cast<ULONG>(length),
                                             BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return status == 0 ? 1 : 0;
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