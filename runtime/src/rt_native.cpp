// rt_native.cpp - MKOD runtime helpers for the native x64 backend (MarkK 1.0.1).
//
// The native backend represents `str` as a heap-allocated std::string object
// (pointer sized) and `[T]` as a real std::vector<T> object. That keeps the
// exact ABI of the existing runtime C functions (`out: ptr` -> std::string* /
// std::vector<T>*) and lets the native backend compile the standard library
// modules themselves. Every helper below uses integer/pointer parameters and
// return values only; floating point values travel as raw bit patterns in
// 64-bit registers, which keeps both the native call sites and the C ABI
// completely uniform.
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <memory>
#include <mutex>
#include <shellapi.h>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

extern "C" void mk_rt_init(int argc, char** argv);

namespace {

[[noreturn]] void nativePanic(const char* message) {
    std::fputs("MKOD panic: ", stderr);
    std::fputs(message, stderr);
    std::fputc('\n', stderr);
    std::abort();
}

void checkBounds(int64_t index, size_t size, const char* what) {
    if (index < 0 || static_cast<size_t>(index) >= size) {
        std::string message = std::string(what) + " index out of range";
        nativePanic(message.c_str());
    }
}

const std::string& strRef(const void* handle) {
    static const std::string empty;
    if (handle == nullptr) return empty;
    return *static_cast<const std::string*>(handle);
}

std::string& strMut(void* handle) {
    static std::string fallback;
    if (handle == nullptr) return fallback;
    return *static_cast<std::string*>(handle);
}

std::string formatInt64(int64_t value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return std::string(buffer, result.ptr);
}

std::string formatUint64(uint64_t value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return std::string(buffer, result.ptr);
}

std::string formatF64(double value) {
    char buffer[128];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                                      std::chars_format::fixed, 6);
    if (result.ec == std::errc()) return std::string(buffer, result.ptr);
    const int written = std::snprintf(buffer, sizeof(buffer), "%f", value);
    return written > 0 ? std::string(buffer, static_cast<size_t>(written)) : std::string();
}

// ---------------------------------------------------------------------------
// Array element kinds. Must stay in sync with native.cpp.
// ---------------------------------------------------------------------------
enum ElementKind : int32_t {
    K_U8 = 0, K_I8 = 1, K_U16 = 2, K_I16 = 3, K_U32 = 4, K_I32 = 5,
    K_U64 = 6, K_I64 = 7, K_F32 = 8, K_F64 = 9, K_STR = 10, K_PTR = 11
};

template <class T>
struct Bits {
    static uint64_t to(T value) {
        if constexpr (std::is_floating_point_v<T>) {
            if constexpr (sizeof(T) == 4) {
                uint32_t bits = 0;
                std::memcpy(&bits, &value, 4);
                return static_cast<uint64_t>(bits);
            } else {
                uint64_t bits = 0;
                std::memcpy(&bits, &value, 8);
                return bits;
            }
        } else if constexpr (std::is_signed_v<T>) {
            return static_cast<uint64_t>(static_cast<int64_t>(value));
        } else {
            return static_cast<uint64_t>(value);
        }
    }
    static T from(uint64_t bits) {
        if constexpr (std::is_floating_point_v<T>) {
            T value{};
            if constexpr (sizeof(T) == 4) {
                const uint32_t low = static_cast<uint32_t>(bits);
                std::memcpy(&value, &low, 4);
            } else {
                std::memcpy(&value, &bits, 8);
            }
            return value;
        } else {
            return static_cast<T>(bits);
        }
    }
};

template <class T>
struct Ops {
    using Vec = std::vector<T>;

