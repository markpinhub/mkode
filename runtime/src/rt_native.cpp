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
#include <new>
#include <psapi.h>
#include <shellapi.h>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

extern "C" void mk_rt_init(int argc, char** argv);
extern "C" void mk_nat_debug_stack_print();

namespace {

[[noreturn]] void nativePanic(const char* message) {
    std::fputs("MKOD panic: ", stderr);
    std::fputs(message, stderr);
    std::fputc('\n', stderr);
    std::abort();
}

// MKOD 1.0.2: panics carry the MKOD source location after the unchanged first
// line. The native backend passes one interned string "<file.mkod>:<line>:<col>|<fn>"
// (see native.cpp siteKey / siteKey(); runtime helpers do not know the call
// site). A null/empty site keeps the original 1.0.1 single-line output.
static void splitSite(const char* site, std::string& where, std::string& fn) {
    where.clear();
    fn.clear();
    if (site == nullptr || *site == '\0') return;
    const char* bar = std::strrchr(site, '|');
    if (bar == nullptr) {
        where = site;
    } else {
        where.assign(site, static_cast<size_t>(bar - site));
        fn = bar + 1;
    }
}

[[noreturn]] void nativePanicAt(const char* message, const char* site) {
    std::fputs("MKOD panic: ", stderr);
    std::fputs(message, stderr);
    std::fputc('\n', stderr);
    if (site != nullptr && *site != '\0') {
        std::string where;
        std::string fn;
        splitSite(site, where, fn);
        std::fprintf(stderr, "  at %s in fn %s\n", where.c_str(),
                     fn.empty() ? "<entry>" : fn.c_str());
    }
    mk_nat_debug_stack_print();
    std::fflush(stderr);
    std::abort();
}

void checkBounds(int64_t index, size_t size, const char* what, const char* site = nullptr) {
    if (index < 0 || static_cast<size_t>(index) >= size) {
        std::string message = std::string(what) + " index out of range";
        nativePanicAt(message.c_str(), site);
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

// ---------------------------------------------------------------------------
// Object headers and ownership bookkeeping (MKOD 1.0.6).
//
// Every heap object the native backend owns - a `str` (std::string object), a
// `[T]` (std::vector<T> object) or a raw block (struct, enum with data,
// Option/Result, closure, range) - is preceded by a 32-byte header. The header
// lets the runtime release an object from the pointer alone (no side table):
// it says what the object is, whether it may be released at all (string
// literals are pinned) and how many bytes it occupies for the memory report.
// A released object gets the `dead` magic, so a second release of the same
// pointer is a no-op instead of a double free.
// ---------------------------------------------------------------------------
enum ObjKind : uint16_t {
    OBJ_STR = 1,
    OBJ_RAW = 2,
    OBJ_ARR = 3,
    // MKOD 1.0.6 stage 3: a `Weak<T>` handle - a one-slot block that points at
    // the `Rc<T>` control block without keeping its value alive.
    OBJ_WEAK = 4
};
constexpr uint32_t kObjAlive = 0x4D4B4F42u;   // live object
constexpr uint32_t kObjDead = 0x4D4B4F44u;    // released object
constexpr uint16_t kObjFlagPinned = 1u;       // never released (literal / static)
// MKOD 1.0.6 stage 1b: an object the code generator created as the content of a
// binding, a field or an element. It is counted by the memory report but never
// joins the statement temp list, so a store needs no `mk_nat_temp_keep` call.
constexpr uint16_t kObjFlagOwned = 2u;
// MKOD 1.0.6 stage 3: an `Rc<T>` control block. Its two payload slots are
// `{weak count, value}` and the header's `refs` field is the strong count.
constexpr uint16_t kObjFlagRc = 4u;

struct ObjHeader {
    uint32_t magic;
    uint16_t kind;
    uint16_t flags;
    int32_t elemKind;          // array element kind, or the variant of an enum block
    int32_t refs;              // reference count (1 = one owner)
    int64_t bytes;
    const int64_t* desc;       // slot descriptor of a block / of a struct array's elements
};
static_assert(sizeof(ObjHeader) == 32, "the object header keeps 16-byte alignment");
constexpr size_t kObjHeaderSize = sizeof(ObjHeader);

// MKOD 1.0.6 stage 1b: a block (struct, Option/Result, enum with data, closure,
// interface box, range, closure environment) carries a descriptor of its slots:
//
//   desc[0]     = number of 8-byte slots (the payload size / 8)
//   desc[1 + i] = kSlotNone / kSlotShare / kSlotClone for slot i
//
// The descriptor is emitted by the code generator as a static .data table and
// referenced from the object header, so a release or a copy of a block needs no
// type information at run time: it walks the descriptor instead.
constexpr int64_t kSlotNone = 0;    // scalar (number, pointer, enum value)
constexpr int64_t kSlotShare = 1;   // shared object: retain on copy, release on drop
constexpr int64_t kSlotClone = 2;   // owned object: deep copy on copy, release on drop

ObjHeader* objHeader(void* object) {
    return reinterpret_cast<ObjHeader*>(static_cast<char*>(object) - kObjHeaderSize);
}

// Per-thread ownership state: the list of temporary objects created by the
// current statement plus the counters behind `markk run --memory-report`.
struct OwnState {
    std::vector<void*> temps;
    int64_t allocObjects = 0;
    int64_t allocBytes = 0;
    int64_t freeObjects = 0;
    int64_t freeBytes = 0;
    int64_t liveObjects = 0;
    int64_t liveBytes = 0;
    int64_t peakObjects = 0;
    int64_t peakBytes = 0;
    size_t peakTemps = 0;
};

OwnState& ownState() {
    static thread_local OwnState state;
    return state;
}

void noteObjectCreated(void* object, ObjHeader* header, bool temporary) {
    if ((header->flags & kObjFlagPinned) != 0) return;  // static literals are not heap objects
    OwnState& state = ownState();
    ++state.allocObjects;
    state.allocBytes += header->bytes;
    ++state.liveObjects;
    state.liveBytes += header->bytes;
    if (state.liveObjects > state.peakObjects) state.peakObjects = state.liveObjects;
    if (state.liveBytes > state.peakBytes) state.peakBytes = state.liveBytes;
    // MKOD 1.0.6 stage 1b: an object the compiler created for a binding, field or
    // element is owned by that store from the start, so it never joins the temp
    // list (no `mk_nat_temp_keep` call is needed for it).
    if (temporary && (header->flags & kObjFlagOwned) == 0) {
        state.temps.push_back(object);
        if (state.temps.size() > state.peakTemps) state.peakTemps = state.temps.size();
    }
}

void noteObjectReleased(const ObjHeader* header) {
    OwnState& state = ownState();
    ++state.freeObjects;
    state.freeBytes += header->bytes;
    --state.liveObjects;
    state.liveBytes -= header->bytes;
}

// ---------------------------------------------------------------------------
// String object pool (MKOD 1.0.2, header-aware since 1.0.6).
//
// The native backend gives every `str` binding its own heap std::string object,
// so one operator new per clone/concat would be pure overhead. These small
// per-thread slabs carve std::string storage without touching the CRT heap for
// every operation; short strings stay entirely inside the object.
// ---------------------------------------------------------------------------
constexpr size_t kStringPoolSlots = 64;
constexpr size_t kStringSlotStride = ((sizeof(std::string) + kObjHeaderSize + 15) / 16) * 16;

// MKOD 1.0.4: a released object goes back to a per-thread free list, so a
// string dropped at the end of a loop iteration is rebuilt in the same slot
// (and the heap buffer of a long string is really freed by the destructor).
struct StringPoolState {
    char* block = nullptr;
    size_t used = kStringPoolSlots;
    std::vector<std::string*> freeSlots;
};

StringPoolState& stringPoolState() {
    static thread_local StringPoolState state;
    return state;
}

std::string* allocStringObject() {
    StringPoolState& state = stringPoolState();
    if (!state.freeSlots.empty()) {
        std::string* slot = state.freeSlots.back();
        state.freeSlots.pop_back();
        return slot;
    }
    if (state.used >= kStringPoolSlots) {
        state.block = static_cast<char*>(std::malloc(kStringSlotStride * kStringPoolSlots));
        if (state.block == nullptr) nativePanic("out of memory");
        state.used = 0;
    }
    return reinterpret_cast<std::string*>(state.block + state.used++ * kStringSlotStride +
                                          kObjHeaderSize);
}

// `temporary` objects go on the statement temp list; pinned objects (string
// literals) are shared by the whole process and are never released.
std::string* makeStringValue(std::string&& value, bool temporary) {
    std::string* object = new (allocStringObject()) std::string(std::move(value));
    ObjHeader* header = objHeader(object);
    header->magic = kObjAlive;
    header->kind = OBJ_STR;
    header->flags = temporary ? 0u : kObjFlagPinned;
    header->elemKind = 0;
    header->refs = 1;
    header->bytes = static_cast<int64_t>(sizeof(std::string) + object->capacity());
    header->desc = nullptr;
    noteObjectCreated(object, header, temporary);
    return object;
}
std::string* makeString() { return makeStringValue(std::string(), true); }
std::string* makeString(const std::string& value) { return makeStringValue(std::string(value), true); }
std::string* makeString(std::string&& value) { return makeStringValue(std::move(value), true); }
std::string* makeString(const char* text) {
    return makeStringValue(std::string(text == nullptr ? "" : text), true);
}
// MKOD 1.0.6 stage 1b: a copy the compiler made for a binding, field or element.
// It is owned by that store immediately, so it never joins the temp list.
std::string* makeOwnedString(const std::string& value) {
    std::string* object = new (allocStringObject()) std::string(value);
    ObjHeader* header = objHeader(object);
    header->magic = kObjAlive;
    header->kind = OBJ_STR;
    header->flags = kObjFlagOwned;
    header->elemKind = 0;
    header->refs = 1;
    header->bytes = static_cast<int64_t>(sizeof(std::string) + object->capacity());
    header->desc = nullptr;
    noteObjectCreated(object, header, false);
    return object;
}
std::string* makePinnedString(const std::string& value) {
    return makeStringValue(std::string(value), false);
}
std::string* makePinnedString(const char* text) {
    return makeStringValue(std::string(text == nullptr ? "" : text), false);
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
    K_U64 = 6, K_I64 = 7, K_F32 = 8, K_F64 = 9, K_STR = 10, K_PTR = 11,
    // MKOD 1.0.6 stage 1b: an array element that owns a heap object (a closure,
    // an Option/Result, an enum with data, an interface box, a range). The array
    // releases those objects when it is destroyed, cleared or shrunk.
    K_OBJ = 12
};

// MKOD 1.0.6: an array of struct values keeps the fields of every element
// inline, `slots` machine words per element, so the elements are contiguous
// and `arr` converts to `ptr Struct` exactly like the MSVC backend's
// std::vector<T>. The compiler encodes that kind as `kStructKindBase + slots`
// (a struct is never smaller than one slot, so 100 + n never collides with the
// kinds above); `mk_nat_arr_data` then returns the address of the first
// element's fields.
constexpr int32_t kStructKindBase = 100;

bool isStructKind(int32_t kind) { return kind >= kStructKindBase; }
size_t structKindSlots(int32_t kind) { return static_cast<size_t>(kind - kStructKindBase); }

// ---------------------------------------------------------------------------
// Object release (MKOD 1.0.6).
//
// `releaseObject` is the single release path: it looks at the header, refuses
// foreign or pinned pointers, marks the object dead and dispatches on the kind.
// String objects go back to the pool, array objects run their vector
// destructor, raw blocks are simply freed.
// ---------------------------------------------------------------------------
template <class T>
void destroyVectorObject(void* object) {
    using Vec = std::vector<T>;
    static_cast<Vec*>(object)->~Vec();
}

void destroyArrayObject(void* object, int32_t kind) {
    if (isStructKind(kind)) {
        destroyVectorObject<uint64_t>(object);
        return;
    }
    switch (kind) {
        case K_U8: destroyVectorObject<uint8_t>(object); return;
        case K_I8: destroyVectorObject<int8_t>(object); return;
        case K_U16: destroyVectorObject<uint16_t>(object); return;
        case K_I16: destroyVectorObject<int16_t>(object); return;
        case K_U32: destroyVectorObject<uint32_t>(object); return;
        case K_I32: destroyVectorObject<int32_t>(object); return;
        case K_U64: destroyVectorObject<uint64_t>(object); return;
        case K_I64: destroyVectorObject<int64_t>(object); return;
        case K_F32: destroyVectorObject<float>(object); return;
        case K_F64: destroyVectorObject<double>(object); return;
        case K_STR: destroyVectorObject<std::string>(object); return;
        case K_PTR: destroyVectorObject<uint64_t>(object); return;
        case K_OBJ: destroyVectorObject<uint64_t>(object); return;
        default: destroyVectorObject<uint8_t>(object); return;
    }
}

void releaseArrayElements(void* object, const ObjHeader* header);
void* cloneObject(void* object);
void consumeBlockShell(void* block);

bool releaseObject(void* object) {
    if (object == nullptr) return false;
    ObjHeader* header = objHeader(object);
    if (header->magic != kObjAlive) return false;
    if ((header->flags & kObjFlagPinned) != 0) return false;
    // MKOD 1.0.6 stage 1b: a shared object (a closure environment) survives until
    // the last owner drops it; every other object has exactly one owner.
    if (header->refs > 1) {
        --header->refs;
        return false;
    }
    // MKOD 1.0.6 stage 3: the last strong handle of an `Rc<T>` drops the value.
    // The control block itself stays alive while a `Weak<T>` still points at it,
    // so `upgrade()` can still answer `None` instead of reading freed memory.
    if ((header->flags & kObjFlagRc) != 0) {
        auto* words = static_cast<uint64_t*>(object);
        const int64_t* rcDesc = header->desc;
        if (rcDesc != nullptr && rcDesc[2] != kSlotNone) {
            releaseObject(reinterpret_cast<void*>(words[1]));
        }
        words[1] = 0;
        header->refs = 0;
        if (static_cast<int64_t>(words[0]) > 0) return false;   // weak handles remain
        header->magic = kObjDead;
        noteObjectReleased(header);
        std::free(header);
        return true;
    }
    header->magic = kObjDead;
    noteObjectReleased(header);
    switch (header->kind) {
        case OBJ_STR: {
            auto* text = static_cast<std::string*>(object);
            text->~basic_string();
            stringPoolState().freeSlots.push_back(text);
            return true;
        }
        case OBJ_ARR: {
            releaseArrayElements(object, header);
            destroyArrayObject(object, header->elemKind);
            std::free(header);
            return true;
        }
        case OBJ_WEAK: {
            // MKOD 1.0.6 stage 3: the last copy of a `Weak<T>` handle goes away;
            // the control block dies with it when no strong handle is left.
            void* control = reinterpret_cast<void*>(static_cast<uint64_t*>(object)[0]);
            std::free(header);
            if (control != nullptr) {
                ObjHeader* ch = objHeader(control);
                if (ch->magic == kObjAlive) {
                    auto* cwords = static_cast<uint64_t*>(control);
                    if (static_cast<int64_t>(cwords[0]) > 0) --cwords[0];
                    if (cwords[0] == 0 && ch->refs == 0) {
                        ch->magic = kObjDead;
                        noteObjectReleased(ch);
                        std::free(ch);
                    }
                }
            }
            return true;
        }
        case OBJ_RAW:
        default: {
            const int64_t* desc = header->desc;
            if (desc != nullptr) {
                const int64_t slots = desc[0];
                auto* words = static_cast<void**>(object);
                for (int64_t i = 0; i < slots; ++i) {
                    if (desc[1 + i] == kSlotNone) continue;
                    releaseObject(words[i]);
                }
            }
            std::free(header);
            return true;
        }
    }
}

// MKOD 1.0.6 stage 1b: retain / clone / release of one object a descriptor slot
// points at. `cloneObject` is the deep copy a value copy needs: a string gets
// its own buffer, an array a copy of its elements, a block a copy of its slots.
void retainObject(void* object) {
    if (object == nullptr) return;
    ObjHeader* header = objHeader(object);
    if (header->magic != kObjAlive) return;
    if ((header->flags & kObjFlagPinned) != 0) return;
    ++header->refs;
}

// MKOD 1.0.6 stage 1b: adds a copy the runtime made for an expression result
// (`pop()` of an owned element) to the statement temp list, so the calling
// statement releases it unless a binding takes it over.
void trackTemp(void* object) {
    if (object == nullptr) return;
    ObjHeader* header = objHeader(object);
    if (header->magic != kObjAlive) return;
    if ((header->flags & kObjFlagPinned) != 0) return;
    OwnState& state = ownState();
    for (void* existing : state.temps) {
        if (existing == object) return;
    }
    state.temps.push_back(object);
    if (state.temps.size() > state.peakTemps) state.peakTemps = state.temps.size();
}

// MKOD 1.0.6 stage 1b: an array whose elements own heap objects (`K_OBJ`) or are
// struct blocks with owning fields (`kStructKindBase + slots`) has to release
// them before the vector goes away.
void releaseArrayElements(void* object, const ObjHeader* header) {
    const int32_t kind = header->elemKind;
    if (kind == K_OBJ) {
        auto* p = static_cast<std::vector<uint64_t>*>(object);
        for (uint64_t& slot : *p) releaseObject(reinterpret_cast<void*>(slot));
        return;
    }
    const int64_t* desc = header->desc;
    if (!isStructKind(kind) || desc == nullptr) return;
    const int64_t slots = desc[0];
    if (slots <= 0) return;
    auto* p = static_cast<std::vector<uint64_t>*>(object);
    for (size_t at = 0; at + static_cast<size_t>(slots) <= p->size();
         at += static_cast<size_t>(slots)) {
        for (int64_t i = 0; i < slots; ++i) {
            if (desc[1 + i] == kSlotNone) continue;
            releaseObject(reinterpret_cast<void*>(p->data()[at + static_cast<size_t>(i)]));
        }
    }
}

// Releases the memory of a block whose slots were moved into another container
// (an array element or a struct field): the fields are NOT released, they were
// handed over.
void consumeBlockShell(void* block) {
    if (block == nullptr) return;
    ObjHeader* header = objHeader(block);
    if (header->magic != kObjAlive) return;
    if ((header->flags & kObjFlagPinned) != 0) return;
    header->magic = kObjDead;
    noteObjectReleased(header);
    std::free(header);
}

// Allocates a block with a descriptor. `owned` blocks belong to the store the
// compiler put them in (see kObjFlagOwned); every other block is a temporary of
// the current statement.
void* blockAlloc(int64_t size, const int64_t* desc, bool owned) {
    if (size <= 0) size = 8;
    void* raw = std::calloc(1, kObjHeaderSize + static_cast<size_t>(size));
    if (raw == nullptr) nativePanic("out of memory");
    auto* header = static_cast<ObjHeader*>(raw);
    header->magic = kObjAlive;
    header->kind = OBJ_RAW;
    header->flags = owned ? kObjFlagOwned : 0u;
    header->elemKind = 0;
    header->refs = 1;
    header->bytes = size;
    header->desc = desc;
    void* object = static_cast<char*>(raw) + kObjHeaderSize;
    noteObjectCreated(object, header, !owned);
    return object;
}

// Copies a block described by `desc`. A null `desc` takes the descriptor of the
// source's own header (a payload enum block knows its variant), which makes the
// copy valid even when the source is an interior pointer of an array element.
// `owned` copies belong to the binding/field/element the compiler stores them
// in; every other copy is a temporary of the current statement.
void* blockClone(const void* source, const int64_t* desc, bool owned = true) {
    if (source == nullptr) return nullptr;
    if (desc == nullptr) {
        const ObjHeader* src = objHeader(const_cast<void*>(source));
        if (src->magic != kObjAlive) return nullptr;
        desc = src->desc;
        if (desc == nullptr) return nullptr;
    }
    const int64_t slots = desc[0];
    void* out = blockAlloc(slots * 8, desc, owned);
    std::memcpy(out, source, static_cast<size_t>(slots) * 8);
    auto* words = static_cast<uint64_t*>(out);
    for (int64_t i = 0; i < slots; ++i) {
        const int64_t kind = desc[1 + i];
        if (kind == kSlotNone) continue;
        void* child = reinterpret_cast<void*>(words[i]);
        if (child == nullptr) continue;
        if (kind == kSlotShare) {
            retainObject(child);
        } else {
            words[i] = reinterpret_cast<uint64_t>(cloneObject(child));
        }
    }
    return out;
}

// Element kind of a vector<T>, used when an array object is created.
template <class T>
struct KindOf;
template <> struct KindOf<uint8_t> { static constexpr int32_t value = K_U8; };
template <> struct KindOf<int8_t> { static constexpr int32_t value = K_I8; };
template <> struct KindOf<uint16_t> { static constexpr int32_t value = K_U16; };
template <> struct KindOf<int16_t> { static constexpr int32_t value = K_I16; };
template <> struct KindOf<uint32_t> { static constexpr int32_t value = K_U32; };
template <> struct KindOf<int32_t> { static constexpr int32_t value = K_I32; };
template <> struct KindOf<uint64_t> { static constexpr int32_t value = K_U64; };
template <> struct KindOf<int64_t> { static constexpr int32_t value = K_I64; };
template <> struct KindOf<float> { static constexpr int32_t value = K_F32; };
template <> struct KindOf<double> { static constexpr int32_t value = K_F64; };
template <> struct KindOf<std::string> { static constexpr int32_t value = K_STR; };

// Allocates a std::vector<T> object inside an array header. The object starts
// empty; the caller fills it. It is registered as a temporary of the statement
// that created it (see mk_nat_temp_mark / mk_nat_temp_release).
template <class Vec>
Vec* newArrayObject(int32_t kind, const int64_t* desc = nullptr, bool owned = false) {
    void* raw = std::malloc(kObjHeaderSize + sizeof(Vec));
    if (raw == nullptr) nativePanic("out of memory");
    auto* header = static_cast<ObjHeader*>(raw);
    void* object = static_cast<char*>(raw) + kObjHeaderSize;
    Vec* value = new (object) Vec();
    header->magic = kObjAlive;
    header->kind = OBJ_ARR;
    header->flags = owned ? kObjFlagOwned : 0u;
    header->elemKind = kind;
    header->refs = 1;
    header->bytes = static_cast<int64_t>(sizeof(Vec));
    header->desc = desc;
    noteObjectCreated(value, header, !owned);
    return value;
}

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
    static uint64_t get(const void* v, int64_t index, const char* site) {
        const auto* p = static_cast<const Vec*>(v);
        if (p == nullptr) nativePanicAt("array index out of range", site);
        checkBounds(index, p->size(), "array", site);
        return Bits<T>::to((*p)[static_cast<size_t>(index)]);
    }
    static void set(void* v, int64_t index, uint64_t bits, const char* site) {
        auto* p = static_cast<Vec*>(v);
        if (p == nullptr) nativePanicAt("array index out of range", site);
        checkBounds(index, p->size(), "array", site);
        (*p)[static_cast<size_t>(index)] = Bits<T>::from(bits);
    }
    static void push(void* v, uint64_t bits) {
        static_cast<Vec*>(v)->push_back(Bits<T>::from(bits));
    }
    static uint64_t pop(void* v, const char* site) {
        auto* p = static_cast<Vec*>(v);
        if (p == nullptr || p->empty()) nativePanicAt("pop() on an empty array", site);
        const T value = p->back();
        p->pop_back();
        return Bits<T>::to(value);
    }
    static uint64_t first(const void* v, const char* site) {
        const auto* p = static_cast<const Vec*>(v);
        if (p == nullptr || p->empty()) nativePanicAt("first() on an empty array", site);
        return Bits<T>::to(p->front());
    }
    static uint64_t last(const void* v, const char* site) {
        const auto* p = static_cast<const Vec*>(v);
        if (p == nullptr || p->empty()) nativePanicAt("last() on an empty array", site);
        return Bits<T>::to(p->back());
    }
    static void clear(void* v) { static_cast<Vec*>(v)->clear(); }
    static void insert(void* v, int64_t index, uint64_t bits, const char* site) {
        auto* p = static_cast<Vec*>(v);
        if (p == nullptr || index < 0 || static_cast<size_t>(index) > p->size()) {
            nativePanicAt("insert() index out of range", site);
        }
        p->insert(p->begin() + index, Bits<T>::from(bits));
    }
    static uint64_t removeAt(void* v, int64_t index, const char* site) {
        auto* p = static_cast<Vec*>(v);
        if (p == nullptr) nativePanicAt("remove_at() index out of range", site);
        checkBounds(index, p->size(), "remove_at()", site);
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
        Vec* out = newArrayObject<Vec>(KindOf<T>::value);
        if (p == nullptr) return out;
        int64_t begin = from < 0 ? 0 : from;
        int64_t end = to > static_cast<int64_t>(p->size()) ? static_cast<int64_t>(p->size()) : to;
        if (end < begin) end = begin;
        out->assign(p->begin() + begin, p->begin() + end);
        return out;
    }
    static void resize(void* v, int64_t count, uint64_t bits, const char* site) {
        auto* p = static_cast<Vec*>(v);
        if (count < 0) nativePanicAt("resize() with a negative length", site);
        p->resize(static_cast<size_t>(count), Bits<T>::from(bits));
    }
    static void* clone(const void* v, bool owned = false) {
        const auto* p = static_cast<const Vec*>(v);
        Vec* out = newArrayObject<Vec>(KindOf<T>::value, nullptr, owned);
        if (p != nullptr) *out = *p;
        return out;
    }
    static void* data(void* v) {
        auto* p = static_cast<Vec*>(v);
        return (p == nullptr || p->empty()) ? nullptr : static_cast<void*>(p->data());
    }
    static void* elemAddr(void* v, int64_t index, const char* site) {
        auto* p = static_cast<Vec*>(v);
        if (p == nullptr) nativePanicAt("array index out of range", site);
        checkBounds(index, p->size(), "array", site);
        return static_cast<void*>(&(*p)[static_cast<size_t>(index)]);
    }
};  // Ops

struct StrVecOps {
    using Vec = std::vector<std::string>;
    static int64_t len(const void* v) {
        const auto* p = static_cast<const Vec*>(v);
        return p == nullptr ? 0 : static_cast<int64_t>(p->size());
    }
    static const std::string& at(const void* v, int64_t index, const char* site) {
        const auto* p = static_cast<const Vec*>(v);
        if (p == nullptr) nativePanicAt("array index out of range", site);
        checkBounds(index, p->size(), "array", site);
        return (*p)[static_cast<size_t>(index)];
    }
};

extern "C" void* mk_nat_memdup(const void* source, int64_t size);

// MKOD 1.0.6: operations on an array of struct values (see kStructKindBase).
// The vector is a flat run of `slots`-word elements; every helper works with an
// element index and converts it to the word range of that element.
struct StructVecOps {
    using Vec = std::vector<uint64_t>;

    // MKOD 1.0.6 stage 1b: the array object carries the descriptor of its element
    // struct, so the owning fields of an element are released when the element is
    // dropped and cloned when a value is copied out of the array.
    static const int64_t* descOf(const void* v) {
        if (v == nullptr) return nullptr;
        const ObjHeader* header = objHeader(const_cast<void*>(v));
        return header->magic == kObjAlive ? header->desc : nullptr;
    }
    static size_t count(const Vec* p, size_t slots) {
        return slots == 0 || p == nullptr ? 0 : p->size() / slots;
    }
    static int64_t len(const void* v, int32_t kind) {
        return static_cast<int64_t>(count(static_cast<const Vec*>(v), structKindSlots(kind)));
    }
    static uint64_t* at(void* v, int32_t kind, int64_t index, const char* site) {
        auto* p = static_cast<Vec*>(v);
        const size_t slots = structKindSlots(kind);
        if (p == nullptr) nativePanicAt("array index out of range", site);
        checkBounds(index, count(p, slots), "array", site);
        return p->data() + static_cast<size_t>(index) * slots;
    }
    // Releases the owning fields of one element.
    static void releaseElement(const int64_t* desc, uint64_t* element, size_t slots) {
        if (desc == nullptr) return;
        for (size_t i = 0; i < slots; ++i) {
            if (desc[1 + i] == kSlotNone) continue;
            releaseObject(reinterpret_cast<void*>(element[i]));
            element[i] = 0;
        }
    }
    // A struct value passed to an array helper is a fresh block the compiler
    // cloned for this store; its slots are moved in and the shell is released.
    static void copyIn(uint64_t* target, uint64_t source, size_t slots) {
        if (source == 0) return;
        std::memcpy(target, reinterpret_cast<const void*>(source), slots * sizeof(uint64_t));
        consumeBlockShell(reinterpret_cast<void*>(source));
    }
    // Copies the slots of `source` into `target` as fresh values (`source` keeps
    // its own objects): used when one value fills several elements.
    static void cloneIn(uint64_t* target, const uint64_t* source, const int64_t* desc, size_t slots) {
        for (size_t i = 0; i < slots; ++i) {
            const int64_t kind = desc == nullptr ? kSlotNone : desc[1 + i];
            if (kind == kSlotNone) {
                target[i] = source[i];
                continue;
            }
            void* child = reinterpret_cast<void*>(source[i]);
            if (child == nullptr) {
                target[i] = 0;
                continue;
            }
            if (kind == kSlotShare) {
                retainObject(child);
                target[i] = source[i];
            } else {
                target[i] = reinterpret_cast<uint64_t>(cloneObject(child));
            }
        }
    }
    static uint64_t copyOut(const uint64_t* source, const int64_t* desc, size_t slots) {
        if (desc == nullptr) {
            return reinterpret_cast<uint64_t>(mk_nat_memdup(source, static_cast<int32_t>(slots * 8)));
        }
        return reinterpret_cast<uint64_t>(blockClone(source, desc, false));
    }
    static void push(void* v, int32_t kind, uint64_t value) {
        auto* p = static_cast<Vec*>(v);
        const size_t slots = structKindSlots(kind);
        const size_t before = p->size();
        p->resize(before + slots, 0);
        copyIn(p->data() + before, value, slots);
    }
    static uint64_t pop(void* v, int32_t kind, const char* site) {
        auto* p = static_cast<Vec*>(v);
        const size_t slots = structKindSlots(kind);
        if (p == nullptr || count(p, slots) == 0) nativePanicAt("pop() on an empty array", site);
        const size_t before = p->size() - slots;
        const int64_t* desc = descOf(v);
        const uint64_t out = copyOut(p->data() + before, desc, slots);
        releaseElement(desc, p->data() + before, slots);
        p->resize(before, 0);
        return out;
    }
    static uint64_t first(const void* v, int32_t kind, const char* site) {
        const auto* p = static_cast<const Vec*>(v);
        const size_t slots = structKindSlots(kind);
        if (p == nullptr || count(p, slots) == 0) nativePanicAt("first() on an empty array", site);
        return reinterpret_cast<uint64_t>(p->data());
    }
    static uint64_t last(const void* v, int32_t kind, const char* site) {
        const auto* p = static_cast<const Vec*>(v);
        const size_t slots = structKindSlots(kind);
        if (p == nullptr || count(p, slots) == 0) nativePanicAt("last() on an empty array", site);
        return reinterpret_cast<uint64_t>(p->data() + (count(p, slots) - 1) * slots);
    }
    static void insert(void* v, int32_t kind, int64_t index, uint64_t value, const char* site) {
        auto* p = static_cast<Vec*>(v);
        const size_t slots = structKindSlots(kind);
        if (p == nullptr || index < 0 || static_cast<size_t>(index) > count(p, slots)) {
            nativePanicAt("insert() index out of range", site);
        }
        const size_t at = static_cast<size_t>(index) * slots;
        p->insert(p->begin() + static_cast<std::ptrdiff_t>(at), slots, 0);
        copyIn(p->data() + at, value, slots);
    }
    static uint64_t removeAt(void* v, int32_t kind, int64_t index, const char* site) {
        auto* p = static_cast<Vec*>(v);
        const size_t slots = structKindSlots(kind);
        if (p == nullptr) nativePanicAt("remove_at() index out of range", site);
        checkBounds(index, count(p, slots), "remove_at()", site);
        const size_t at = static_cast<size_t>(index) * slots;
        const int64_t* desc = descOf(v);
        const uint64_t out = copyOut(p->data() + at, desc, slots);
        releaseElement(desc, p->data() + at, slots);
        p->erase(p->begin() + static_cast<std::ptrdiff_t>(at),
                 p->begin() + static_cast<std::ptrdiff_t>(at + slots));
        return out;
    }
    static int32_t same(const uint64_t* a, uint64_t b, size_t slots) {
        const void* other = reinterpret_cast<const void*>(b);
        if (other == nullptr) return 0;
        return std::memcmp(a, other, slots * sizeof(uint64_t)) == 0 ? 1 : 0;
    }
    static int32_t contains(const void* v, int32_t kind, uint64_t value) {
        const auto* p = static_cast<const Vec*>(v);
        const size_t slots = structKindSlots(kind);
        const size_t n = count(p, slots);
        for (size_t i = 0; i < n; ++i) {
            if (same(p->data() + i * slots, value, slots) != 0) return 1;
        }
        return 0;
    }
    static int32_t indexOf(const void* v, int32_t kind, uint64_t value) {
        const auto* p = static_cast<const Vec*>(v);
        const size_t slots = structKindSlots(kind);
        const size_t n = count(p, slots);
        for (size_t i = 0; i < n; ++i) {
            if (same(p->data() + i * slots, value, slots) != 0) return static_cast<int32_t>(i);
        }
        return -1;
    }
    static void reverse(void* v, int32_t kind) {
        auto* p = static_cast<Vec*>(v);
        const size_t slots = structKindSlots(kind);
        const size_t n = count(p, slots);
        for (size_t i = 0; i + 1 < n - i; ++i) {
            uint64_t* left = p->data() + i * slots;
            uint64_t* right = p->data() + (n - 1 - i) * slots;
            for (size_t w = 0; w < slots; ++w) std::swap(left[w], right[w]);
        }
    }
    static void sort(void* v, int32_t kind) {
        auto* p = static_cast<Vec*>(v);
        const size_t slots = structKindSlots(kind);
        const size_t n = count(p, slots);
        std::vector<uint64_t> temp(slots);
        for (size_t i = 1; i < n; ++i) {
            std::memcpy(temp.data(), p->data() + i * slots, slots * sizeof(uint64_t));
            size_t j = i;
            while (j > 0 && std::memcmp(p->data() + (j - 1) * slots, temp.data(),
                                        slots * sizeof(uint64_t)) > 0) {
                std::memcpy(p->data() + j * slots, p->data() + (j - 1) * slots,
                            slots * sizeof(uint64_t));
                --j;
            }
            std::memcpy(p->data() + j * slots, temp.data(), slots * sizeof(uint64_t));
        }
    }
    static void resize(void* v, int32_t kind, int64_t wanted, uint64_t value, const char* site) {
        auto* p = static_cast<Vec*>(v);
        const size_t slots = structKindSlots(kind);
        if (wanted < 0) nativePanicAt("resize() with a negative length", site);
        const int64_t* desc = descOf(v);
        const size_t before = p->size();
        const size_t target = static_cast<size_t>(wanted) * slots;
        if (target < before) {
            for (size_t at = target; at + slots <= before; at += slots)
                releaseElement(desc, p->data() + at, slots);
            p->resize(target, 0);
            return;
        }
        p->resize(target, 0);
        for (size_t at = before; at + slots <= p->size(); at += slots) {
            if (at == before) {
                copyIn(p->data() + at, value, slots);
            } else {
                cloneIn(p->data() + at, p->data() + before, desc, slots);
            }
        }
    }
    // Drops every element and releases its fields.
    static void clear(void* v, int32_t kind) {
        auto* p = static_cast<Vec*>(v);
        if (p == nullptr) return;
        const size_t slots = structKindSlots(kind);
        const int64_t* desc = descOf(v);
        for (size_t at = 0; at + slots <= p->size(); at += slots)
            releaseElement(desc, p->data() + at, slots);
        p->clear();
    }
    // Replaces the element at `index`: the old fields are released and the slots
    // of `value` (a fresh block) are moved in.
    static void setAt(void* v, int32_t kind, int64_t index, uint64_t value, const char* site) {
        const size_t slots = structKindSlots(kind);
        uint64_t* element = at(v, kind, index, site);
        releaseElement(descOf(v), element, slots);
        copyIn(element, value, slots);
    }
};

// MKOD 1.0.6 stage 1b: the deep copy a value copy needs. Strings get their own
// buffer, arrays a copy of their elements, blocks a copy of their slots. The
// copy is owned by the store it becomes the content of.
extern "C" void* mk_nat_arr_clone_owned(const void* v, int32_t kind);

// MKOD 1.0.6 stage 3: a new `Weak<T>` handle for an `Rc<T>` control block. The
// control block counts the weak handles and stays alive until the last one is
// released, so `upgrade()` can answer `None` instead of reading freed memory.
//
// `owned` is for a handle that a runtime structure stores right away (the copy
// of an array element, of a struct field or of a block slot): it belongs to that
// structure and never joins the statement temp list. The handle the compiler
// makes for a binding or an element store stays a temporary of the statement, so
// a discarded copy is still released at the end of it.
void* weakHandleNew(void* control, bool owned = false) {
    if (control == nullptr) return nullptr;
    ObjHeader* ch = objHeader(control);
    if (ch->magic != kObjAlive) return nullptr;
    static const int64_t kWeakDesc[2] = {1, kSlotNone};
    void* wrapper = blockAlloc(8, kWeakDesc, owned);
    static_cast<uint64_t*>(wrapper)[0] = reinterpret_cast<uint64_t>(control);
    objHeader(wrapper)->kind = OBJ_WEAK;
    ++static_cast<uint64_t*>(control)[0];
    return wrapper;
}

void* cloneObject(void* object) {
    if (object == nullptr) return nullptr;
    ObjHeader* header = objHeader(object);
    if (header->magic != kObjAlive) return object;
    if ((header->flags & kObjFlagPinned) != 0) return object;
    // MKOD 1.0.6 stage 3: a copy of an `Rc<T>` handle is another strong handle to
    // the same control block, never a second control block. A copy of a `Weak<T>`
    // handle is another weak handle, so the weak count grows by one.
    if ((header->flags & kObjFlagRc) != 0) {
        ++header->refs;
        return object;
    }
    if (header->kind == OBJ_WEAK) {
        // MKOD 1.0.6 stage 3: the copy becomes the content of the structure the
        // runtime is building (an array element, a field, a block slot), so the
        // new handle belongs to it and never joins the temp list.
        return weakHandleNew(reinterpret_cast<void*>(static_cast<uint64_t*>(object)[0]), true);
    }
    switch (header->kind) {
        case OBJ_STR: return makeOwnedString(strRef(object));
        case OBJ_ARR: return mk_nat_arr_clone_owned(object, header->elemKind);
        case OBJ_RAW:
        default: return blockClone(object, header->desc);
    }
}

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
    void* raw = std::calloc(1, kObjHeaderSize + static_cast<size_t>(size));
    if (raw == nullptr) nativePanic("out of memory");
    auto* header = static_cast<ObjHeader*>(raw);
    header->magic = kObjAlive;
    header->kind = OBJ_RAW;
    header->flags = 0u;
    header->elemKind = 0;
    header->refs = 1;
    header->bytes = size;
    header->desc = nullptr;
    void* object = static_cast<char*>(raw) + kObjHeaderSize;
    noteObjectCreated(object, header, true);
    return object;
}

// ---------------------------------------------------------------------------
// MKOD 1.0.6 stage 1b: blocks with a slot descriptor.
//
// A block is a struct, an Option/Result, an enum with data, a closure, an
// interface box, a range or a closure environment. `desc` describes which of its
// slots hold heap objects, so the runtime can release the fields of a block
// without any type information: `mk_nat_block_clone` copies a value (cloning or
// retaining every owning slot), `mk_nat_struct_store` replaces a struct value
// that lives inline in an array element, and `releaseObject` walks the same
// descriptor when the block dies.
// ---------------------------------------------------------------------------
void* mk_nat_block_alloc(int64_t size, const int64_t* desc) { return blockAlloc(size, desc, false); }

void* mk_nat_block_alloc_owned(int64_t size, const int64_t* desc) {
    return blockAlloc(size, desc, true);
}

void* mk_nat_block_clone(const void* source, const int64_t* desc) {
    return blockClone(source, desc);
}

void mk_nat_retain(void* object) { retainObject(object); }

// Replaces the struct value stored at `target` (an array element or `self`) with
// a copy of `source`. With `releaseOld` the fields the target held are released
// first; the new fields are always copies, so the target never aliases `source`.
void mk_nat_struct_store(void* target, const void* source, const int64_t* desc, int32_t releaseOld) {
    if (target == nullptr || source == nullptr || target == source) return;
    const int64_t slots = desc == nullptr ? 0 : desc[0];
    auto* dst = static_cast<uint64_t*>(target);
    const auto* src = static_cast<const uint64_t*>(source);
    if (releaseOld) {
        for (int64_t i = 0; i < slots; ++i) {
            if (desc[1 + i] == kSlotNone) continue;
            releaseObject(reinterpret_cast<void*>(dst[i]));
        }
    }
    for (int64_t i = 0; i < slots; ++i) {
        const int64_t kind = desc == nullptr ? kSlotNone : desc[1 + i];
        if (kind == kSlotNone) {
            dst[i] = src[i];
            continue;
        }
        void* child = reinterpret_cast<void*>(src[i]);
        if (child == nullptr) {
            dst[i] = 0;
            continue;
        }
        if (kind == kSlotShare) {
            retainObject(child);
            dst[i] = src[i];
        } else {
            dst[i] = reinterpret_cast<uint64_t>(cloneObject(child));
        }
    }
}

void mk_nat_free(void* pointer) { releaseObject(pointer); }

// ---------------------------------------------------------------------------
// MKOD 1.0.6 stage 3: `Box<T>`, `Rc<T>` and `Weak<T>`.
//
// A `Box<T>` is an ordinary one-slot block: the compiler allocates it with
// `mk_nat_block_alloc` and the descriptor `{1, owning}`. An `Rc<T>` control block
// is a two-slot block `{weak count, value}` whose header carries `kObjFlagRc`;
// the header's `refs` field counts the strong handles, so `clone()` is one
// `retainObject` and a binding's `mk_nat_own_release` is one `releaseObject`.
// A `Weak<T>` handle is a one-slot `OBJ_WEAK` block pointing at that control
// block.
// ---------------------------------------------------------------------------
void* mk_nat_rc_new(uint64_t value, const int64_t* desc) {
    void* block = blockAlloc(16, desc, false);
    auto* words = static_cast<uint64_t*>(block);
    words[0] = 0;
    words[1] = value;
    ObjHeader* header = objHeader(block);
    header->flags |= kObjFlagRc;
    header->refs = 1;
    return block;
}

// A second strong handle: the same control block, one more owner.
void* mk_nat_rc_clone(void* handle) {
    retainObject(handle);
    return handle;
}

int64_t mk_nat_rc_strong_count(void* handle) {
    if (handle == nullptr) return 0;
    ObjHeader* header = objHeader(handle);
    if (header->magic != kObjAlive) return 0;
    return static_cast<int64_t>(header->refs);
}

int64_t mk_nat_rc_weak_count(void* handle) {
    if (handle == nullptr) return 0;
    ObjHeader* header = objHeader(handle);
    if (header->magic != kObjAlive) return 0;
    return static_cast<int64_t>(static_cast<uint64_t*>(handle)[0]);
}

// Replaces the value of an `Rc<T>`: the old one is released, the new one is
// stored (the compiler hands over a copy it already made for the store).
void mk_nat_rc_set_value(void* handle, uint64_t value, const int64_t* desc) {
    if (handle == nullptr) return;
    auto* words = static_cast<uint64_t*>(handle);
    if (desc != nullptr && desc[2] != kSlotNone) {
        releaseObject(reinterpret_cast<void*>(words[1]));
    }
    words[1] = value;
}

void mk_nat_box_set_value(void* block, uint64_t value, const int64_t* desc) {
    if (block == nullptr) return;
    auto* words = static_cast<uint64_t*>(block);
    if (desc != nullptr && desc[1] != kSlotNone) {
        releaseObject(reinterpret_cast<void*>(words[0]));
    }
    words[0] = value;
}

// A `Weak<T>` handle: one slot pointing at the control block, never a strong
// reference. The control block is kept alive until the last weak handle is gone.
void* mk_nat_rc_downgrade(void* handle) {
    if (handle == nullptr) return nullptr;
    ObjHeader* header = objHeader(handle);
    if (header->magic != kObjAlive) return nullptr;
    return weakHandleNew(handle);
}

// A copy of a `Weak<T>` handle is another weak handle to the same control block.
void* mk_nat_weak_clone(void* handle) {
    if (handle == nullptr) return nullptr;
    ObjHeader* header = objHeader(handle);
    if (header->magic != kObjAlive || header->kind != OBJ_WEAK) return nullptr;
    void* control = reinterpret_cast<void*>(static_cast<uint64_t*>(handle)[0]);
    return weakHandleNew(control);
}

// The strong handle again while one exists, or null when the value is gone.
void* mk_nat_weak_upgrade(void* handle) {
    if (handle == nullptr) return nullptr;
    ObjHeader* header = objHeader(handle);
    if (header->magic != kObjAlive || header->kind != OBJ_WEAK) return nullptr;
    void* control = reinterpret_cast<void*>(static_cast<uint64_t*>(handle)[0]);
    if (control == nullptr) return nullptr;
    ObjHeader* ch = objHeader(control);
    if (ch->magic != kObjAlive || ch->refs <= 0) return nullptr;
    ++ch->refs;
    return control;
}

int64_t mk_nat_weak_strong_count(void* handle) {
    if (handle == nullptr) return 0;
    ObjHeader* header = objHeader(handle);
    if (header->magic != kObjAlive || header->kind != OBJ_WEAK) return 0;
    void* control = reinterpret_cast<void*>(static_cast<uint64_t*>(handle)[0]);
    if (control == nullptr) return 0;
    ObjHeader* ch = objHeader(control);
    if (ch->magic != kObjAlive) return 0;
    return static_cast<int64_t>(ch->refs);
}

int64_t mk_nat_weak_weak_count(void* handle) {
    if (handle == nullptr) return 0;
    ObjHeader* header = objHeader(handle);
    if (header->magic != kObjAlive || header->kind != OBJ_WEAK) return 0;
    void* control = reinterpret_cast<void*>(static_cast<uint64_t*>(handle)[0]);
    if (control == nullptr) return 0;
    ObjHeader* ch = objHeader(control);
    if (ch->magic != kObjAlive) return 0;
    return static_cast<int64_t>(static_cast<uint64_t*>(control)[0]);
}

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
// String literals are pinned: the object is shared by the whole process (the
// generated code caches it in a .data slot) and must never be released.
void* mk_nat_str_lit(const char* text) {
    static std::mutex lock;
    static std::unordered_map<const char*, std::string*> cache;
    std::lock_guard<std::mutex> guard(lock);
    auto found = cache.find(text);
    if (found != cache.end()) return found->second;
    std::string* value = makePinnedString(text);
    cache[text] = value;
    return value;
}

// MKOD 1.0.2: fast per-literal cache used by the native backend. `slot` is an
// 8-byte zero-initialised cell in the executable's .data section; the first
// evaluation in the process allocates the shared literal object and every
// later one is a plain load in generated code.
void* mk_nat_str_lit_slot(const char* text, void** slot) {
    if (slot == nullptr) return makePinnedString(text);
    void* existing = *slot;
    if (existing != nullptr) return existing;
    std::string* created = makePinnedString(text);
    void* won = InterlockedCompareExchangePointer(slot, created, nullptr);
    return won != nullptr ? won : static_cast<void*>(created);
}

// Same as mk_nat_str_lit_slot, but the literal is passed with an explicit byte
// length so a string containing `\0` keeps everything after the NUL.
void* mk_nat_str_lit_slot_n(const char* text, int64_t length, void** slot) {
    if (text == nullptr || length < 0) length = 0;
    std::string value(text == nullptr ? "" : text, static_cast<size_t>(length));
    if (slot == nullptr) return makePinnedString(value);
    void* existing = *slot;
    if (existing != nullptr) return existing;
    std::string* created = makePinnedString(value);
    void* won = InterlockedCompareExchangePointer(slot, created, nullptr);
    return won != nullptr ? won : static_cast<void*>(created);
}

void* mk_nat_str_new() { return makeString(); }

void mk_nat_str_append(void* target, const void* source) {
    if (target == nullptr) return;
    strMut(target).append(strRef(source));
}

void mk_nat_str_append_cstr(void* target, const char* text, int64_t length) {
    if (target == nullptr || text == nullptr || length <= 0) return;
    strMut(target).append(text, static_cast<size_t>(length));
}

void mk_nat_str_append_i64(void* target, int64_t value) {
    if (target == nullptr) return;
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    strMut(target).append(buffer, static_cast<size_t>(result.ptr - buffer));
}

void mk_nat_str_append_u64(void* target, uint64_t value) {
    if (target == nullptr) return;
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    strMut(target).append(buffer, static_cast<size_t>(result.ptr - buffer));
}

void mk_nat_str_append_f64_bits(void* target, uint64_t bits) {
    if (target == nullptr) return;
    double value = 0.0;
    std::memcpy(&value, &bits, 8);
    strMut(target).append(formatF64(value));
}

void mk_nat_str_append_f32_bits(void* target, uint64_t bits) {
    if (target == nullptr) return;
    const uint32_t low = static_cast<uint32_t>(bits);
    float value = 0.0f;
    std::memcpy(&value, &low, 4);
    strMut(target).append(formatF64(static_cast<double>(value)));
}

void mk_nat_str_append_bool(void* target, int32_t value) {
    if (target == nullptr) return;
    strMut(target).append(value != 0 ? "true" : "false");
}

void mk_nat_str_append_char(void* target, int32_t value) {
    if (target == nullptr) return;
    strMut(target).push_back(static_cast<char>(value & 0xFF));
}

[[noreturn]] void mk_nat_panic_array_bounds(const char* site) {
    nativePanicAt("array index out of range", site);
}

[[noreturn]] void mk_nat_panic_string_bounds(const char* site) {
    nativePanicAt("string index out of range", site);
}

void* mk_nat_str_clone(const void* value) { return makeOwnedString(strRef(value)); }

// MKOD 1.0.4: release a string object the code generator knows is dead. Since
// 1.0.6 the release goes through the object header, so a pinned literal, a
// foreign pointer or an already released object is ignored instead of being
// freed twice. A `ptr u8` taken earlier with mk_nat_cstr()/`s as ptr u8` points
// into that buffer and must not be used afterwards, so the code generator never
// releases a binding that handed out such a pointer.
void mk_nat_str_release(void* handle) { releaseObject(handle); }

// ---------------------------------------------------------------------------
// MKOD 1.0.6: temporary objects and binding release.
//
// The code generator brackets every statement that can allocate with
// mk_nat_temp_mark / mk_nat_temp_release. Objects created in between are on the
// temp list; `mk_nat_temp_keep` takes one off it again when the value becomes
// the content of a binding, a struct field or an array element, and the
// statement end releases whatever is left. Bindings are released with
// mk_nat_own_release when their scope ends.
// ---------------------------------------------------------------------------
int64_t mk_nat_temp_mark() { return static_cast<int64_t>(ownState().temps.size()); }

void mk_nat_temp_release(int64_t mark) {
    OwnState& state = ownState();
    if (mark < 0) mark = 0;
    while (static_cast<int64_t>(state.temps.size()) > mark) {
        void* object = state.temps.back();
        state.temps.pop_back();
        releaseObject(object);
    }
}

// MKOD 1.0.6: a user function returns a fresh object to its caller. The object
// left the callee's temp list, so the calling statement puts it back on its own
// list: the value is released at the end of the statement unless the binding,
// field or element it became took it off again (`mk_nat_temp_keep`). Pinned
// literals and objects already on the list are left alone, which makes the call
// safe for every value the calling statement already tracks.
void mk_nat_temp_track(void* pointer) {
    if (pointer == nullptr) return;
    ObjHeader* header = objHeader(pointer);
    if (header->magic != kObjAlive) return;
    if ((header->flags & kObjFlagPinned) != 0) return;
    OwnState& state = ownState();
    for (size_t i = state.temps.size(); i > 0; --i) {
        if (state.temps[i - 1] == pointer) return;
    }
    state.temps.push_back(pointer);
    if (state.temps.size() > state.peakTemps) state.peakTemps = state.temps.size();
}

void mk_nat_temp_keep(void* pointer) {
    if (pointer == nullptr) return;
    OwnState& state = ownState();
    for (size_t i = state.temps.size(); i > 0; --i) {
        if (state.temps[i - 1] == pointer) {
            state.temps[i - 1] = state.temps.back();
            state.temps.pop_back();
            return;
        }
    }
}

void mk_nat_own_release(void* pointer) { releaseObject(pointer); }

// `markk run --memory-report` sets MKOD_MEMORY_REPORT=1 for the program; the
// entry code of every native program calls this once before it exits.
void mk_nat_mem_report(int32_t force) {
    if (force == 0) {
        wchar_t value[8];
        const DWORD length = GetEnvironmentVariableW(L"MKOD_MEMORY_REPORT", value, 8);
        if (length == 0 || length >= 8) return;
        if (value[0] == L'0' || value[0] == L'\0') return;
    }
    OwnState& state = ownState();
    PROCESS_MEMORY_COUNTERS counters;
    std::memset(&counters, 0, sizeof(counters));
    counters.cb = sizeof(counters);
    unsigned long long peakWorkingSet = 0;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)) != 0) {
        peakWorkingSet = static_cast<unsigned long long>(counters.PeakWorkingSetSize);
    }
    std::fprintf(stderr, "MKOD memory report:\n");
    std::fprintf(stderr, "  allocations: %lld objects, %lld bytes\n",
                 static_cast<long long>(state.allocObjects),
                 static_cast<long long>(state.allocBytes));
    std::fprintf(stderr, "  releases:    %lld objects, %lld bytes\n",
                 static_cast<long long>(state.freeObjects),
                 static_cast<long long>(state.freeBytes));
    std::fprintf(stderr, "  unfreed:     %lld objects, %lld bytes\n",
                 static_cast<long long>(state.liveObjects),
                 static_cast<long long>(state.liveBytes));
    std::fprintf(stderr, "  peak live:   %lld objects, %lld bytes\n",
                 static_cast<long long>(state.peakObjects),
                 static_cast<long long>(state.peakBytes));
    std::fprintf(stderr, "  peak temps:  %lld\n", static_cast<long long>(state.peakTemps));
    std::fprintf(stderr, "  peak working set: %llu bytes\n", peakWorkingSet);
    std::fflush(stderr);
}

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
    const std::string& sa = strRef(a);
    const std::string& sb = strRef(b);
    std::string* out = makeString();
    out->reserve(sa.size() + sb.size());
    out->append(sa);
    out->append(sb);
    return out;
}

