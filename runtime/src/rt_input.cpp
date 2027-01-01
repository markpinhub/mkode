// rt_input.cpp - MKOD runtime: keyboard and line input (MarkK 1.0.4).
//
// Console/text input for std.io and std.term:
//   - lines are read with ReadConsoleW on a real console (so Cyrillic and any
//     other Unicode text typed in the console arrives as UTF-16 and is stored
//     as UTF-8), and from the raw byte stream when stdin is redirected
//     (a file, a pipe, a here-string, `< file`);
//   - end of input never blocks: every read reports "no more input" once the
//     stream is exhausted, and `mk_io_closed()` reports that state;
//   - the standard output buffer is always flushed before a read, so a prompt
//     written with print/write is visible before the program waits;
//   - the console mode is only changed while reading a password and is always
//     restored (RAII guard).
//
// Return conventions: 1 = success, 0 = end of input or invalid data.
#include <windows.h>

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

extern "C" void mk_rt_stdout_flush();
extern "C" void mk_rt_write(const char* text);

namespace {

std::mutex& inputLock() {
    static std::mutex lock;
    return lock;
}

// State shared by every input function (guarded by inputLock()).
struct InputState {
    bool initialized = false;
    bool console = false;      // stdin is a console (ReadConsoleW works)
    bool eof = false;          // end of input has been reached
    bool bomChecked = false;   // UTF-8 BOM of a redirected stream was handled
    std::wstring widePending;  // console: characters read but not consumed
    std::string bytePending;   // redirected: bytes read but not consumed
};

InputState& state() {
    static InputState value;
    return value;
}

// True when every byte sequence in `text` is valid UTF-8.
bool validUtf8(const std::string& text) {
    const unsigned char* p = reinterpret_cast<const unsigned char*>(text.data());
    const size_t size = text.size();
    size_t i = 0;
    while (i < size) {
        const unsigned char c = p[i];
        size_t extra = 0;
        if (c < 0x80) extra = 0;
        else if ((c & 0xE0) == 0xC0) extra = 1;
        else if ((c & 0xF0) == 0xE0) extra = 2;
        else if ((c & 0xF8) == 0xF0) extra = 3;
        else return false;
        if (i + extra >= size) return false;
        for (size_t k = 1; k <= extra; ++k) {
            if ((p[i + k] & 0xC0) != 0x80) return false;
        }
        i += extra + 1;
    }
    return true;
}

std::string wideToUtf8(const std::wstring& text) {
    if (text.empty()) return std::string();
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return std::string();
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), bytes,
                        nullptr, nullptr);
    return out;
}

// Redirected input may come from a file saved in the ANSI code page (for
// example Windows-1251). Bytes that are valid UTF-8 are kept as they are;
// anything else is converted from CP_ACP.
std::string normalizeRedirected(const std::string& bytes) {
    if (bytes.empty()) return bytes;
    if (validUtf8(bytes)) return bytes;
    const int wide = MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()),
                                         nullptr, 0);
    if (wide <= 0) return bytes;
    std::wstring text(static_cast<size_t>(wide), L'\0');
    MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(), wide);
    return wideToUtf8(text);
}

// Reads one more byte from a redirected stdin. Returns false at end of input.
bool readByteRedirected(char& out) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    if (in == nullptr || in == INVALID_HANDLE_VALUE) return false;
    unsigned char byte = 0;
    DWORD got = 0;
    while (true) {
        const BOOL ok = ReadFile(in, &byte, 1, &got, nullptr);
        if (ok != 0 && got == 1) {
            out = static_cast<char>(byte);
            return true;
        }
        if (ok == 0) {
            if (GetLastError() == ERROR_OPERATION_ABORTED) continue;  // Ctrl+C pressed
            return false;
        }
        return false;  // got == 0: end of input
    }
}

void initialize() {
    InputState& s = state();
    if (s.initialized) return;
    s.initialized = true;
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    s.console = in != nullptr && in != INVALID_HANDLE_VALUE && GetConsoleMode(in, &mode) != 0;
}

// Reads one line from a real console with ReadConsoleW (UTF-16 source).
// Returns false at end of input when nothing was read.
bool readConsoleLine(std::wstring& out) {
    InputState& s = state();
    out.clear();
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    if (in == nullptr || in == INVALID_HANDLE_VALUE) return false;
    // First drain what a previous read_key left behind.
    if (!s.widePending.empty()) {
        const size_t pos = s.widePending.find(L'\n');
        if (pos == std::wstring::npos) {
            out = s.widePending;
            s.widePending.clear();
        } else {
            out = s.widePending.substr(0, pos);
            s.widePending.erase(0, pos + 1);
        }
        if (!out.empty() && out.back() == L'\r') out.pop_back();
        return true;
    }
    wchar_t buffer[512];
    while (true) {
        DWORD got = 0;
        const BOOL ok =
            ReadConsoleW(in, buffer, static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])), &got,
                         nullptr);
        if (ok == 0 || got == 0) {
            if (ok == 0 && GetLastError() == ERROR_OPERATION_ABORTED) continue;
            if (!out.empty()) {
                out.push_back(L'\0');  // partial last line; end of input follows
                return true;
            }
            return false;
        }
        for (DWORD i = 0; i < got; ++i) {
            const wchar_t ch = buffer[i];
            if (ch == L'\n') {
                if (!out.empty() && out.back() == L'\r') out.pop_back();
                return true;
            }
            out.push_back(ch);
        }
    }
}