    static int64_t len(const void* v) {
        const auto* p = static_cast<const Vec*>(v);
        return p == nullptr ? 0 : static_cast<int64_t>(p->size());
    }
    static uint64_t get(const void* v, int64_t index) {
        const auto* p = static_cast<const Vec*>(v);
        if (p == nullptr) nativePanic("array index out of range");
        checkBounds(index, p->size(), "array");
        return Bits<T>::to((*p)[static_cast<size_t>(index)]);
    }
    static void set(void* v, int64_t index, uint64_t bits) {
        auto* p = static_cast<Vec*>(v);
        if (p == nullptr) nativePanic("array index out of range");
        checkBounds(index, p->size(), "array");
        (*p)[static_cast<size_t>(index)] = Bits<T>::from(bits);
    }
    static void push(void* v, uint64_t bits) {
        static_cast<Vec*>(v)->push_back(Bits<T>::from(bits));
    }
    static uint64_t pop(void* v) {
        auto* p = static_cast<Vec*>(v);
        if (p == nullptr || p->empty()) nativePanic("pop() on an empty array");
        const T value = p->back();
        p->pop_back();
        return Bits<T>::to(value);
    }
    static uint64_t first(const void* v) {
        const auto* p = static_cast<const Vec*>(v);
        if (p == nullptr || p->empty()) nativePanic("first() on an empty array");
        return Bits<T>::to(p->front());
    }
    static uint64_t last(const void* v) {
        const auto* p = static_cast<const Vec*>(v);
        if (p == nullptr || p->empty()) nativePanic("last() on an empty array");
        return Bits<T>::to(p->back());
    }
    static void clear(void* v) { static_cast<Vec*>(v)->clear(); }
    static void insert(void* v, int64_t index, uint64_t bits) {
        auto* p = static_cast<Vec*>(v);
        if (p == nullptr || index < 0 || static_cast<size_t>(index) > p->size()) {
            nativePanic("insert() index out of range");
        }
        p->insert(p->begin() + index, Bits<T>::from(bits));
    }
    static uint64_t removeAt(void* v, int64_t index) {
        auto* p = static_cast<Vec*>(v);
        if (p == nullptr) nativePanic("remove_at() index out of range");
        checkBounds(index, p->size(), "remove_at()");
        const T value = (*p)[static_cast<size_t>(index)];
        p->erase(p->begin() + index);
        return Bits<T>::to(value);
    }
    static int32_t contains(const void* v, uint64_t bits) {
        const auto* p = static_cast<const Vec*>(v);
        if (p == nullptr) return 0;
        const T wanted = Bits<T>::from(bits);
        for (const T& item : *p) {
            if (item == wanted) return 1;
        }
        return 0;
    }
    static int32_t indexOf(const void* v, uint64_t bits) {
        const auto* p = static_cast<const Vec*>(v);
        if (p == nullptr) return -1;
        const T wanted = Bits<T>::from(bits);
        for (size_t i = 0; i < p->size(); ++i) {
            if ((*p)[i] == wanted) return static_cast<int32_t>(i);
        }
        return -1;
    }
    static void reverse(void* v) {
        auto* p = static_cast<Vec*>(v);
        std::reverse(p->begin(), p->end());
    }
    static void sort(void* v) {
        auto* p = static_cast<Vec*>(v);
        std::sort(p->begin(), p->end());
    }
    static void* slice(const void* v, int64_t from, int64_t to) {
        const auto* p = static_cast<const Vec*>(v);
        if (p == nullptr) return new Vec();
        int64_t begin = from < 0 ? 0 : from;
        int64_t end = to > static_cast<int64_t>(p->size()) ? static_cast<int64_t>(p->size()) : to;
        if (end < begin) end = begin;
        return new Vec(p->begin() + begin, p->begin() + end);
    }
    static void resize(void* v, int64_t count, uint64_t bits) {
        auto* p = static_cast<Vec*>(v);
        if (count < 0) nativePanic("resize() with a negative length");
        p->resize(static_cast<size_t>(count), Bits<T>::from(bits));
    }
    static void* clone(const void* v) {
        const auto* p = static_cast<const Vec*>(v);
        return p == nullptr ? new Vec() : new Vec(*p);
    }
    static void* data(void* v) {
        auto* p = static_cast<Vec*>(v);
        return (p == nullptr || p->empty()) ? nullptr : static_cast<void*>(p->data());
    }
    static void* elemAddr(void* v, int64_t index) {
        auto* p = static_cast<Vec*>(v);
        if (p == nullptr) nativePanic("array index out of range");
        checkBounds(index, p->size(), "array");
        return static_cast<void*>(&(*p)[static_cast<size_t>(index)]);
    }
};  // Ops

