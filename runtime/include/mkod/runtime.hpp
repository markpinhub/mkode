// runtime.hpp - MKOD runtime support (MarkK 1.0)
//
// This header is force-included into every C++ translation unit produced by
// the MarkK backend. It provides the small set of services that MKOD programs
// rely on but that are not expressible in the language itself (panics, bounds
// checks, integer/float formatting, the string type, ...).
#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <iostream>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef _MSC_VER
// The P2 dialog helpers live in the runtime library; any program that pulls
// the runtime object files needs the common dialog import library. Adding it
// here keeps MSVC builds of every std module self-contained.
#pragma comment(lib, "comdlg32.lib")
#endif

namespace mkod {

// The MKOD `string` type is std::string.
using string = std::string;

// ---------------------------------------------------------------------------
// Built-in primitive aliases: MKOD spelling -> C++ spelling
//
// The MarkK backend emits these names verbatim, so generated code reads almost
// like the original MKOD source.
// ---------------------------------------------------------------------------
using i8 = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using isize = std::int64_t;
using usize = std::uint64_t;
using f32 = float;
using f64 = double;
using str = string;
using byte = std::uint8_t;

// The MKOD `[T]` (dynamic array) type is std::vector<T>.
template <class T>
using Array = std::vector<T>;

// The MKOD `a..b` value is an inclusive range.
template <class T>
struct Range {
    T lo{};
    T hi{};
};

// MKOD 1.0.6: `move(x)` - the value leaves the binding. The result is the value
// itself and the source is reset to a default value, so its destructor and its
// release see an empty object. A moved-out binding must not be used again
// (`--strict` reports that as MK3066).
template <class T>
T take(T& value) {
    T out = static_cast<T&&>(value);
    value = T{};
    return out;
}

// ---------------------------------------------------------------------------
// Fail-fast helpers
// ---------------------------------------------------------------------------
// Prints `MKOD panic: <message>` on stderr and aborts. This is the original
// single-line format; it stays unchanged for panics that have no source
// location.
[[noreturn]] inline void panic(const string& message) {
    std::fputs("MKOD panic: ", stderr);
    std::fputs(message.c_str(), stderr);
    std::fputc('\n', stderr);
    std::abort();
}

// Panic with an MKOD source location (MarkK 1.0.2): the first line is the same
// `MKOD panic: <message>` line, the second one is
// `  at <file.mkod>:<line>:<col> in fn <name>`.
[[noreturn]] inline void panic_site(const char* file, int line, int column, const char* fn,
                                    const string& message) {
    std::fputs("MKOD panic: ", stderr);
    std::fputs(message.c_str(), stderr);
    std::fputc('\n', stderr);
    if (file != nullptr && *file != '\0') {
        std::fprintf(stderr, "  at %s:%d:%d in fn %s\n", file, line, column,
                     (fn != nullptr && *fn != '\0') ? fn : "<entry>");
    }
    std::fflush(stderr);
    std::abort();
}

// Legacy entry point kept for source compatibility: no column / function.
[[noreturn]] inline void panic_at(const char* file, int line, const string& message) {
    panic_site(file, line, 0, nullptr, message);
}

// Chooses between the plain and the located panic. `file == nullptr` means the
// caller did not pass a source location (old generated code / unit tests).
[[noreturn]] inline void failWith(const char* file, int line, int column, const char* fn,
                                  const string& message) {
    if (file == nullptr || *file == '\0') panic(message);
    panic_site(file, line, column, fn, message);
}

// ---------------------------------------------------------------------------
// Bounds checks emitted by the backend for `a[i]`
// ---------------------------------------------------------------------------
inline std::size_t checkIndex(long long index, std::size_t size, const char* what,
                              const char* file = nullptr, int line = 0, int column = 0,
                              const char* fn = nullptr) {
    if (index < 0 || static_cast<std::size_t>(index) >= size)
        failWith(file, line, column, fn, string(what) + " index out of range");
    return static_cast<std::size_t>(index);
}

// ---------------------------------------------------------------------------
// Output helpers
// ---------------------------------------------------------------------------
template <class... Args>
inline void print(Args&&... args) {
    (std::cout << ... << std::forward<Args>(args));
}

template <class... Args>
inline void println(Args&&... args) {
    (std::cout << ... << std::forward<Args>(args));
    std::cout << '\n';
}

inline void eprint(const string& s) { std::cerr << s; }

// ---------------------------------------------------------------------------
// Value formatting used by string interpolation ("{expr}")
//
// Integer and floating point conversion uses std::to_chars (locale
// independent, no allocation, no printf). Floating point keeps the historical
// std::to_string formatting: fixed notation with six fractional digits.
// ---------------------------------------------------------------------------
template <class T>
inline string toString(const T& value) {
    if constexpr (std::is_same_v<std::decay_t<T>, bool>) {
        return value ? "true" : "false";
    } else if constexpr (std::is_same_v<std::decay_t<T>, char>) {
        return string(1, value);
    } else if constexpr (std::is_integral_v<std::decay_t<T>>) {
        char buffer[32];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
        return string(buffer, result.ptr);
    } else if constexpr (std::is_floating_point_v<std::decay_t<T>>) {
        char buffer[128];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
                                          std::chars_format::fixed, 6);
        if (result.ec == std::errc()) return string(buffer, result.ptr);
        return std::to_string(value);
    } else {
        return std::to_string(value);
    }
}
inline string toString(const string& value) { return value; }
inline string toString(const char* value) { return string(value); }