void* mk_nat_str_sub(const void* value, int32_t from, int32_t count) {
    const std::string& s = strRef(value);
    if (from < 0) from = 0;
    if (from > static_cast<int32_t>(s.size())) from = static_cast<int32_t>(s.size());
    if (count < 0) count = 0;
    return makeString(s.substr(static_cast<size_t>(from), static_cast<size_t>(count)));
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
    if (a.empty()) return makeString(s);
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
    return makeString(std::move(out));
}

void* mk_nat_str_trim(const void* value) {
    const std::string& s = strRef(value);
    size_t begin = 0;
    size_t end = s.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(s[begin])) != 0) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1])) != 0) --end;
    return makeString(s.substr(begin, end - begin));
}

void* mk_nat_str_upper(const void* value) {
    std::string out = strRef(value);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return makeString(std::move(out));
}

void* mk_nat_str_lower(const void* value) {
    std::string out = strRef(value);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return makeString(std::move(out));
}

void* mk_nat_str_repeat(const void* value, int32_t count) {
    std::string out;
    const std::string& s = strRef(value);
    for (int32_t i = 0; i < count; ++i) out += s;
    return makeString(std::move(out));
}

int32_t mk_nat_str_char_at_at(const void* value, int32_t index, const char* site) {
    const std::string& s = strRef(value);
    checkBounds(index, s.size(), "string", site);
    return static_cast<int32_t>(static_cast<int8_t>(s[static_cast<size_t>(index)]));
}