struct StrVecOps {
    using Vec = std::vector<std::string>;
    static int64_t len(const void* v) {
        const auto* p = static_cast<const Vec*>(v);
        return p == nullptr ? 0 : static_cast<int64_t>(p->size());
    }
    static const std::string& at(const void* v, int64_t index) {
        const auto* p = static_cast<const Vec*>(v);
        if (p == nullptr) nativePanic("array index out of range");
        checkBounds(index, p->size(), "array");
        return (*p)[static_cast<size_t>(index)];
    }
};

}  // namespace

extern "C" {

int32_t mk_nat_init() {
    int argc = 0;
    wchar_t** wideArgs = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> args;
    if (wideArgs != nullptr) {
        args.reserve(static_cast<size_t>(argc));
        for (int i = 0; i < argc; ++i) {
            const wchar_t* wide = wideArgs[i];
            const int length = static_cast<int>(wcslen(wide));
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, length, nullptr, 0, nullptr,
                                                  nullptr);
            std::string text(bytes > 0 ? static_cast<size_t>(bytes) : 0, '\0');
            if (bytes > 0) {
                WideCharToMultiByte(CP_UTF8, 0, wide, length, text.data(), bytes, nullptr, nullptr);
            }
            args.push_back(std::move(text));
        }
        LocalFree(wideArgs);
    }
    std::vector<char*> pointers;
    pointers.reserve(args.size());
    for (std::string& arg : args) pointers.push_back(arg.data());
    mk_rt_init(static_cast<int>(args.size()), pointers.empty() ? nullptr : pointers.data());
    return 1;
}

void* mk_nat_alloc(int64_t size) {
    if (size <= 0) size = 1;
    void* memory = std::calloc(1, static_cast<size_t>(size));
    if (memory == nullptr) nativePanic("out of memory");
    return memory;
}

void mk_nat_free(void* pointer) { std::free(pointer); }

void mk_nat_memcpy(void* target, const void* source, int64_t size) {
    if (target != nullptr && source != nullptr && size > 0) {
        std::memcpy(target, source, static_cast<size_t>(size));
    }
}

void* mk_nat_memdup(const void* source, int64_t size) {
    void* memory = mk_nat_alloc(size);
    if (source != nullptr && size > 0) std::memcpy(memory, source, static_cast<size_t>(size));
    return memory;
}

// ---------------------------------------------------------------------------
// str helpers (std::string*)
// ---------------------------------------------------------------------------
void* mk_nat_str_lit(const char* text) {
    static std::mutex lock;
    static std::unordered_map<const char*, std::string*> cache;
    std::lock_guard<std::mutex> guard(lock);
    auto found = cache.find(text);
    if (found != cache.end()) return found->second;
    std::string* value = new std::string(text == nullptr ? "" : text);
    cache[text] = value;
    return value;
}

void* mk_nat_str_new() { return new std::string(); }

void* mk_nat_str_clone(const void* value) { return new std::string(strRef(value)); }

const char* mk_nat_cstr(const void* value) { return strRef(value).c_str(); }

void mk_nat_str_assign(void* target, const void* source) {
    if (target == nullptr) return;
    strMut(target) = strRef(source);
}

int32_t mk_nat_str_cmp(const void* a, const void* b) {
    const int result = strRef(a).compare(strRef(b));
    return result < 0 ? -1 : (result > 0 ? 1 : 0);
}

int32_t mk_nat_str_len(const void* value) { return static_cast<int32_t>(strRef(value).size()); }

void* mk_nat_str_concat(const void* a, const void* b) {
    std::string* out = new std::string(strRef(a));
    out->append(strRef(b));
    return out;
}