// ---------------------------------------------------------------------------
// Arithmetic helpers.  The backend routes integer `/` and `%` through these so
// that dividing by zero is a deterministic panic rather than undefined
// behaviour.  The result type matches the C++ operator so no narrowing
// conversions (and therefore no warnings) are introduced.
// ---------------------------------------------------------------------------
// `file` is the MKOD source location of the expression (MarkK 1.0.2); the
// default values keep the old 2-argument calls compiling and behaving as 1.0.
template <class A, class B>
inline auto checkedDiv(A a, B b, const char* file = nullptr, int line = 0, int column = 0,
                       const char* fn = nullptr) -> decltype(a / b) {
    if (b == 0) failWith(file, line, column, fn, "integer division by zero");
    return static_cast<decltype(a / b)>(a / b);
}

template <class A, class B>
inline auto checkedMod(A a, B b, const char* file = nullptr, int line = 0, int column = 0,
                       const char* fn = nullptr) -> decltype(a % b) {
    if (b == 0) failWith(file, line, column, fn, "integer modulo by zero");
    return static_cast<decltype(a % b)>(a % b);
}

// MKOD 1.0.5: checked `n as Enum` conversion. The generated code passes the
// variant values of the enum; a value outside the list panics with the same
// message the native backend prints (mk_rt_panic_enum).
template <class E>
inline E castToEnum(long long value, const char* enumName,
                    std::initializer_list<long long> valid, const char* file = nullptr,
                    int line = 0, int column = 0, const char* fn = nullptr) {
    for (long long candidate : valid) {
        if (value == candidate) return static_cast<E>(value);
    }
    failWith(file, line, column, fn,
             string("invalid value ") + std::to_string(value) + " for enum '" +
                 (enumName != nullptr ? enumName : "?") + "'");
}