int32_t mk_nat_str_char_at(const void* value, int32_t index) {
    return mk_nat_str_char_at_at(value, index, nullptr);
}

void mk_nat_str_set_char_at(void* value, int32_t index, int32_t ch, const char* site) {
    std::string& s = strMut(value);
    checkBounds(index, s.size(), "string", site);
    s[static_cast<size_t>(index)] = static_cast<char>(ch & 0xFF);
}

void mk_nat_str_set_char(void* value, int32_t index, int32_t ch) {
    mk_nat_str_set_char_at(value, index, ch, nullptr);
}

void* mk_nat_str_char_addr_at(void* value, int32_t index, const char* site) {
    std::string& s = strMut(value);
    checkBounds(index, s.size(), "string", site);
    return static_cast<void*>(&s[static_cast<size_t>(index)]);
}

void* mk_nat_str_char_addr(void* value, int32_t index) {
    return mk_nat_str_char_addr_at(value, index, nullptr);
}

void* mk_nat_str_split(const void* value, const void* separator) {
    auto* out = newArrayObject<std::vector<std::string>>(K_STR);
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
    auto* out = newArrayObject<std::vector<std::string>>(K_STR);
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

void* mk_nat_str_from_i64(int64_t value) { return makeString(formatInt64(value)); }
void* mk_nat_str_from_u64(uint64_t value) { return makeString(formatUint64(value)); }

void* mk_nat_str_from_f64_bits(uint64_t bits) {
    double value = 0.0;
    std::memcpy(&value, &bits, 8);
    return makeString(formatF64(value));
}

void* mk_nat_str_from_f32_bits(uint64_t bits) {
    const uint32_t low = static_cast<uint32_t>(bits);
    float value = 0.0f;
    std::memcpy(&value, &low, 4);
    return makeString(formatF64(static_cast<double>(value)));
}

void* mk_nat_str_from_bool(int32_t value) {
    return makeString(value != 0 ? "true" : "false");
}

void* mk_nat_str_from_char(int32_t value) {
    return makeString(std::string(1, static_cast<char>(value & 0xFF)));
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
        case K_OBJ: { using Elem = uint64_t; return expr; }                                                 \
        default: { using Elem = uint8_t; return expr; }                                                     \
    }

void* mk_nat_arr_new(int32_t kind) {
    MK_DISPATCH(kind, newArrayObject<std::vector<Elem>>(kind));
}

// MKOD 1.0.6 stage 1b: an array of struct values carries the descriptor of the
// element struct, so the owning fields of an element can be released.
void* mk_nat_arr_new_desc(int32_t kind, const int64_t* desc) {
    return newArrayObject<std::vector<uint64_t>>(kind, desc);
}

static void* cloneArrayImpl(const void* v, int32_t kind, bool owned) {
    if (kind == K_STR) {
        const auto* p = static_cast<const std::vector<std::string>*>(v);
        auto* out = newArrayObject<std::vector<std::string>>(K_STR, nullptr, owned);
        if (p != nullptr) *out = *p;
        return out;
    }
    if (kind == K_OBJ) {
        const auto* p = static_cast<const std::vector<uint64_t>*>(v);
        auto* out = newArrayObject<std::vector<uint64_t>>(K_OBJ, nullptr, owned);
        if (p != nullptr) {
            out->reserve(p->size());
            for (uint64_t slot : *p) {
                out->push_back(reinterpret_cast<uint64_t>(cloneObject(reinterpret_cast<void*>(slot))));
            }
        }
        return out;
    }
    if (isStructKind(kind)) {
        const auto* p = static_cast<const std::vector<uint64_t>*>(v);
        const int64_t* desc = v == nullptr ? nullptr : StructVecOps::descOf(v);
        auto* out = newArrayObject<std::vector<uint64_t>>(kind, desc, owned);
        if (p != nullptr) {
            *out = *p;
            const size_t slots = structKindSlots(kind);
            for (size_t at = 0; at + slots <= out->size(); at += slots) {
                std::vector<uint64_t> copy(out->begin() + static_cast<std::ptrdiff_t>(at),
                                           out->begin() + static_cast<std::ptrdiff_t>(at + slots));
                StructVecOps::cloneIn(out->data() + at, copy.data(), desc, slots);
            }
        }
        return out;
    }
    MK_DISPATCH(kind, Ops<Elem>::clone(v, owned));
}

void* mk_nat_arr_clone(const void* v, int32_t kind) { return cloneArrayImpl(v, kind, false); }

// MKOD 1.0.6 stage 1b: the copy of an array that becomes the content of a
// struct field or an owned element - it is owned from the start.
void* mk_nat_arr_clone_owned(const void* v, int32_t kind) {
    return cloneArrayImpl(v, kind, true);
}

int32_t mk_nat_arr_len(const void* v, int32_t kind) {
    if (kind == K_STR) return static_cast<int32_t>(StrVecOps::len(v));
    if (isStructKind(kind)) return static_cast<int32_t>(StructVecOps::len(v, kind));
    MK_DISPATCH(kind, static_cast<int32_t>(Ops<Elem>::len(v)));
}

uint64_t mk_nat_arr_get_at(const void* v, int32_t kind, int32_t index, const char* site) {
    if (kind == K_STR) return reinterpret_cast<uint64_t>(&StrVecOps::at(v, index, site));
    if (isStructKind(kind)) {
        return reinterpret_cast<uint64_t>(StructVecOps::at(const_cast<void*>(v), kind, index, site));
    }
    MK_DISPATCH(kind, Ops<Elem>::get(v, index, site));
}

uint64_t mk_nat_arr_get(const void* v, int32_t kind, int32_t index) {
    return mk_nat_arr_get_at(v, kind, index, nullptr);
}

void mk_nat_arr_set_at(void* v, int32_t kind, int32_t index, uint64_t value, const char* site) {
    if (isStructKind(kind)) {
        StructVecOps::setAt(v, kind, index, value, site);
        return;
    }
    if (kind == K_OBJ) {
        auto* p = static_cast<std::vector<uint64_t>*>(v);
        if (p == nullptr) nativePanicAt("array index out of range", site);
        checkBounds(index, p->size(), "array", site);
        releaseObject(reinterpret_cast<void*>((*p)[static_cast<size_t>(index)]));
        (*p)[static_cast<size_t>(index)] = value;
        return;
    }
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p == nullptr) nativePanicAt("array index out of range", site);
        checkBounds(index, p->size(), "array", site);
        (*p)[static_cast<size_t>(index)] = strRef(reinterpret_cast<const void*>(value));
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::set(v, index, value, site));
}