void* mk_nat_str_sub(const void* value, int32_t from, int32_t count) {
    const std::string& s = strRef(value);
    if (from < 0) from = 0;
    if (from > static_cast<int32_t>(s.size())) from = static_cast<int32_t>(s.size());
    if (count < 0) count = 0;
    return new std::string(s.substr(static_cast<size_t>(from), static_cast<size_t>(count)));
}

int32_t mk_nat_str_find(const void* value, const void* needle) {
    const size_t pos = strRef(value).find(strRef(needle));
    return pos == std::string::npos ? -1 : static_cast<int32_t>(pos);
}

int32_t mk_nat_str_find_from(const void* value, const void* needle, int32_t from) {
    const std::string& s = strRef(value);
    if (from < 0) from = 0;
    if (from > static_cast<int32_t>(s.size())) return -1;
    const size_t pos = s.find(strRef(needle), static_cast<size_t>(from));
    return pos == std::string::npos ? -1 : static_cast<int32_t>(pos);
}

int32_t mk_nat_str_contains(const void* value, const void* needle) {
    return strRef(value).find(strRef(needle)) != std::string::npos ? 1 : 0;
}

int32_t mk_nat_str_starts(const void* value, const void* prefix) {
    const std::string& s = strRef(value);
    const std::string& p = strRef(prefix);
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0 ? 1 : 0;
}

int32_t mk_nat_str_ends(const void* value, const void* suffix) {
    const std::string& s = strRef(value);
    const std::string& p = strRef(suffix);
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0 ? 1 : 0;
}

void* mk_nat_str_replace(const void* value, const void* from, const void* to) {
    const std::string& s = strRef(value);
    const std::string& a = strRef(from);
    const std::string& b = strRef(to);
    if (a.empty()) return new std::string(s);
    std::string out;
    size_t pos = 0;
    while (true) {
        const size_t hit = s.find(a, pos);
        if (hit == std::string::npos) {
            out.append(s, pos, std::string::npos);
            break;
        }
        out.append(s, pos, hit - pos);
        out.append(b);
        pos = hit + a.size();
    }
    return new std::string(std::move(out));
}

void* mk_nat_str_trim(const void* value) {
    const std::string& s = strRef(value);
    size_t begin = 0;
    size_t end = s.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(s[begin])) != 0) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1])) != 0) --end;
    return new std::string(s.substr(begin, end - begin));
}

void* mk_nat_str_upper(const void* value) {
    std::string out = strRef(value);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return new std::string(std::move(out));
}

void* mk_nat_str_lower(const void* value) {
    std::string out = strRef(value);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return new std::string(std::move(out));
}

void* mk_nat_str_repeat(const void* value, int32_t count) {
    std::string out;
    const std::string& s = strRef(value);
    for (int32_t i = 0; i < count; ++i) out += s;
    return new std::string(std::move(out));
}

int32_t mk_nat_str_char_at(const void* value, int32_t index) {
    const std::string& s = strRef(value);
    checkBounds(index, s.size(), "string");
    return static_cast<int32_t>(static_cast<int8_t>(s[static_cast<size_t>(index)]));
}

void mk_nat_str_set_char(void* value, int32_t index, int32_t ch) {
    std::string& s = strMut(value);
    checkBounds(index, s.size(), "string");
    s[static_cast<size_t>(index)] = static_cast<char>(ch & 0xFF);
}

void* mk_nat_str_char_addr(void* value, int32_t index) {
    std::string& s = strMut(value);
    checkBounds(index, s.size(), "string");
    return static_cast<void*>(&s[static_cast<size_t>(index)]);
}

void* mk_nat_str_split(const void* value, const void* separator) {
    auto* out = new std::vector<std::string>();
    const std::string& s = strRef(value);
    const std::string& sep = strRef(separator);
    if (sep.empty()) {
        out->push_back(s);
        return out;
    }
    size_t pos = 0;
    while (true) {
        const size_t hit = s.find(sep, pos);
        if (hit == std::string::npos) {
            out->push_back(s.substr(pos));
            break;
        }
        out->push_back(s.substr(pos, hit - pos));
        pos = hit + sep.size();
    }
    return out;
}