// ---------------------------------------------------------------------------
// `as` conversions
//
// MKOD casts are more permissive than C++ `static_cast`: opaque handles move
// between `ptr` (= void*) and integers, and the C spelling of `ptr u8` is
// `const char*`, whose constness must be dropped before it can become a
// `void*`. `mkod::castTo` hides those details.
// ---------------------------------------------------------------------------
template <class T, class U>
inline T castTo(U&& value) {
    using V = std::decay_t<U>;
    if constexpr (std::is_pointer_v<T>) {
        if constexpr (std::is_pointer_v<V>) {
            return reinterpret_cast<T>(const_cast<void*>(static_cast<const void*>(value)));
        } else if constexpr (std::is_same_v<V, string>) {
            return reinterpret_cast<T>(const_cast<char*>(value.c_str()));
        } else if constexpr (std::is_arithmetic_v<V>) {
            return reinterpret_cast<T>(static_cast<std::uintptr_t>(value));
        } else {
            static_assert(sizeof(V) == 0, "unsupported pointer cast in MKOD");
        }
    } else if constexpr (std::is_pointer_v<V>) {
        return static_cast<T>(reinterpret_cast<std::uintptr_t>(
            const_cast<void*>(static_cast<const void*>(value))));
    } else {
        return static_cast<T>(value);
    }
}

// Converts any pointer-ish value (including `str` and `ptr u8`) to `void*`.
template <class T>
inline void* asVoidPtr(T&& value) {
    using V = std::decay_t<T>;
    if constexpr (std::is_same_v<V, string>) {
        return const_cast<void*>(static_cast<const void*>(value.c_str()));
    } else if constexpr (std::is_pointer_v<V>) {
        return const_cast<void*>(static_cast<const void*>(value));
    } else {
        static_assert(sizeof(V) == 0, "cannot convert this value to 'ptr' in MKOD");
    }
}

// `[u8]` -> `ptr u8`: the C spelling of an 8-bit pointer is `const char*`, so
// the raw bytes need a reinterpret_cast.
template <class C>
inline const char* bytesOf(const C& container) {
    return reinterpret_cast<const char*>(container.data());
}

// ---------------------------------------------------------------------------
// MKOD 1.0.5 stage 2: interface values. A value of interface type is a
// {data pointer, implementation tag} pair; the tag selects the implementing
// struct in the generated dispatcher for each interface method.
// ---------------------------------------------------------------------------
struct IfaceValue {
    void* data = nullptr;
    long long tag = 0;
};

template <class T>
inline IfaceValue ifaceBox(const T& value, long long tag) {
    T* copy = new T(value);
    return IfaceValue{static_cast<void*>(copy), tag};
}

// ---------------------------------------------------------------------------
// MKOD 1.0.5 stage 5: closures. A function value is a fat pointer: the address
// of the code plus the environment block the closure captured. A named
// function (which captures nothing) is stored as its plain pointer in the
// environment slot and called through a trampoline, so
// `let f: fn(i32) -> i32 = add` and `let g = fn(x: i32) -> i32: x + n` share
// one representation. The native backend keeps the same shape: a 16-byte heap
// block whose first word is the code address and whose second word is the
// environment pointer (0 when the closure captures nothing).
// ---------------------------------------------------------------------------
template <class R, class... A>
struct Fn {
    R (*code)(void*, A...) = nullptr;
    void* env = nullptr;

    Fn() = default;
    Fn(std::nullptr_t) {}
    // A named function becomes a closure with an empty environment.
    Fn(R (*fn)(A...))
        : code(fn != nullptr ? &Fn::callPlain : nullptr),
          env(reinterpret_cast<void*>(fn)) {}
    static Fn of(R (*code)(void*, A...), void* env) {
        Fn f;
        f.code = code;
        f.env = env;
        return f;
    }
    static R callPlain(void* raw, A... args) {
        return reinterpret_cast<R (*)(A...)>(raw)(std::forward<A>(args)...);
    }
    R operator()(A... args) const {
        if (code == nullptr) panic("call of a null function value");
        return code(env, std::forward<A>(args)...);
    }
    explicit operator bool() const { return code != nullptr; }
    friend bool operator==(const Fn& f, std::nullptr_t) { return f.code == nullptr; }
    friend bool operator!=(const Fn& f, std::nullptr_t) { return f.code != nullptr; }
};