// Reads one line from a redirected stream (byte oriented).
bool readRedirectedLine(std::string& out) {
    InputState& s = state();
    out.clear();
    bool any = false;
    while (!s.bytePending.empty()) {
        const char ch = s.bytePending.front();
        s.bytePending.erase(0, 1);
        any = true;
        if (ch == '\n') {
            if (!out.empty() && out.back() == '\r') out.pop_back();
            return out != "\x1a";
        }
        out.push_back(ch);
    }
    char ch = 0;
    while (readByteRedirected(ch)) {
        any = true;
        if (ch == '\n') break;
        out.push_back(ch);
    }
    if (!any) return false;
    if (!out.empty() && out.back() == '\r') out.pop_back();
    if (!s.bomChecked) {
        s.bomChecked = true;
        if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF &&
            static_cast<unsigned char>(out[1]) == 0xBB &&
            static_cast<unsigned char>(out[2]) == 0xBF) {
            out.erase(0, 3);
        }
    }
    return out != "\x1a";  // Ctrl+Z at the start of a line ends redirected input
}

// Reads one line (console or redirected) as UTF-8 without the line ending.
bool readLine(std::string& out) {
    InputState& s = state();
    std::lock_guard<std::mutex> guard(inputLock());
    initialize();
    out.clear();
    if (s.eof) return false;
    bool got = false;
    if (s.console) {
        std::wstring wide;
        got = readConsoleLine(wide);
        if (got && !wide.empty() && wide.back() == L'\0') {
            wide.pop_back();
            if (!wide.empty()) out = wideToUtf8(wide);
            s.eof = true;  // partial last line, end of input follows
            return true;
        }
        if (got) out = wideToUtf8(wide);
    } else {
        std::string bytes;
        got = readRedirectedLine(bytes);
        if (got) out = normalizeRedirected(bytes);
    }
    if (!got) {
        s.eof = true;
        return false;
    }
    return true;
}

// Trims spaces and tabs around a line.
const char* trimRange(const char* begin, const char*& end) {
    while (*begin == ' ' || *begin == '\t') ++begin;
    end = begin + std::strlen(begin);
    while (end > begin && (end[-1] == ' ' || end[-1] == '\t')) --end;
    return begin;
}

}  // namespace

extern "C" {

// Flushes buffered standard output so a prompt is visible before reading.
int32_t mk_io_flush() {
    mk_rt_stdout_flush();
    return 1;
}

// Reads one line. Returns 1 when a line was read, 0 at end of input (the
// out string is left empty). The vector/string out-parameter is a std::string*.
int32_t mk_io_read_line(void* outStr) {
    mk_rt_stdout_flush();
    std::string line;
    const bool got = readLine(line);
    if (outStr != nullptr) *static_cast<std::string*>(outStr) = got ? line : std::string();
    return got ? 1 : 0;
}

// True once end of input was reached.
int32_t mk_io_closed() {
    std::lock_guard<std::mutex> guard(inputLock());
    initialize();
    return state().eof ? 1 : 0;
}

// Reads a line and parses it as i32. Returns 1 on success, 0 on end of input
// or when the line is not a valid 32-bit decimal integer.
int32_t mk_io_try_read_i32(void* outValue) {
    std::string line;
    if (!readLine(line)) return 0;
    const char* end = nullptr;
    const char* begin = trimRange(line.c_str(), end);
    if (begin == end) return 0;
    int64_t value = 0;
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc() || result.ptr != end) return 0;
    if (value < INT32_MIN || value > INT32_MAX) return 0;
    if (outValue != nullptr) *static_cast<int32_t*>(outValue) = static_cast<int32_t>(value);
    return 1;
}

// Reads a line and parses it as i64. Returns 1 on success.
int32_t mk_io_try_read_i64(void* outValue) {
    std::string line;
    if (!readLine(line)) return 0;
    const char* end = nullptr;
    const char* begin = trimRange(line.c_str(), end);
    if (begin == end) return 0;
    int64_t value = 0;
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc() || result.ptr != end) return 0;
    if (outValue != nullptr) *static_cast<int64_t*>(outValue) = value;
    return 1;
}