void* mk_nat_str_lines(const void* value) {
    auto* out = new std::vector<std::string>();
    const std::string& s = strRef(value);
    size_t pos = 0;
    while (pos <= s.size()) {
        const size_t hit = s.find('\n', pos);
        std::string line = hit == std::string::npos ? s.substr(pos) : s.substr(pos, hit - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out->push_back(std::move(line));
        if (hit == std::string::npos) break;
        pos = hit + 1;
    }
    while (!out->empty() && out->back().empty()) out->pop_back();
    return out;
}

int32_t mk_nat_str_is_int(const void* value) {
    std::string text = strRef(value);
    size_t begin = 0;
    while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin])) != 0) ++begin;
    size_t end = text.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) --end;
    text = text.substr(begin, end - begin);
    if (text.empty()) return 0;
    size_t start = (text[0] == '+' || text[0] == '-') ? 1 : 0;
    if (start >= text.size()) return 0;
    for (size_t i = start; i < text.size(); ++i) {
        if (std::isdigit(static_cast<unsigned char>(text[i])) == 0) return 0;
    }
    return 1;
}

int32_t mk_nat_str_is_float(const void* value) {
    const std::string text = strRef(value);
    if (text.empty()) return 0;
    char* end = nullptr;
    std::strtod(text.c_str(), &end);
    return end != nullptr && *end == '\0' && end != text.c_str() ? 1 : 0;
}

int32_t mk_nat_str_to_i32(const void* value) {
    const std::string text = strRef(value);
    if (text.empty()) return 0;
    char* end = nullptr;
    const long long result = std::strtoll(text.c_str(), &end, 10);
    return end == text.c_str() ? 0 : static_cast<int32_t>(result);
}

int64_t mk_nat_str_to_i64(const void* value) {
    const std::string text = strRef(value);
    if (text.empty()) return 0;
    char* end = nullptr;
    const long long result = std::strtoll(text.c_str(), &end, 10);
    return end == text.c_str() ? 0 : static_cast<int64_t>(result);
}

uint64_t mk_nat_str_to_f64_bits(const void* value) {
    const std::string text = strRef(value);
    double result = 0.0;
    if (!text.empty()) {
        char* end = nullptr;
        const double parsed = std::strtod(text.c_str(), &end);
        if (end != text.c_str()) result = parsed;
    }
    uint64_t bits = 0;
    std::memcpy(&bits, &result, 8);
    return bits;
}

uint64_t mk_nat_str_to_f32_bits(const void* value) {
    uint64_t bits64 = mk_nat_str_to_f64_bits(value);
    double value64 = 0.0;
    std::memcpy(&value64, &bits64, 8);
    const float narrowed = static_cast<float>(value64);
    uint32_t bits32 = 0;
    std::memcpy(&bits32, &narrowed, 4);
    return static_cast<uint64_t>(bits32);
}

void* mk_nat_str_from_i64(int64_t value) { return new std::string(formatInt64(value)); }
void* mk_nat_str_from_u64(uint64_t value) { return new std::string(formatUint64(value)); }

void* mk_nat_str_from_f64_bits(uint64_t bits) {
    double value = 0.0;
    std::memcpy(&value, &bits, 8);
    return new std::string(formatF64(value));
}

void* mk_nat_str_from_f32_bits(uint64_t bits) {
    const uint32_t low = static_cast<uint32_t>(bits);
    float value = 0.0f;
    std::memcpy(&value, &low, 4);
    return new std::string(formatF64(static_cast<double>(value)));
}

void* mk_nat_str_from_bool(int32_t value) {
    return new std::string(value != 0 ? "true" : "false");
}

void* mk_nat_str_from_char(int32_t value) {
    return new std::string(1, static_cast<char>(value & 0xFF));
}