void mk_nat_arr_set(void* v, int32_t kind, int32_t index, uint64_t value) {
    mk_nat_arr_set_at(v, kind, index, value, nullptr);
}

void mk_nat_arr_push(void* v, int32_t kind, uint64_t value) {
    if (isStructKind(kind)) {
        StructVecOps::push(v, kind, value);
        return;
    }
    if (kind == K_STR) {
        static_cast<std::vector<std::string>*>(v)->push_back(
            strRef(reinterpret_cast<const void*>(value)));
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::push(v, value));
}

uint64_t mk_nat_arr_pop_at(void* v, int32_t kind, const char* site) {
    if (isStructKind(kind)) return StructVecOps::pop(v, kind, site);
    if (kind == K_OBJ) {
        auto* p = static_cast<std::vector<uint64_t>*>(v);
        if (p == nullptr || p->empty()) nativePanicAt("pop() on an empty array", site);
        const uint64_t slot = p->back();
        p->pop_back();
        void* copy = cloneObject(reinterpret_cast<void*>(slot));
        releaseObject(reinterpret_cast<void*>(slot));
        trackTemp(copy);
        return reinterpret_cast<uint64_t>(copy);
    }
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p == nullptr || p->empty()) nativePanicAt("pop() on an empty array", site);
        std::string* out = makeString(std::move(p->back()));
        p->pop_back();
        return reinterpret_cast<uint64_t>(out);
    }
    MK_DISPATCH(kind, Ops<Elem>::pop(v, site));
}