// MKOD 1.0.5 stage 5: the MSVC backend checks a closure before calling it, so
// calling an uninitialised `fn` value reports the same located panic as the
// native backend.
template <class R, class... A>
inline void checkFn(const Fn<R, A...>& f, const char* file = nullptr, int line = 0,
                    int column = 0, const char* fn = nullptr) {
    if (f.code == nullptr) failWith(file, line, column, fn, "call of a null function value");
}

// MKOD 1.0.5 stage 5: an extern "C" parameter of function type keeps the plain C
// function-pointer ABI (mk_thread_spawn takes a bare code address), so a MKOD
// function value has to be unwrapped before such a call. Only a named function
// - a closure with no environment - has a C equivalent; a closure that captured
// values panics with the same message the native backend reports.
template <class R, class... A>
inline R (*rawFn(const Fn<R, A...>& f, const char* file = nullptr, int line = 0,
                 int column = 0, const char* fn = nullptr))(A...) {
    if (f.code == nullptr) return nullptr;
    if (f.code != &Fn<R, A...>::callPlain) {
        failWith(file, line, column, fn,
                 "this function value cannot be passed to an extern \"C\" function; "
                 "pass a named function");
    }
    return reinterpret_cast<R (*)(A...)>(f.env);
}

// ---------------------------------------------------------------------------
// MKOD 1.0.5 stage 4: `Option<T>` and `Result<T, E>`. The C++ backend lowers
// `Some(x)`, `None`, `Ok(x)` and `Err(e)` onto these templates and the methods
// is_some / is_none / unwrap / unwrap_or / is_ok / is_err / unwrap_err onto
// their members. The native backend keeps the same shape: a flag word followed
// by the payload slots of a heap block.
// ---------------------------------------------------------------------------
template <class T>
struct Option {
    bool has = false;
    T value{};
    static Option<T> some(const T& v) {
        Option<T> o;
        o.has = true;
        o.value = v;
        return o;
    }
    static Option<T> none() { return Option<T>{}; }
    bool is_some() const { return has; }
    bool is_none() const { return !has; }
    T unwrap() const {
        if (!has) panic("unwrap() on None");
        return value;
    }
    T unwrap_or(const T& fallback) const { return has ? value : fallback; }
};

template <class T, class E>
struct Result {
    bool ok = false;
    T value{};
    E error{};
    static Result<T, E> ok_of(const T& v) {
        Result<T, E> r;
        r.ok = true;
        r.value = v;
        return r;
    }
    static Result<T, E> err_of(const E& e) {
        Result<T, E> r;
        r.ok = false;
        r.error = e;
        return r;
    }
    bool is_ok() const { return ok; }
    bool is_err() const { return !ok; }
    T unwrap() const {
        if (!ok) panic("unwrap() on Err");
        return value;
    }
    E unwrap_err() const {
        if (ok) panic("unwrap_err() on Ok");
        return error;
    }
    T unwrap_or(const T& fallback) const { return ok ? value : fallback; }
};

// ---------------------------------------------------------------------------
// MKOD 1.0.6 stage 3: `Box<T>`, `Rc<T>` and `Weak<T>`.
//
// Box<T> is a value that owns one heap slot; copying a Box copies the value it
// holds. Rc<T> shares one control block between every handle: `clone()` makes a
// second strong handle, `downgrade()` a weak one, and the value dies when the
// last strong handle goes away. Weak<T> never keeps the value alive; `upgrade()`
// returns the handle again as long as a strong one exists.
// ---------------------------------------------------------------------------
template <class T>
struct Box {
    // A Box owns its value: copying a Box copies the value it holds, so two
    // bindings never share one slot. `get()` hands out a copy for the same
    // reason, and `set()` replaces the value in place.
    T value{};
    Box() = default;
    explicit Box(const T& v) : value(v) {}
    T get() const { return value; }
    void set(const T& v) { value = v; }
};