#define MK_DISPATCH(kind, expr)                                                                            \
    switch (kind) {                                                                                        \
        case K_U8: { using Elem = uint8_t; return expr; }                                                   \
        case K_I8: { using Elem = int8_t; return expr; }                                                    \
        case K_U16: { using Elem = uint16_t; return expr; }                                                 \
        case K_I16: { using Elem = int16_t; return expr; }                                                  \
        case K_U32: { using Elem = uint32_t; return expr; }                                                 \
        case K_I32: { using Elem = int32_t; return expr; }                                                  \
        case K_U64: { using Elem = uint64_t; return expr; }                                                 \
        case K_I64: { using Elem = int64_t; return expr; }                                                  \
        case K_F32: { using Elem = float; return expr; }                                                    \
        case K_F64: { using Elem = double; return expr; }                                                   \
        case K_PTR: { using Elem = uint64_t; return expr; }                                                 \
        default: { using Elem = uint8_t; return expr; }                                                     \
    }

void* mk_nat_arr_new(int32_t kind) {
    MK_DISPATCH(kind, new Ops<Elem>::Vec());
}

void* mk_nat_arr_clone(const void* v, int32_t kind) {
    if (kind == K_STR) {
        const auto* p = static_cast<const std::vector<std::string>*>(v);
        return p == nullptr ? static_cast<void*>(new std::vector<std::string>())
                            : static_cast<void*>(new std::vector<std::string>(*p));
    }
    MK_DISPATCH(kind, Ops<Elem>::clone(v));
}

int32_t mk_nat_arr_len(const void* v, int32_t kind) {
    if (kind == K_STR) return static_cast<int32_t>(StrVecOps::len(v));
    MK_DISPATCH(kind, static_cast<int32_t>(Ops<Elem>::len(v)));
}

uint64_t mk_nat_arr_get(const void* v, int32_t kind, int32_t index) {
    if (kind == K_STR) return reinterpret_cast<uint64_t>(&StrVecOps::at(v, index));
    MK_DISPATCH(kind, Ops<Elem>::get(v, index));
}

void mk_nat_arr_set(void* v, int32_t kind, int32_t index, uint64_t value) {
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p == nullptr) nativePanic("array index out of range");
        checkBounds(index, p->size(), "array");
        (*p)[static_cast<size_t>(index)] = strRef(reinterpret_cast<const void*>(value));
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::set(v, index, value));
}

void mk_nat_arr_push(void* v, int32_t kind, uint64_t value) {
    if (kind == K_STR) {
        static_cast<std::vector<std::string>*>(v)->push_back(
            strRef(reinterpret_cast<const void*>(value)));
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::push(v, value));
}

uint64_t mk_nat_arr_pop(void* v, int32_t kind) {
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p == nullptr || p->empty()) nativePanic("pop() on an empty array");
        std::string* out = new std::string(std::move(p->back()));
        p->pop_back();
        return reinterpret_cast<uint64_t>(out);
    }
    MK_DISPATCH(kind, Ops<Elem>::pop(v));
}

uint64_t mk_nat_arr_first(const void* v, int32_t kind) {
    if (kind == K_STR) {
        return reinterpret_cast<uint64_t>(new std::string(StrVecOps::at(v, 0)));
    }
    MK_DISPATCH(kind, Ops<Elem>::first(v));
}

uint64_t mk_nat_arr_last(const void* v, int32_t kind) {
    if (kind == K_STR) {
        const auto* p = static_cast<const std::vector<std::string>*>(v);
        if (p == nullptr || p->empty()) nativePanic("last() on an empty array");
        return reinterpret_cast<uint64_t>(new std::string(p->back()));
    }
    MK_DISPATCH(kind, Ops<Elem>::last(v));
}

void mk_nat_arr_clear(void* v, int32_t kind) {
    if (kind == K_STR) {
        static_cast<std::vector<std::string>*>(v)->clear();
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::clear(v));
}

void mk_nat_arr_insert(void* v, int32_t kind, int32_t index, uint64_t value) {
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p == nullptr || index < 0 || static_cast<size_t>(index) > p->size()) {
            nativePanic("insert() index out of range");
        }
        p->insert(p->begin() + index, strRef(reinterpret_cast<const void*>(value)));
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::insert(v, index, value));
}