uint64_t mk_nat_arr_pop(void* v, int32_t kind) {
    return mk_nat_arr_pop_at(v, kind, nullptr);
}

uint64_t mk_nat_arr_first_at(const void* v, int32_t kind, const char* site) {
    if (isStructKind(kind)) return StructVecOps::first(v, kind, site);
    if (kind == K_STR) {
        return reinterpret_cast<uint64_t>(makeString(StrVecOps::at(v, 0, site)));
    }
    MK_DISPATCH(kind, Ops<Elem>::first(v, site));
}

uint64_t mk_nat_arr_first(const void* v, int32_t kind) {
    return mk_nat_arr_first_at(v, kind, nullptr);
}

uint64_t mk_nat_arr_last_at(const void* v, int32_t kind, const char* site) {
    if (isStructKind(kind)) return StructVecOps::last(v, kind, site);
    if (kind == K_STR) {
        const auto* p = static_cast<const std::vector<std::string>*>(v);
        if (p == nullptr || p->empty()) nativePanicAt("last() on an empty array", site);
        return reinterpret_cast<uint64_t>(makeString(p->back()));
    }
    MK_DISPATCH(kind, Ops<Elem>::last(v, site));
}

uint64_t mk_nat_arr_last(const void* v, int32_t kind) {
    return mk_nat_arr_last_at(v, kind, nullptr);
}