// Reads a line and parses it as f64 (the decimal separator is '.').
int32_t mk_io_try_read_f64(void* outValue) {
    std::string line;
    if (!readLine(line)) return 0;
    const char* end = nullptr;
    const char* begin = trimRange(line.c_str(), end);
    if (begin == end) return 0;
    std::string text(begin, end);
    char* stop = nullptr;
    const double value = std::strtod(text.c_str(), &stop);
    if (stop == nullptr || *stop != '\0') return 0;
    if (outValue != nullptr) *static_cast<double*>(outValue) = value;
    return 1;
}

// Reads a line without echoing the typed characters (password entry). On a
// real console only ENABLE_ECHO_INPUT is cleared and the previous console mode
// is restored by a guard object in every path; with redirected input this is
// the same as reading a line.
int32_t mk_io_read_password(const char* prompt, void* outStr) {
    mk_rt_stdout_flush();
    if (prompt != nullptr && *prompt != '\0') {
        mk_rt_write(prompt);
        mk_rt_stdout_flush();
    }
    struct ModeGuard {
        HANDLE handle = nullptr;
        DWORD mode = 0;
        bool changed = false;
        ~ModeGuard() {
            if (changed && handle != nullptr) SetConsoleMode(handle, mode);
        }
    } guard;
    initialize();
    const bool console = state().console;
    if (console) {
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        if (in != nullptr && in != INVALID_HANDLE_VALUE && GetConsoleMode(in, &guard.mode) != 0) {
            guard.handle = in;
            if (SetConsoleMode(in, guard.mode & ~static_cast<DWORD>(ENABLE_ECHO_INPUT)) != 0) {
                guard.changed = true;
            }
        }
    }
    std::string line;
    const bool got = readLine(line);
    if (console) {
        mk_rt_write("\n");  // the Enter key was not echoed
        mk_rt_stdout_flush();
    }
    if (outStr != nullptr) *static_cast<std::string*>(outStr) = got ? line : std::string();
    return got ? 1 : 0;
}

// Translates a console key event into a std.term key code.
static int32_t keyFromRecord(const KEY_EVENT_RECORD& key) {
    switch (key.wVirtualKeyCode) {
        case VK_UP: return -1;
        case VK_DOWN: return -2;
        case VK_LEFT: return -3;
        case VK_RIGHT: return -4;
        case VK_RETURN: return -5;
        case VK_ESCAPE: return -6;
        case VK_BACK: return -7;
        case VK_TAB: return -8;
        case VK_HOME: return -9;
        case VK_END: return -10;
        case VK_PRIOR: return -11;
        case VK_NEXT: return -12;
        case VK_DELETE: return -13;
        case VK_INSERT: return -14;
        case VK_F1: return -15;
        case VK_F2: return -16;
        case VK_F3: return -17;
        case VK_F4: return -18;
        case VK_F5: return -19;
        case VK_F6: return -20;
        case VK_F7: return -21;
        case VK_F8: return -22;
        case VK_F9: return -23;
        case VK_F10: return -24;
        case VK_F11: return -25;
        case VK_F12: return -26;
        default: break;
    }
    const WCHAR ch = key.uChar.UnicodeChar;
    if (ch != 0) return static_cast<int32_t>(static_cast<uint16_t>(ch));
    return 0;
}

// Waits for one key press without waiting for Enter. Printable characters are
// returned as their Unicode code point; special keys as negative codes (the
// std.term KEY_UP .. KEY_F12 constants); 0 at end of input. With redirected
// input one byte is returned per call, so a test can feed "abc" and read
// 97, 98, 99 and then 0.
int32_t mk_term_read_key() {
    mk_rt_stdout_flush();
    std::lock_guard<std::mutex> guard(inputLock());
    initialize();
    InputState& s = state();
    if (s.console) {
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        if (!s.widePending.empty()) {
            const wchar_t ch = s.widePending.front();
            s.widePending.erase(s.widePending.begin());
            return static_cast<int32_t>(static_cast<uint16_t>(ch));
        }
        if (in == nullptr || in == INVALID_HANDLE_VALUE) return 0;
        while (true) {
            INPUT_RECORD record;
            DWORD got = 0;
            if (ReadConsoleInputW(in, &record, 1, &got) == 0 || got == 0) {
                s.eof = true;
                return 0;
            }
            if (record.EventType != KEY_EVENT) continue;
            if (record.Event.KeyEvent.bKeyDown == 0) continue;
            const int32_t code = keyFromRecord(record.Event.KeyEvent);
            if (code == 0) continue;
            return code;
        }
    }
    if (s.eof) return 0;
    char ch = 0;
    if (!s.bytePending.empty()) {
        ch = s.bytePending.front();
        s.bytePending.erase(0, 1);
        return static_cast<int32_t>(static_cast<unsigned char>(ch));
    }
    if (!readByteRedirected(ch)) {
        s.eof = true;
        return 0;
    }
    return static_cast<int32_t>(static_cast<unsigned char>(ch));
}