uint64_t mk_nat_arr_remove_at(void* v, int32_t kind, int32_t index) {
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p == nullptr) nativePanic("remove_at() index out of range");
        checkBounds(index, p->size(), "remove_at()");
        std::string* out = new std::string((*p)[static_cast<size_t>(index)]);
        p->erase(p->begin() + index);
        return reinterpret_cast<uint64_t>(out);
    }
    MK_DISPATCH(kind, Ops<Elem>::removeAt(v, index));
}

int32_t mk_nat_arr_contains(const void* v, int32_t kind, uint64_t value) {
    if (kind == K_STR) {
        const auto* p = static_cast<const std::vector<std::string>*>(v);
        if (p == nullptr) return 0;
        const std::string& wanted = strRef(reinterpret_cast<const void*>(value));
        for (const std::string& item : *p) {
            if (item == wanted) return 1;
        }
        return 0;
    }
    MK_DISPATCH(kind, Ops<Elem>::contains(v, value));
}

int32_t mk_nat_arr_index_of(const void* v, int32_t kind, uint64_t value) {
    if (kind == K_STR) {
        const auto* p = static_cast<const std::vector<std::string>*>(v);
        if (p == nullptr) return -1;
        const std::string& wanted = strRef(reinterpret_cast<const void*>(value));
        for (size_t i = 0; i < p->size(); ++i) {
            if ((*p)[i] == wanted) return static_cast<int32_t>(i);
        }
        return -1;
    }
    MK_DISPATCH(kind, Ops<Elem>::indexOf(v, value));
}

void mk_nat_arr_reverse(void* v, int32_t kind) {
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p != nullptr) std::reverse(p->begin(), p->end());
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::reverse(v));
}

void mk_nat_arr_sort(void* v, int32_t kind) {
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p != nullptr) std::sort(p->begin(), p->end());
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::sort(v));
}

void* mk_nat_arr_slice(const void* v, int32_t kind, int32_t from, int32_t to) {
    if (kind == K_STR) {
        const auto* p = static_cast<const std::vector<std::string>*>(v);
        auto* out = new std::vector<std::string>();
        if (p == nullptr) return out;
        int64_t begin = from < 0 ? 0 : from;
        int64_t end = to > static_cast<int64_t>(p->size()) ? static_cast<int64_t>(p->size()) : to;
        if (end < begin) end = begin;
        out->assign(p->begin() + begin, p->begin() + end);
        return out;
    }
    MK_DISPATCH(kind, Ops<Elem>::slice(v, from, to));
}

void mk_nat_arr_resize(void* v, int32_t kind, int32_t count, uint64_t value) {
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p == nullptr) nativePanic("resize() on a null array");
        if (count < 0) nativePanic("resize() with a negative length");
        p->resize(static_cast<size_t>(count), strRef(reinterpret_cast<const void*>(value)));
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::resize(v, count, value));
}

void* mk_nat_arr_data(void* v, int32_t kind) {
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        return (p == nullptr || p->empty()) ? nullptr : static_cast<void*>(p->data());
    }
    MK_DISPATCH(kind, Ops<Elem>::data(v));
}

void* mk_nat_arr_elem_addr(void* v, int32_t kind, int32_t index) {
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p == nullptr) nativePanic("array index out of range");
        checkBounds(index, p->size(), "array");
        return static_cast<void*>(&(*p)[static_cast<size_t>(index)]);
    }
    MK_DISPATCH(kind, Ops<Elem>::elemAddr(v, index));
}

void* mk_nat_arr_join(const void* v, const void* separator) {
    const auto* p = static_cast<const std::vector<std::string>*>(v);
    auto* out = new std::string();
    if (p != nullptr) {
        const std::string& sep = strRef(separator);
        for (size_t i = 0; i < p->size(); ++i) {
            if (i != 0) out->append(sep);
            out->append((*p)[i]);
        }
    }
    return out;
}

}  // extern "C"