template <class T>
struct RcBlock {
    int64_t strong = 1;
    int64_t weak = 0;
    T value{};
};

template <class T>
struct Rc;
template <class T>
struct Weak;

template <class T>
struct Rc {
    RcBlock<T>* block = nullptr;
    Rc() = default;
    explicit Rc(const T& v) : block(new RcBlock<T>()) { block->value = v; }
    explicit Rc(RcBlock<T>* existing) : block(existing) {
        if (block != nullptr) ++block->strong;
    }
    Rc(const Rc& other) : block(other.block) {
        if (block != nullptr) ++block->strong;
    }
    Rc& operator=(const Rc& other) {
        if (this == &other) return *this;
        releaseBlock();
        block = other.block;
        if (block != nullptr) ++block->strong;
        return *this;
    }
    ~Rc() { releaseBlock(); }
    void releaseBlock() {
        if (block == nullptr) return;
        if (--block->strong <= 0) {
            // The value dies with the last strong handle; the control block is
            // kept while a Weak<T> still points at it, so `upgrade()` can still
            // answer None instead of reading freed memory.
            block->strong = 0;
            block->value = T{};
            if (block->weak <= 0) delete block;
        }
        block = nullptr;
    }
    T get() const { return block != nullptr ? block->value : T{}; }
    void set(const T& v) {
        if (block != nullptr && block->strong > 0) block->value = v;
    }
    Rc<T> clone() const { return Rc<T>(block); }
    Weak<T> downgrade() const;
    int64_t strong_count() const { return block != nullptr ? block->strong : 0; }
    int64_t weak_count() const { return block != nullptr ? block->weak : 0; }
};

template <class T>
struct Weak {
    RcBlock<T>* block = nullptr;
    Weak() = default;
    explicit Weak(RcBlock<T>* existing) : block(existing) {
        if (block != nullptr) ++block->weak;
    }
    Weak(const Weak& other) : block(other.block) {
        if (block != nullptr) ++block->weak;
    }
    Weak& operator=(const Weak& other) {
        if (this == &other) return *this;
        releaseBlock();
        block = other.block;
        if (block != nullptr) ++block->weak;
        return *this;
    }
    ~Weak() { releaseBlock(); }
    void releaseBlock() {
        if (block == nullptr) return;
        if (--block->weak <= 0 && block->strong <= 0) delete block;
        block = nullptr;
    }
    Option<Rc<T>> upgrade() const {
        if (block == nullptr || block->strong <= 0) return Option<Rc<T>>::none();
        return Option<Rc<T>>::some(Rc<T>(block));
    }
    int64_t strong_count() const { return block != nullptr ? block->strong : 0; }
    int64_t weak_count() const { return block != nullptr ? block->weak : 0; }
};

template <class T>
Weak<T> Rc<T>::downgrade() const {
    return Weak<T>(block);
}

// ---------------------------------------------------------------------------
// MKOD 1.0.5 stage 4: `defer`. The MSVC backend lowers `defer <stmt>` to this
// RAII guard; the destructor runs the statement when the block is left
// (fallthrough, `return`, `break`, `continue`), in reverse declaration order.
// ---------------------------------------------------------------------------
struct DeferGuard {
    std::function<void()> fn;
    ~DeferGuard() {
        if (fn) fn();
    }
};

// ---------------------------------------------------------------------------
// Built-in methods of `[T]` (std::vector) - MKOD 1.0 has no generics, so the
// collection API lives in the language itself: `xs.push(v)`, `xs.sort()`, ... .
// The code generator lowers those methods onto these helpers.
// ---------------------------------------------------------------------------
template <class T>
inline i32 rtLen(const T& value) {
    return static_cast<i32>(value.size());
}

template <class T, class V>
inline void arrayPush(Array<T>& xs, const V& value) {
    xs.push_back(static_cast<T>(value));
}