// True when a key press is already waiting (never blocks, never consumes).
int32_t mk_term_key_pressed() {
    std::lock_guard<std::mutex> guard(inputLock());
    initialize();
    InputState& s = state();
    if (s.console) {
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        if (in == nullptr || in == INVALID_HANDLE_VALUE) return 0;
        if (!s.widePending.empty()) return 1;
        while (true) {
            INPUT_RECORD record;
            DWORD got = 0;
            if (PeekConsoleInputW(in, &record, 1, &got) == 0 || got == 0) return 0;
            if (record.EventType != KEY_EVENT) {
                // Drop non-key events (focus, mouse, window size) so they do
                // not hide a key press that follows.
                if (ReadConsoleInputW(in, &record, 1, &got) == 0 || got == 0) return 0;
                continue;
            }
            return record.Event.KeyEvent.bKeyDown != 0 ? 1 : 0;
        }
    }
    if (s.eof) return 0;
    if (!s.bytePending.empty()) return 1;
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    if (in == nullptr || in == INVALID_HANDLE_VALUE) return 0;
    const DWORD type = GetFileType(in);
    if (type == FILE_TYPE_PIPE) {
        DWORD available = 0;
        if (PeekNamedPipe(in, nullptr, 0, nullptr, &available, nullptr) == 0) return 0;
        return available > 0 ? 1 : 0;
    }
    if (type == FILE_TYPE_DISK) {
        LARGE_INTEGER position;
        LARGE_INTEGER size;
        position.QuadPart = 0;
        if (GetFileSizeEx(in, &size) == 0) return 0;
        if (SetFilePointerEx(in, position, &position, FILE_CURRENT) == 0) return 0;
        return position.QuadPart < size.QuadPart ? 1 : 0;
    }
    return 0;
}

// Maps a std.term key code to a Windows virtual-key code. Positive values are
// the Unicode code point of a printable key; ASCII letters are matched
// case-insensitively because GetAsyncKeyState only knows the upper-case VK.
// The negative KEY_* constants map to the matching VK_* code. Returns 0 when
// the key cannot be polled.
static int32_t virtualKeyFromCode(int32_t code) {
    switch (code) {
        case -1: return VK_UP;
        case -2: return VK_DOWN;
        case -3: return VK_LEFT;
        case -4: return VK_RIGHT;
        case -5: return VK_RETURN;
        case -6: return VK_ESCAPE;
        case -7: return VK_BACK;
        case -8: return VK_TAB;
        case -9: return VK_HOME;
        case -10: return VK_END;
        case -11: return VK_PRIOR;
        case -12: return VK_NEXT;
        case -13: return VK_DELETE;
        case -14: return VK_INSERT;
        case -15: return VK_F1;
        case -16: return VK_F2;
        case -17: return VK_F3;
        case -18: return VK_F4;
        case -19: return VK_F5;
        case -20: return VK_F6;
        case -21: return VK_F7;
        case -22: return VK_F8;
        case -23: return VK_F9;
        case -24: return VK_F10;
        case -25: return VK_F11;
        case -26: return VK_F12;
        default: break;
    }
    if (code >= 'a' && code <= 'z') return code - 'a' + 'A';
    if (code > 0 && code <= 0xFE) return code;
    return 0;
}

// True while the key is held down. The state is polled with GetAsyncKeyState,
// so nothing is taken from the console input queue and the function works
// without a console. Unknown key codes are reported as "not down".
int32_t mk_term_key_down(int32_t key) {
    const int32_t vk = virtualKeyFromCode(key);
    if (vk <= 0) return 0;
    return (GetAsyncKeyState(vk) & 0x8000) != 0 ? 1 : 0;
}

// Cursor position in screen pixels; -1 when no desktop is available.
int32_t mk_term_mouse_x() {
    POINT point;
    point.x = 0;
    point.y = 0;
    if (GetCursorPos(&point) == 0) return -1;
    return static_cast<int32_t>(point.x);
}

int32_t mk_term_mouse_y() {
    POINT point;
    point.x = 0;
    point.y = 0;
    if (GetCursorPos(&point) == 0) return -1;
    return static_cast<int32_t>(point.y);
}

// 0 = left, 1 = right, 2 = middle button (the MOUSE_* constants of std.term).
// Any other button number is reported as "not down".
int32_t mk_term_mouse_down(int32_t button) {
    int32_t vk = 0;
    if (button == 0) vk = VK_LBUTTON;
    else if (button == 1) vk = VK_RBUTTON;
    else if (button == 2) vk = VK_MBUTTON;
    else return 0;
    return (GetAsyncKeyState(vk) & 0x8000) != 0 ? 1 : 0;
}

}  // extern "C"