void mk_nat_arr_clear(void* v, int32_t kind) {
    if (isStructKind(kind)) {
        StructVecOps::clear(v, kind);
        return;
    }
    if (kind == K_OBJ) {
        auto* p = static_cast<std::vector<uint64_t>*>(v);
        if (p == nullptr) return;
        for (uint64_t slot : *p) releaseObject(reinterpret_cast<void*>(slot));
        p->clear();
        return;
    }
    if (kind == K_STR) {
        static_cast<std::vector<std::string>*>(v)->clear();
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::clear(v));
}

void mk_nat_arr_insert_at(void* v, int32_t kind, int32_t index, uint64_t value, const char* site) {
    if (isStructKind(kind)) {
        StructVecOps::insert(v, kind, index, value, site);
        return;
    }
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p == nullptr || index < 0 || static_cast<size_t>(index) > p->size()) {
            nativePanicAt("insert() index out of range", site);
        }
        p->insert(p->begin() + index, strRef(reinterpret_cast<const void*>(value)));
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::insert(v, index, value, site));
}

void mk_nat_arr_insert(void* v, int32_t kind, int32_t index, uint64_t value) {
    mk_nat_arr_insert_at(v, kind, index, value, nullptr);
}

uint64_t mk_nat_arr_remove_at_at(void* v, int32_t kind, int32_t index, const char* site) {
    if (isStructKind(kind)) return StructVecOps::removeAt(v, kind, index, site);
    if (kind == K_OBJ) {
        auto* p = static_cast<std::vector<uint64_t>*>(v);
        if (p == nullptr) nativePanicAt("remove_at() index out of range", site);
        checkBounds(index, p->size(), "remove_at()", site);
        const uint64_t slot = (*p)[static_cast<size_t>(index)];
        p->erase(p->begin() + index);
        void* copy = cloneObject(reinterpret_cast<void*>(slot));
        releaseObject(reinterpret_cast<void*>(slot));
        trackTemp(copy);
        return reinterpret_cast<uint64_t>(copy);
    }
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p == nullptr) nativePanicAt("remove_at() index out of range", site);
        checkBounds(index, p->size(), "remove_at()", site);
        std::string* out = makeString((*p)[static_cast<size_t>(index)]);
        p->erase(p->begin() + index);
        return reinterpret_cast<uint64_t>(out);
    }
    MK_DISPATCH(kind, Ops<Elem>::removeAt(v, index, site));
}