template <class T>
inline T arrayPop(Array<T>& xs) {
    if (xs.empty()) panic("pop() on an empty array");
    T value = std::move(xs.back());
    xs.pop_back();
    return value;
}

template <class T>
inline T arrayFirst(const Array<T>& xs) {
    if (xs.empty()) panic("first() on an empty array");
    return xs.front();
}

template <class T>
inline T arrayLast(const Array<T>& xs) {
    if (xs.empty()) panic("last() on an empty array");
    return xs.back();
}

template <class T>
inline void arrayClear(Array<T>& xs) {
    xs.clear();
}

template <class T, class V>
inline void arrayInsert(Array<T>& xs, i32 index, const V& value) {
    if (index < 0 || static_cast<std::size_t>(index) > xs.size())
        panic("insert() index out of range");
    xs.insert(xs.begin() + index, static_cast<T>(value));
}

template <class T>
inline T arrayRemoveAt(Array<T>& xs, i32 index) {
    if (index < 0 || static_cast<std::size_t>(index) >= xs.size())
        panic("remove_at() index out of range");
    T value = std::move(xs[static_cast<std::size_t>(index)]);
    xs.erase(xs.begin() + index);
    return value;
}

template <class T, class V>
inline bool arrayContains(const Array<T>& xs, const V& value) {
    for (const T& item : xs) {
        if (item == static_cast<T>(value)) return true;
    }
    return false;
}

template <class T, class V>
inline i32 arrayIndexOf(const Array<T>& xs, const V& value) {
    for (std::size_t i = 0; i < xs.size(); ++i) {
        if (xs[i] == static_cast<T>(value)) return static_cast<i32>(i);
    }
    return -1;
}

template <class T>
inline void arrayReverse(Array<T>& xs) {
    std::reverse(xs.begin(), xs.end());
}

template <class T>
inline void arraySort(Array<T>& xs) {
    std::sort(xs.begin(), xs.end());
}

template <class T>
inline Array<T> arraySlice(const Array<T>& xs, i32 from, i32 to) {
    if (from < 0) from = 0;
    if (to > static_cast<i32>(xs.size())) to = static_cast<i32>(xs.size());
    if (to < from) to = from;
    return Array<T>(xs.begin() + from, xs.begin() + to);
}

template <class T>
inline Array<T> arrayCopy(const Array<T>& xs) {
    return xs;
}

template <class T, class V>
inline void arrayResize(Array<T>& xs, i32 count, const V& value) {
    if (count < 0) panic("resize() with a negative length");
    xs.resize(static_cast<std::size_t>(count), static_cast<T>(value));
}

inline string arrayJoin(const Array<string>& xs, const string& separator) {
    string out;
    for (std::size_t i = 0; i < xs.size(); ++i) {
        if (i != 0) out += separator;
        out += xs[i];
    }
    return out;
}

// ---------------------------------------------------------------------------
// Built-in methods of `str` (std::string)
// ---------------------------------------------------------------------------
inline i32 strLen(const string& s) { return static_cast<i32>(s.size()); }

inline string strSub(const string& s, i32 from, i32 count) {
    if (from < 0) from = 0;
    if (from > static_cast<i32>(s.size())) from = static_cast<i32>(s.size());
    if (count < 0) count = 0;
    return s.substr(static_cast<std::size_t>(from), static_cast<std::size_t>(count));
}

inline i32 strFind(const string& s, const string& needle) {
    const std::size_t pos = s.find(needle);
    return pos == string::npos ? -1 : static_cast<i32>(pos);
}

inline i32 strFindFrom(const string& s, const string& needle, i32 from) {
    if (from < 0) from = 0;
    if (from > static_cast<i32>(s.size())) return -1;
    const std::size_t pos = s.find(needle, static_cast<std::size_t>(from));
    return pos == string::npos ? -1 : static_cast<i32>(pos);
}

inline bool strContains(const string& s, const string& needle) {
    return s.find(needle) != string::npos;
}

inline bool strStartsWith(const string& s, const string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

inline bool strEndsWith(const string& s, const string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

inline string strReplace(const string& s, const string& from, const string& to) {
    if (from.empty()) return s;
    string out;
    std::size_t pos = 0;
    while (true) {
        const std::size_t hit = s.find(from, pos);
        if (hit == string::npos) {
            out += s.substr(pos);
            break;
        }
        out += s.substr(pos, hit - pos);
        out += to;
        pos = hit + from.size();
    }
    return out;
}

inline string strTrim(const string& s) {
    std::size_t begin = 0;
    std::size_t end = s.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(s[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(begin, end - begin);
}

inline string strUpper(const string& s) {
    string out = s;
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

inline string strLower(const string& s) {
    string out = s;
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

inline string strRepeat(const string& s, i32 count) {
    string out;
    for (i32 i = 0; i < count; ++i) out += s;
    return out;
}

inline char strCharAt(const string& s, i32 index) {
    return s[static_cast<std::size_t>(checkIndex(index, s.size(), "string"))];
}

inline Array<string> strSplit(const string& s, const string& separator) {
    Array<string> out;
    if (separator.empty()) {
        out.push_back(s);
        return out;
    }
    std::size_t pos = 0;
    while (true) {
        const std::size_t hit = s.find(separator, pos);
        if (hit == string::npos) {
            out.push_back(s.substr(pos));
            break;
        }
        out.push_back(s.substr(pos, hit - pos));
        pos = hit + separator.size();
    }
    return out;
}

inline Array<string> strLines(const string& s) {
    Array<string> out;
    std::size_t pos = 0;
    while (pos <= s.size()) {
        const std::size_t hit = s.find('\n', pos);
        std::string line = hit == string::npos ? s.substr(pos) : s.substr(pos, hit - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out.push_back(line);
        if (hit == string::npos) break;
        pos = hit + 1;
    }
    while (!out.empty() && out.back().empty()) out.pop_back();
    return out;
}

inline bool strIsInt(const string& s) {
    const string text = strTrim(s);
    if (text.empty()) return false;
    std::size_t start = (text[0] == '+' || text[0] == '-') ? 1 : 0;
    if (start >= text.size()) return false;
    for (std::size_t i = start; i < text.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(text[i]))) return false;
    }
    return true;
}

inline bool strIsFloat(const string& s) {
    const string text = strTrim(s);
    if (text.empty()) return false;
    char* end = nullptr;
    std::strtod(text.c_str(), &end);
    return end != nullptr && *end == '\0' && end != text.c_str();
}

inline i32 strToI32(const string& s) {
    const string text = strTrim(s);
    if (text.empty()) return 0;
    char* end = nullptr;
    const long long value = std::strtoll(text.c_str(), &end, 10);
    if (end == text.c_str()) return 0;
    return static_cast<i32>(value);
}

inline i64 strToI64(const string& s) {
    const string text = strTrim(s);
    if (text.empty()) return 0;
    char* end = nullptr;
    const long long value = std::strtoll(text.c_str(), &end, 10);
    if (end == text.c_str()) return 0;
    return static_cast<i64>(value);
}

inline f64 strToF64(const string& s) {
    const string text = strTrim(s);
    if (text.empty()) return 0.0;
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (end == text.c_str()) return 0.0;
    return value;
}

inline f32 strToF32(const string& s) { return static_cast<f32>(strToF64(s)); }

// ---------------------------------------------------------------------------
// Formatting helpers shared by string interpolation and the standard library.
// ---------------------------------------------------------------------------
inline string intToStr(i64 value) { return toString(value); }
inline string floatToStr(f64 value) { return toString(value); }
inline string charToStr(char value) { return string(1, value); }
inline string boolToStr(bool value) { return value ? "true" : "false"; }

}  // namespace mkod