uint64_t mk_nat_arr_remove_at(void* v, int32_t kind, int32_t index) {
    return mk_nat_arr_remove_at_at(v, kind, index, nullptr);
}

int32_t mk_nat_arr_contains(const void* v, int32_t kind, uint64_t value) {
    if (isStructKind(kind)) return StructVecOps::contains(v, kind, value);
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
    if (isStructKind(kind)) return StructVecOps::indexOf(v, kind, value);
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
    if (isStructKind(kind)) {
        StructVecOps::reverse(v, kind);
        return;
    }
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p != nullptr) std::reverse(p->begin(), p->end());
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::reverse(v));
}

void mk_nat_arr_sort(void* v, int32_t kind) {
    if (isStructKind(kind)) {
        StructVecOps::sort(v, kind);
        return;
    }
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p != nullptr) std::sort(p->begin(), p->end());
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::sort(v));
}

void* mk_nat_arr_slice(const void* v, int32_t kind, int32_t from, int32_t to) {
    if (isStructKind(kind)) {
        const auto* p = static_cast<const std::vector<uint64_t>*>(v);
        const int64_t* desc = v == nullptr ? nullptr : StructVecOps::descOf(v);
        auto* out = newArrayObject<std::vector<uint64_t>>(kind, desc);
        const size_t slots = structKindSlots(kind);
        if (p == nullptr) return out;
        const int64_t n = static_cast<int64_t>(StructVecOps::count(p, slots));
        const int64_t begin = from < 0 ? 0 : (from > n ? n : from);
        const int64_t end = to > n ? n : (to < begin ? begin : to);
        out->assign(p->begin() + begin * static_cast<int64_t>(slots),
                    p->begin() + end * static_cast<int64_t>(slots));
        // The slice owns its own copy of every element's fields.
        for (size_t at = 0; at + slots <= out->size(); at += slots) {
            std::vector<uint64_t> copy(out->begin() + static_cast<std::ptrdiff_t>(at),
                                       out->begin() + static_cast<std::ptrdiff_t>(at + slots));
            StructVecOps::cloneIn(out->data() + at, copy.data(), desc, slots);
        }
        return out;
    }
    if (kind == K_OBJ) {
        const auto* p = static_cast<const std::vector<uint64_t>*>(v);
        auto* out = newArrayObject<std::vector<uint64_t>>(K_OBJ);
        if (p == nullptr) return out;
        const int64_t n = static_cast<int64_t>(p->size());
        const int64_t begin = from < 0 ? 0 : (from > n ? n : from);
        const int64_t end = to > n ? n : (to < begin ? begin : to);
        for (int64_t i = begin; i < end; ++i) {
            void* element = reinterpret_cast<void*>((*p)[static_cast<size_t>(i)]);
            out->push_back(reinterpret_cast<uint64_t>(cloneObject(element)));
        }
        return out;
    }
    if (kind == K_STR) {
        const auto* p = static_cast<const std::vector<std::string>*>(v);
        auto* out = newArrayObject<std::vector<std::string>>(K_STR);
        if (p == nullptr) return out;
        int64_t begin = from < 0 ? 0 : from;
        int64_t end = to > static_cast<int64_t>(p->size()) ? static_cast<int64_t>(p->size()) : to;
        if (end < begin) end = begin;
        out->assign(p->begin() + begin, p->begin() + end);
        return out;
    }
    MK_DISPATCH(kind, Ops<Elem>::slice(v, from, to));
}

void mk_nat_arr_resize_at(void* v, int32_t kind, int32_t count, uint64_t value, const char* site) {
    if (isStructKind(kind)) {
        if (v == nullptr) nativePanicAt("resize() on a null array", site);
        StructVecOps::resize(v, kind, count, value, site);
        return;
    }
    if (kind == K_OBJ) {
        auto* p = static_cast<std::vector<uint64_t>*>(v);
        if (p == nullptr) nativePanicAt("resize() on a null array", site);
        if (count < 0) nativePanicAt("resize() with a negative length", site);
        const size_t wanted = static_cast<size_t>(count);
        if (wanted < p->size()) {
            for (size_t i = wanted; i < p->size(); ++i)
                releaseObject(reinterpret_cast<void*>((*p)[i]));
            p->resize(wanted);
            return;
        }
        const size_t before = p->size();
        for (size_t i = before; i < wanted; ++i) {
            if (i == before) {
                p->push_back(value);   // the first new element takes the value
            } else {
                p->push_back(reinterpret_cast<uint64_t>(
                    cloneObject(reinterpret_cast<void*>(value))));
            }
        }
        return;
    }
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p == nullptr) nativePanicAt("resize() on a null array", site);
        if (count < 0) nativePanicAt("resize() with a negative length", site);
        p->resize(static_cast<size_t>(count), strRef(reinterpret_cast<const void*>(value)));
        return;
    }
    MK_DISPATCH(kind, Ops<Elem>::resize(v, count, value, site));
}

void mk_nat_arr_resize(void* v, int32_t kind, int32_t count, uint64_t value) {
    mk_nat_arr_resize_at(v, kind, count, value, nullptr);
}

void* mk_nat_arr_data(void* v, int32_t kind) {
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        return (p == nullptr || p->empty()) ? nullptr : static_cast<void*>(p->data());
    }
    if (isStructKind(kind)) {
        // The elements are inline: the address of the first field word of the
        // first element is a real `ptr Struct` (the MSVC backend's vector data).
        auto* p = static_cast<std::vector<uint64_t>*>(v);
        return (p == nullptr || p->empty()) ? nullptr : static_cast<void*>(p->data());
    }
    MK_DISPATCH(kind, Ops<Elem>::data(v));
}

void* mk_nat_arr_elem_addr_at(void* v, int32_t kind, int32_t index, const char* site) {
    if (isStructKind(kind)) return StructVecOps::at(v, kind, index, site);
    if (kind == K_STR) {
        auto* p = static_cast<std::vector<std::string>*>(v);
        if (p == nullptr) nativePanicAt("array index out of range", site);
        checkBounds(index, p->size(), "array", site);
        return static_cast<void*>(&(*p)[static_cast<size_t>(index)]);
    }
    MK_DISPATCH(kind, Ops<Elem>::elemAddr(v, index, site));
}

void* mk_nat_arr_elem_addr(void* v, int32_t kind, int32_t index) {
    return mk_nat_arr_elem_addr_at(v, kind, index, nullptr);
}

void* mk_nat_arr_join(const void* v, const void* separator) {
    const auto* p = static_cast<const std::vector<std::string>*>(v);
    auto* out = makeString();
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








