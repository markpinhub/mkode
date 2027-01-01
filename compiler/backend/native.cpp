// native.cpp - MKOD 1.0.1 native x64 backend (PE32+ writer + full language codegen).
//
// This backend lowers the complete MKOD language (scalars, floats, strings,
// arrays, structs/classes, enums, match, function values, pointers, globals,
// all standard library modules) directly to x64 machine code and writes a
// PE32+ executable without invoking an external toolchain.
//
// Value representation:
//   - scalars (i8..u64, bool, char, enum, ptr, function value): 64-bit canonical
//     value in a slot / rax (signed values sign-extended, unsigned zero-extended)
//   - f32/f64: raw IEEE bits in the low 32/64 bits of the same 64-bit value
//   - str: pointer to a heap std::string object (runtime helpers + existing C ABI)
//   - [T]: pointer to a real std::vector<T> object (existing runtime C ABI)
//   - struct/class: pointer to a heap block of fields*8 bytes (each field slot is
//     8 bytes; nested structs/strings/arrays are pointers)
//
// All internal functions use the Windows x64 ABI (GPR/XMM argument registers,
// 32-byte shadow space, stack arguments at [rsp+32]) so function values can be
// passed to the runtime callbacks (threads, GUI, graphics) unchanged.
#include "native.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mkod {
namespace {

#ifndef MKOD_VERSION
#define MKOD_VERSION "1.0.5"
#endif

void appendU16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
}
void appendU32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 24) & 0xFF));
}
void appendU64(std::vector<uint8_t>& out, uint64_t value) {
    appendU32(out, static_cast<uint32_t>(value & 0xFFFFFFFFu));
    appendU32(out, static_cast<uint32_t>(value >> 32));
}
void putU16(std::vector<uint8_t>& out, size_t offset, uint16_t value) {
    out[offset] = static_cast<uint8_t>(value & 0xFF);
    out[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
}
void putU32(std::vector<uint8_t>& out, size_t offset, uint32_t value) {
    out[offset] = static_cast<uint8_t>(value & 0xFF);
    out[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    out[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    out[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFF);
}
uint32_t alignUp(uint32_t value, uint32_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}
std::string lowerText(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

// ---------------------------------------------------------------------------
// PE resources (MKOD 1.0.2): VS_VERSIONINFO, embedded manifest, optional icon.
// ---------------------------------------------------------------------------
struct ResEntry {
    uint32_t typeId = 0;
    uint32_t nameId = 0;
    std::vector<uint8_t> data;
};

constexpr uint32_t RT_ICON_ID = 3;
constexpr uint32_t RT_GROUP_ICON_ID = 14;
constexpr uint32_t RT_VERSION_ID = 16;
constexpr uint32_t RT_MANIFEST_ID = 24;

void appendUtf16(std::vector<uint8_t>& out, const std::string& text, bool withNul) {
    // UTF-8 -> UTF-16LE (BMP only; astral code points become '?').
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        uint32_t cp = 0;
        size_t extra = 0;
        if (c < 0x80) { cp = c; extra = 0; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        else { cp = '?'; extra = 0; }
        if (i + extra >= text.size() && extra != 0) { cp = '?'; extra = 0; }
        for (size_t k = 0; k < extra; ++k) {
            cp = (cp << 6) | (static_cast<unsigned char>(text[i + 1 + k]) & 0x3F);
        }
        i += extra + 1;
        if (cp > 0xFFFF) {
            appendU16(out, 0x003F);
            continue;
        }
        appendU16(out, static_cast<uint16_t>(cp));
    }
    if (withNul) appendU16(out, 0);
}

void padTo4(std::vector<uint8_t>& out) {
    while ((out.size() % 4) != 0) out.push_back(0);
}

// One VS_VERSIONINFO block: header, UTF-16 key, optional value, children.
std::vector<uint8_t> verBlock(const std::string& key, uint16_t valueLength, uint16_t type,
                              const std::vector<uint8_t>& value,
                              const std::vector<uint8_t>& children) {
    std::vector<uint8_t> out;
    appendU16(out, 0);  // wLength, patched below
    appendU16(out, valueLength);
    appendU16(out, type);
    appendUtf16(out, key, true);
    padTo4(out);
    out.insert(out.end(), value.begin(), value.end());
    if (!value.empty()) padTo4(out);
    out.insert(out.end(), children.begin(), children.end());
    padTo4(out);
    putU16(out, 0, static_cast<uint16_t>(out.size()));
    return out;
}

std::vector<uint8_t> verString(const std::string& key, const std::string& value) {
    std::vector<uint8_t> bytes;
    appendUtf16(bytes, value, true);
    // wValueLength counts UTF-16 code units (including the terminator), not bytes.
    const uint16_t words = static_cast<uint16_t>(bytes.size() / 2);
    return verBlock(key, words, 1, bytes, {});
}

struct FileVersionParts {
    uint16_t major = 0;
    uint16_t minor = 0;
    uint16_t build = 0;
    uint16_t revision = 0;
};

FileVersionParts parseFileVersion(const std::string& text) {
    FileVersionParts parts;
    unsigned long long values[4] = {0, 0, 0, 0};
    size_t index = 0;
    size_t start = 0;
    while (index < 4 && start <= text.size()) {
        const size_t dot = text.find('.', start);
        const std::string piece =
            text.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (piece.empty()) break;
        char* end = nullptr;
        const unsigned long long v = std::strtoull(piece.c_str(), &end, 10);
        if (end == nullptr || *end != '\0') break;
        values[index++] = v;
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    parts.major = static_cast<uint16_t>(values[0] & 0xFFFF);
    parts.minor = static_cast<uint16_t>(values[1] & 0xFFFF);
    parts.build = static_cast<uint16_t>(values[2] & 0xFFFF);
    parts.revision = static_cast<uint16_t>(values[3] & 0xFFFF);
    return parts;
}

std::vector<uint8_t> buildVersionInfo(const NativeOptions& options, const std::string& exeName) {
    const std::string product = options.productName.empty() ? std::string("MKOD") : options.productName;
    const std::string company = options.company.empty() ? std::string("MKOD") : options.company;
    const std::string description = options.description.empty() ? product : options.description;
    const std::string versionText =
        options.fileVersion.empty() ? std::string(MKOD_VERSION) : options.fileVersion;
    const FileVersionParts parts = parseFileVersion(versionText);
    const std::string dottedVersion = std::to_string(parts.major) + "." +
                                      std::to_string(parts.minor) + "." +
                                      std::to_string(parts.build) + "." +
                                      std::to_string(parts.revision);

    // VS_FIXEDFILEINFO (52 bytes)
    std::vector<uint8_t> fixed;
    appendU32(fixed, 0xFEEF04BDu);  // dwSignature
    appendU32(fixed, 0x00010000u);  // dwStrucVersion
    appendU32(fixed, (static_cast<uint32_t>(parts.major) << 16) | parts.minor);
    appendU32(fixed, (static_cast<uint32_t>(parts.build) << 16) | parts.revision);
    appendU32(fixed, (static_cast<uint32_t>(parts.major) << 16) | parts.minor);
    appendU32(fixed, (static_cast<uint32_t>(parts.build) << 16) | parts.revision);
    appendU32(fixed, 0x3Fu);    // dwFileFlagsMask
    appendU32(fixed, 0u);       // dwFileFlags
    appendU32(fixed, 0x40004u); // dwFileOS: VOS_NT_WINDOWS32
    appendU32(fixed, 1u);       // dwFileType: VFT_APP
    appendU32(fixed, 0u);       // dwFileSubtype
    appendU32(fixed, 0u);       // dwFileDateMS
    appendU32(fixed, 0u);       // dwFileDateLS

    std::vector<uint8_t> strings;
    const std::pair<const char*, std::string> fields[] = {
        {"CompanyName", company},
        {"FileDescription", description},
        {"FileVersion", dottedVersion},
        {"InternalName", exeName},
        {"OriginalFilename", exeName},
        {"ProductName", product},
        {"ProductVersion", dottedVersion},
    };
    for (const auto& field : fields) {
        const std::vector<uint8_t> child = verString(field.first, field.second);
        strings.insert(strings.end(), child.begin(), child.end());
    }
    const std::vector<uint8_t> table = verBlock("040904b0", 0, 1, {}, strings);
    const std::vector<uint8_t> stringInfo = verBlock("StringFileInfo", 0, 1, {}, table);

    std::vector<uint8_t> translation;
    appendU16(translation, 0x0409);
    appendU16(translation, 0x04B0);
    const std::vector<uint8_t> var = verBlock("Translation", 4, 0, translation, {});
    const std::vector<uint8_t> varInfo = verBlock("VarFileInfo", 0, 1, {}, var);

    std::vector<uint8_t> children = stringInfo;
    children.insert(children.end(), varInfo.begin(), varInfo.end());
    return verBlock("VS_VERSION_INFO", 52, 0, fixed, children);
}

std::string defaultManifest(const std::string& exeName, const std::string& versionText) {
    const FileVersionParts parts = parseFileVersion(versionText.empty() ? MKOD_VERSION : versionText);
    const std::string version = std::to_string(parts.major) + "." + std::to_string(parts.minor) +
                                "." + std::to_string(parts.build) + "." +
                                std::to_string(parts.revision);
    std::string out;
    out += "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
    out += "<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" manifestVersion=\"1.0\">\n";
    out += "  <assemblyIdentity type=\"win32\" name=\"MKOD." + exeName + "\" version=\"" +
           version + "\" processorArchitecture=\"amd64\"/>\n";
    out += "  <description>MKOD program</description>\n";
    out += "  <trustInfo xmlns=\"urn:schemas-microsoft-com:asm.v3\">\n";
    out += "    <security>\n";
    out += "      <requestedPrivileges>\n";
    out += "        <requestedExecutionLevel level=\"asInvoker\" uiAccess=\"false\"/>\n";
    out += "      </requestedPrivileges>\n";
    out += "    </security>\n";
    out += "  </trustInfo>\n";
    out += "  <application xmlns=\"urn:schemas-microsoft-com:asm.v3\">\n";
    out += "    <windowsSettings>\n";
    out += "      <activeCodePage xmlns=\"http://schemas.microsoft.com/SMI/2019/WindowsSettings\">UTF-8</activeCodePage>\n";
    out += "      <dpiAwareness xmlns=\"http://schemas.microsoft.com/SMI/2016/WindowsSettings\">PerMonitorV2</dpiAwareness>\n";
    out += "      <dpiAware xmlns=\"http://schemas.microsoft.com/SMI/2005/WindowsSettings\">true/pm</dpiAware>\n";
    out += "      <longPathAware xmlns=\"http://schemas.microsoft.com/SMI/2016/WindowsSettings\">true</longPathAware>\n";
    out += "    </windowsSettings>\n";
    out += "  </application>\n";
    out += "  <compatibility xmlns=\"urn:schemas-microsoft-com:compatibility.v1\">\n";
    out += "    <application>\n";
    out += "      <!-- Windows 10 / 11 -->\n";
    out += "      <supportedOS Id=\"{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}\"/>\n";
    out += "      <!-- Windows 8.1 -->\n";
    out += "      <supportedOS Id=\"{1f676c76-80e1-4239-95bb-83d0f6d0da78}\"/>\n";
    out += "      <!-- Windows 8 -->\n";
    out += "      <supportedOS Id=\"{4a2f28e3-53b9-4441-ba9c-d69d4a4a6e38}\"/>\n";
    out += "      <!-- Windows 7 -->\n";
    out += "      <supportedOS Id=\"{35138b9a-5d96-4fbd-8e2d-a2440225f93a}\"/>\n";
    out += "    </application>\n";
    out += "  </compatibility>\n";
    out += "</assembly>\n";
    return out;
}

struct ImportFunc { std::string name; int slot = 0; };
struct ImportDll { std::string name; std::vector<ImportFunc> funcs; };
struct ImportSlot { int dll = 0; std::string name; uint32_t iatRva = 0; };

// x64 register ids
constexpr int RAX = 0, RCX = 1, RDX = 2, RBX = 3, RSP = 4, RBP = 5, RSI = 6, RDI = 7;
constexpr int R8 = 8, R9 = 9, R10 = 10, R11 = 11;

bool readBinaryFile(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size < 0) return false;
    in.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(size));
    if (size > 0) in.read(reinterpret_cast<char*>(out.data()), size);
    return static_cast<bool>(in) || in.eof();
}
uint16_t readU16(const std::vector<uint8_t>& data, size_t offset) {
    if (offset + 2 > data.size()) return 0;
    return static_cast<uint16_t>(data[offset] | (data[offset + 1] << 8));
}
uint32_t readU32(const std::vector<uint8_t>& data, size_t offset) {
    if (offset + 4 > data.size()) return 0;
    return static_cast<uint32_t>(data[offset]) | (static_cast<uint32_t>(data[offset + 1]) << 8) |
           (static_cast<uint32_t>(data[offset + 2]) << 16) |
           (static_cast<uint32_t>(data[offset + 3]) << 24);
}

// Expands an .ico file into RT_ICON images plus an RT_GROUP_ICON directory.
bool addIconResources(const std::string& path, std::vector<ResEntry>& entries, std::string& error) {
    std::vector<uint8_t> ico;
    if (!readBinaryFile(path, ico)) {
        error = "cannot read icon file '" + path + "'";
        return false;
    }
    if (ico.size() < 6 || readU16(ico, 0) != 0 || readU16(ico, 2) != 1) {
        error = "'" + path + "' is not a valid .ico file";
        return false;
    }
    const uint16_t count = readU16(ico, 4);
    if (count == 0 || ico.size() < 6 + static_cast<size_t>(count) * 16) {
        error = "'" + path + "' has no icon images";
        return false;
    }
    std::vector<uint8_t> group;
    appendU16(group, 0);  // reserved
    appendU16(group, 1);  // type: icon
    appendU16(group, count);
    for (uint16_t i = 0; i < count; ++i) {
        const size_t at = 6 + static_cast<size_t>(i) * 16;
        const uint32_t bytesInRes = readU32(ico, at + 8);
        const uint32_t imageOffset = readU32(ico, at + 12);
        if (static_cast<size_t>(imageOffset) + bytesInRes > ico.size()) {
            error = "'" + path + "' is truncated";
            return false;
        }
        ResEntry icon;
        icon.typeId = RT_ICON_ID;
        icon.nameId = static_cast<uint32_t>(i) + 1;
        icon.data.assign(ico.begin() + imageOffset, ico.begin() + imageOffset + bytesInRes);
        entries.push_back(std::move(icon));
        // GRPICONDIRENTRY: the 12-byte ICONDIRENTRY prefix then the resource id.
        group.insert(group.end(), ico.begin() + at, ico.begin() + at + 12);
        appendU16(group, static_cast<uint16_t>(i) + 1);
    }
    ResEntry groupEntry;
    groupEntry.typeId = RT_GROUP_ICON_ID;
    groupEntry.nameId = 1;
    groupEntry.data = std::move(group);
    entries.push_back(std::move(groupEntry));
    return true;
}

// Builds the `.rsrc` section (3-level resource tree: type -> name -> language -> data).
std::vector<uint8_t> buildResourceSection(std::vector<ResEntry>& entries, uint32_t rsrcRva) {
    std::sort(entries.begin(), entries.end(), [](const ResEntry& a, const ResEntry& b) {
        if (a.typeId != b.typeId) return a.typeId < b.typeId;
        return a.nameId < b.nameId;
    });
    std::vector<size_t> typeStart;
    for (size_t i = 0; i < entries.size(); ++i) {
        if (i == 0 || entries[i].typeId != entries[i - 1].typeId) typeStart.push_back(i);
    }
    const size_t typeCount = typeStart.size();
    size_t offset = 16 + typeCount * 8;
    std::vector<size_t> typeDirOffset(typeCount, 0);
    for (size_t t = 0; t < typeCount; ++t) {
        const size_t begin = typeStart[t];
        const size_t end = (t + 1 < typeCount) ? typeStart[t + 1] : entries.size();
        typeDirOffset[t] = offset;
        offset += 16 + (end - begin) * 8;
    }
    std::vector<size_t> nameDirOffset(entries.size(), 0);
    for (size_t i = 0; i < entries.size(); ++i) {
        nameDirOffset[i] = offset;
        offset += 16 + 8;
    }
    std::vector<size_t> dataEntryOffset(entries.size(), 0);
    for (size_t i = 0; i < entries.size(); ++i) {
        dataEntryOffset[i] = offset;
        offset += 16;
    }
    std::vector<size_t> dataOffset(entries.size(), 0);
    for (size_t i = 0; i < entries.size(); ++i) {
        offset = alignUp(static_cast<uint32_t>(offset), 4);
        dataOffset[i] = offset;
        offset += entries[i].data.size();
    }
    offset = alignUp(static_cast<uint32_t>(offset), 4);
    std::vector<uint8_t> section(offset, 0);
    putU16(section, 12, 0);  // NumberOfNamedEntries
    putU16(section, 14, static_cast<uint16_t>(typeCount));
    for (size_t t = 0; t < typeCount; ++t) {
        const size_t entry = 16 + t * 8;
        putU32(section, entry, entries[typeStart[t]].typeId);
        putU32(section, entry + 4, 0x80000000u | static_cast<uint32_t>(typeDirOffset[t]));
    }
    for (size_t t = 0; t < typeCount; ++t) {
        const size_t begin = typeStart[t];
        const size_t end = (t + 1 < typeCount) ? typeStart[t + 1] : entries.size();
        const size_t dir = typeDirOffset[t];
        putU16(section, dir + 12, 0);
        putU16(section, dir + 14, static_cast<uint16_t>(end - begin));
        for (size_t k = 0; k < end - begin; ++k) {
            const size_t i = begin + k;
            const size_t entry = dir + 16 + k * 8;
            putU32(section, entry, entries[i].nameId);
            putU32(section, entry + 4, 0x80000000u | static_cast<uint32_t>(nameDirOffset[i]));
        }
    }
    for (size_t i = 0; i < entries.size(); ++i) {
        const size_t dir = nameDirOffset[i];
        putU16(section, dir + 12, 0);
        putU16(section, dir + 14, 1);  // one language (English, Unicode)
        putU32(section, dir + 16, 0x0409);
        putU32(section, dir + 20, static_cast<uint32_t>(dataEntryOffset[i]));
    }
    for (size_t i = 0; i < entries.size(); ++i) {
        const size_t at = dataEntryOffset[i];
        putU32(section, at, rsrcRva + static_cast<uint32_t>(dataOffset[i]));
        putU32(section, at + 4, static_cast<uint32_t>(entries[i].data.size()));
        putU32(section, at + 8, 0);   // CodePage
        putU32(section, at + 12, 0);  // Reserved
        if (!entries[i].data.empty()) {
            std::memcpy(section.data() + dataOffset[i], entries[i].data.data(),
                        entries[i].data.size());
        }
    }
    return section;
}

// PE image checksum: folded 16-bit one's complement sum plus the file length.
uint32_t peChecksum(const std::vector<uint8_t>& image, size_t checksumOffset) {
    uint64_t sum = 0;
    const size_t size = image.size();
    for (size_t i = 0; i + 1 < size; i += 2) {
        if (i == checksumOffset || i == checksumOffset + 2) continue;
        sum += static_cast<uint32_t>(image[i]) | (static_cast<uint32_t>(image[i + 1]) << 8);
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    if (size & 1) {
        sum += image[size - 1];
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    sum = (sum & 0xFFFF) + (sum >> 16);
    return static_cast<uint32_t>(sum & 0xFFFF) + static_cast<uint32_t>(size);
}

// Deterministic PE timestamp: SOURCE_DATE_EPOCH when set, otherwise 0.
uint32_t deterministicTimestamp() {
    const char* epoch = std::getenv("SOURCE_DATE_EPOCH");
    if (epoch == nullptr || *epoch == '\0') return 0;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(epoch, &end, 10);
    if (end == epoch || (end != nullptr && *end != '\0')) return 0;
    return static_cast<uint32_t>(value);
}

// ---------------------------------------------------------------------------
// MKOD 1.0.4 - read-only parameter analysis.
//
// A `str` parameter is a pointer to a heap std::string. Value semantics made
// the callee clone it at entry (`mk_nat_str_clone` per call), which is what
// made `bench_str_calls` ~6x slower than the MSVC backend. A parameter that the
// body never writes - no assignment to it, no `s[i] = ...`, no `s.f = ...`, no
// `&s` - and that is never returned to the caller can be shared: a read-only
// alias is invisible to both sides. Anything else still gets the clone.
// ---------------------------------------------------------------------------
struct ParamWriteScan {
    const std::string& name;
    const SemaResult* sema = nullptr;
    bool written = false;
    int declarations = 0;   // `let name` / `for name in` / pattern bindings

    explicit ParamWriteScan(const std::string& n, const SemaResult* s = nullptr)
        : name(n), sema(s) {}

    bool mentions(const ExprPtr& e) const {
        if (!e) return false;
        switch (e->kind) {
            case ExprKind::Ident: return std::static_pointer_cast<IdentExpr>(e)->name == name;
            case ExprKind::InterpString: {
                auto in = std::static_pointer_cast<InterpStringExpr>(e);
                for (const ExprPtr& part : in->exprs)
                    if (mentions(part)) return true;
                return false;
            }
            case ExprKind::Unary: return mentions(std::static_pointer_cast<UnaryExpr>(e)->operand);
            case ExprKind::Binary: {
                auto b = std::static_pointer_cast<BinaryExpr>(e);
                return mentions(b->lhs) || mentions(b->rhs);
            }
            case ExprKind::Call: {
                auto c = std::static_pointer_cast<CallExpr>(e);
                if (mentions(c->callee)) return true;
                for (const ExprPtr& a : c->args)
                    if (mentions(a)) return true;
                return false;
            }
            case ExprKind::Index: {
                auto ix = std::static_pointer_cast<IndexExpr>(e);
                return mentions(ix->base) || mentions(ix->index);
            }
            case ExprKind::Member: return mentions(std::static_pointer_cast<MemberExpr>(e)->base);
            case ExprKind::Cast: return mentions(std::static_pointer_cast<CastExpr>(e)->expr);
            case ExprKind::StructInit: {
                auto si = std::static_pointer_cast<StructInitExpr>(e);
                for (const FieldInit& f : si->fields)
                    if (mentions(f.value)) return true;
                return false;
            }
            default: return false;
        }
    }

    // True when `e` is `name` itself or an element/field of it: `s`, `s[i]`,
    // `s.f`, `s[i].f`, `s.f[i]`.
    bool rootedAtName(const ExprPtr& e) const {
        if (!e) return false;
        if (e->kind == ExprKind::Ident) return std::static_pointer_cast<IdentExpr>(e)->name == name;
        if (e->kind == ExprKind::Index) return rootedAtName(std::static_pointer_cast<IndexExpr>(e)->base);
        if (e->kind == ExprKind::Member) return rootedAtName(std::static_pointer_cast<MemberExpr>(e)->base);
        return false;
    }

    void expr(const ExprPtr& e) {
        if (!e || written) return;
        switch (e->kind) {
            case ExprKind::InterpString: {
                auto in = std::static_pointer_cast<InterpStringExpr>(e);
                for (const ExprPtr& part : in->exprs) expr(part);
                return;
            }
            case ExprKind::Unary: {
                auto u = std::static_pointer_cast<UnaryExpr>(e);
                // `&s` hands a raw pointer to the string object to the outside.
                if (u->op == Tok::Amp && rootedAtName(u->operand)) { written = true; return; }
                expr(u->operand);
                return;
            }
            case ExprKind::Binary: {
                auto b = std::static_pointer_cast<BinaryExpr>(e);
                expr(b->lhs);
                expr(b->rhs);
                return;
            }
            case ExprKind::Call: {
                auto c = std::static_pointer_cast<CallExpr>(e);
                expr(c->callee);
                for (const ExprPtr& a : c->args) expr(a);
                return;
            }
            case ExprKind::Index: {
                auto ix = std::static_pointer_cast<IndexExpr>(e);
                expr(ix->base);
                expr(ix->index);
                return;
            }
            case ExprKind::Member: expr(std::static_pointer_cast<MemberExpr>(e)->base); return;
            case ExprKind::Cast: {
                auto cast = std::static_pointer_cast<CastExpr>(e);
                // MKOD 1.0.6 stage 1b: a raw pointer into the object (`s as ptr
                // u8`, `s as cstr`) lets the outside write to it, so the
                // binding is not read-only.
                if (sema != nullptr && mentions(cast->expr)) {
                    const ConvKind conv = sema->convOf(e.get());
                    if (conv == ConvKind::CStr || conv == ConvKind::BytePtr ||
                        conv == ConvKind::Data || conv == ConvKind::VoidPtr) {
                        written = true;
                        return;
                    }
                }
                expr(cast->expr);
                return;
            }
            case ExprKind::StructInit: {
                auto si = std::static_pointer_cast<StructInitExpr>(e);
                for (const FieldInit& f : si->fields) expr(f.value);
                return;
            }
            default: return;
        }
    }

    void block(const BlockPtr& b) {
        if (!b || written) return;
        for (const StmtPtr& s : b->stmts) {
            stmt(s);
            if (written) return;
        }
    }

    void stmt(const StmtPtr& s) {
        if (!s || written) return;
        switch (s->kind) {
            case StmtKind::Let: {
                auto let = std::static_pointer_cast<LetStmt>(s);
                expr(let->init);
                // A local with the same name shadows the parameter: count every
                // declaration instead of tracking scopes, so `paramIsReadOnly`
                // can tell a parameter from a binding that is never written.
                if (let->name == name) ++declarations;
                return;
            }
            case StmtKind::ExprStmt:
                expr(std::static_pointer_cast<ExprStmt>(s)->expr);
                return;
            case StmtKind::Assign: {
                auto a = std::static_pointer_cast<AssignStmt>(s);
                if (rootedAtName(a->target)) written = true;
                else expr(a->target);
                expr(a->value);
                return;
            }
            case StmtKind::If: {
                auto f = std::static_pointer_cast<IfStmt>(s);
                expr(f->cond);
                block(f->thenBlock);
                for (const auto& elif : f->elifs) {
                    expr(elif.first);
                    block(elif.second);
                }
                block(f->elseBlock);
                return;
            }
            case StmtKind::While: {
                auto w = std::static_pointer_cast<WhileStmt>(s);
                expr(w->cond);
                block(w->body);
                return;
            }
            case StmtKind::For: {
                auto f = std::static_pointer_cast<ForStmt>(s);
                stmt(f->init);
                expr(f->cond);
                stmt(f->step);
                block(f->body);
                return;
            }
            case StmtKind::ForIn: {
                auto f = std::static_pointer_cast<ForInStmt>(s);
                expr(f->iterable);
                if (f->varName == name) written = true;
                block(f->body);
                return;
            }
            case StmtKind::Return: {
                // MKOD 1.0.6 stage 1b: returning the value is a read, not a write.
                // The caller sees a borrowed result (`returnsBorrowed`) and makes
                // its own copy when it stores it, so a parameter that is only
                // returned can be shared instead of cloned at entry.
                auto r = std::static_pointer_cast<ReturnStmt>(s);
                expr(r->value);
                return;
            }
            case StmtKind::Match: {
                auto m = std::static_pointer_cast<MatchStmt>(s);
                expr(m->value);
                for (const CaseClause& clause : m->cases) {
                    expr(clause.pattern.literal);
                    expr(clause.pattern.rangeHigh);
                    if (clause.pattern.bindingName == name) written = true;
                    block(clause.body);
                }
                block(m->defaultBlock);
                return;
            }
            case StmtKind::Block: {
                // A nested block is not a Stmt in this AST; nothing to scan.
                return;
            }
            default: return;
        }
    }
};

// True when the function body only reads the parameter `name`.
bool paramIsReadOnly(const FuncInfo& fn, const std::string& name, const SemaResult* sema) {
    if (name.empty() || !fn.decl || !fn.decl->body) return false;
    ParamWriteScan scan(name, sema);
    scan.block(fn.decl->body);
    return !scan.written && scan.declarations == 0;
}

// MKOD 1.0.6 stage 1b: true when the `let name` binding is never written after
// its declaration and no inner scope declares the same name (a `let` binding of
// a string literal can then hold the pinned literal itself).
bool letIsReadOnly(const FuncInfo& fn, const std::string& name, const SemaResult* sema) {
    if (name.empty() || !fn.decl || !fn.decl->body) return false;
    ParamWriteScan scan(name, sema);
    scan.block(fn.decl->body);
    return !scan.written && scan.declarations == 1;
}

// MKOD 1.0.6: a value a function returns is either a fresh object the function
// created or an object somebody else already owns (a shared parameter, a
// global, a field, an array element, a payload of an Option/Result). Only the
// first kind can be handed to the caller: a borrowed return keeps its owner.
bool returnIsFreshValue(const ExprPtr& value) {
    if (!value) return true;
    switch (value->kind) {
        case ExprKind::Call:
        case ExprKind::StructInit:
        case ExprKind::InterpString:
        case ExprKind::Binary:
        case ExprKind::Lambda:
        case ExprKind::String:
            return true;
        default:
            return false;
    }
}

// MKOD 1.0.7: the binding a view expression reads from. `xs[i]`, `s.field` and
// `xs[i].field` are views of the store that holds the value; the returned node
// is the `Ident` of that store, or null when `value` is not a view.
ExprPtr viewRootIdent(const ExprPtr& value) {
    ExprPtr e = value;
    bool view = false;
    while (e) {
        if (e->kind == ExprKind::Index) {
            e = std::static_pointer_cast<IndexExpr>(e)->base;
            view = true;
            continue;
        }
        if (e->kind == ExprKind::Member) {
            e = std::static_pointer_cast<MemberExpr>(e)->base;
            view = true;
            continue;
        }
        break;
    }
    if (!view || !e || e->kind != ExprKind::Ident) return nullptr;
    return e;
}



class NativeCompiler {
public:
    NativeCompiler(const SemaResult& sema, const std::string& output, const NativeOptions& options)
        : sema_(sema), outputPath_(output), options_(options) {}

    NativeResult run();

private:
    // MKOD 1.0.6: `release` marks a binding whose heap object is released when
    // its scope ends (see localCanRelease).
    struct Local {
        std::string name;
        int offset = 0;
        TypePtr type;
        bool release = false;
    };
    // MKOD 1.0.6: one entry per open block; `localMark` is the first local that
    // belongs to the block, so leaving it releases exactly those bindings.
    struct BlockScope {
        size_t localMark = 0;
    };
    struct JumpFix { size_t dispOffset = 0; int label = 0; };
    struct CallFix { size_t dispOffset = 0; const FuncInfo* target = nullptr; };
    struct AddrFix { size_t dispOffset = 0; const FuncInfo* target = nullptr; };
    struct IatFix { size_t dispOffset = 0; int slot = 0; };
    struct StringFix { size_t dispOffset = 0; int index = 0; };
    struct GlobalFix { size_t dispOffset = 0; int index = 0; };
    struct LitSlotFix { size_t dispOffset = 0; int index = 0; };
    // MKOD 1.0.6 stage 1b: a block slot descriptor lives in .data and is
    // referenced by a RIP-relative load, exactly like an interned string.
    struct DescFix { size_t dispOffset = 0; int index = 0; };

    // MKOD 1.0.2 speed work: where a string value came from. `Fresh` values are
    // owned by the current expression (a literal slot, a runtime helper result
    // or a copy already made for this value) and can be stored without another
    // clone. `Shared` values may alias another live binding and must be cloned
    // when stored; `Immutable` values (literal slots and parameters that are
    // never written) are never mutated by the program, so binding them without
    // a clone is safe too.
    enum class StrOrigin { Unknown, Fresh, Shared, Immutable };

    // MKOD 1.0.6 stage 1b: `StructOwned` is a struct value that lives inline in a
    // heap block the program owns (an array element or `self`), so a store
    // replaces its fields (releasing the old ones); `StructBlock` is a struct in
    // foreign memory (`*p`, `p[i]`), where a store leaves the old contents alone.
    enum class LMode { Slot64, Raw, StringObj, StructBlock, StructOwned };
    struct LValue { LMode mode = LMode::Slot64; TypePtr type; };

    bool fail(const std::string& message) {
        if (message_.empty()) message_ = message;
        return false;
    }

    void u8(uint8_t v) { code_.push_back(v); }
    void u32(uint32_t v) {
        u8(static_cast<uint8_t>(v)); u8(static_cast<uint8_t>(v >> 8));
        u8(static_cast<uint8_t>(v >> 16)); u8(static_cast<uint8_t>(v >> 24));
    }
    void u64(uint64_t v) { u32(static_cast<uint32_t>(v)); u32(static_cast<uint32_t>(v >> 32)); }
    size_t here() const { return code_.size(); }
    void rex(bool w, int reg, int index, int rm) {
        uint8_t value = static_cast<uint8_t>(0x40 | (w ? 8 : 0) | ((reg >> 3) << 2) |
                                             ((index >> 3) << 1) | (rm >> 3));
        if (value != 0x40) u8(value);
    }
    void rexForced(bool w, int reg, int index, int rm) {
        u8(static_cast<uint8_t>(0x40 | (w ? 8 : 0) | ((reg >> 3) << 2) | ((index >> 3) << 1) | (rm >> 3)));
    }
    void modrm(int mod, int reg, int rm) {
        u8(static_cast<uint8_t>(((mod & 3) << 6) | ((reg & 7) << 3) | (rm & 7)));
    }
    void memModrm(int regField, int base, int32_t disp) {
        modrm(2, regField & 7, base & 7);
        if ((base & 7) == 4) u8(0x24);
        u32(static_cast<uint32_t>(disp));
    }
    size_t ripModrm(int regField) {
        modrm(0, regField & 7, 5);
        const size_t at = here();
        u32(0);
        return at;
    }
    void movRegReg(int dst, int src) { rex(true, src, 0, dst); u8(0x89); modrm(3, src & 7, dst & 7); }
    void movRegImm64(int dst, uint64_t value) {
        // MKOD 1.0.2: short encodings for small constants (smaller code, faster
        // decode in hot loops). mov r64, imm64 stays for the general case.
        const int64_t signedValue = static_cast<int64_t>(value);
        if (signedValue == 0) { xorRegReg(dst, dst); return; }
        if (signedValue >= -0x80000000LL && signedValue <= 0x7FFFFFFFLL) {
            rex(true, 0, 0, dst); u8(0xC7); modrm(3, 0, dst & 7);
            u32(static_cast<uint32_t>(signedValue));
            return;
        }
        rex(true, 0, 0, dst); u8(static_cast<uint8_t>(0xB8 + (dst & 7))); u64(value);
    }
    void loadRegMem64(int dst, int base, int32_t disp) {
        rex(true, dst, 0, base); u8(0x8B); memModrm(dst, base, disp);
    }
    void loadRegMem32(int dst, int base, int32_t disp) {
        if (dst >= 8 || base >= 8) rex(false, dst, 0, base); u8(0x8B); memModrm(dst, base, disp);
    }
    void storeRegMem64(int base, int32_t disp, int src) {
        rex(true, src, 0, base); u8(0x89); memModrm(src, base, disp);
    }
    void storeRegMem32(int base, int32_t disp, int src) {
        if (src >= 8 || base >= 8) rex(false, src, 0, base); u8(0x89); memModrm(src, base, disp);
    }
    void storeRegMem16(int base, int32_t disp, int src) {
        u8(0x66); rexForced(false, src, 0, base); u8(0x89); memModrm(src, base, disp);
    }
    void storeRegMem8(int base, int32_t disp, int src) {
        rexForced(false, src, 0, base); u8(0x88); memModrm(src, base, disp);
    }
    void leaRegMem(int dst, int base, int32_t disp) {
        rex(true, dst, 0, base); u8(0x8D); memModrm(dst, base, disp);
    }
    size_t leaRegRip(int dst) { rex(true, dst, 0, 0); u8(0x8D); return ripModrm(dst); }
    void loadRaxRip(size_t& at) { rex(true, RAX, 0, 0); u8(0x8B); at = ripModrm(RAX); }
    void storeRaxRip(size_t& at) { rex(true, RAX, 0, 0); u8(0x89); at = ripModrm(RAX); }
    void leaRaxRip(size_t& at) { rex(true, RAX, 0, 0); u8(0x8D); at = ripModrm(RAX); }
    void loadRaxLocal(int offset) { loadRegMem64(RAX, RBP, -offset); }
    void storeRaxLocal(int offset) { storeRegMem64(RBP, -offset, RAX); }
    void loadRaxRsp(int offset) { loadRegMem64(RAX, RSP, offset); }
    void storeRaxRsp(int offset) { storeRegMem64(RSP, offset, RAX); }

    // ---- MKOD 1.0.2 speed work: indexed memory operands and small immediates
    // [base + index*scale + disp]; base may be RBP/RSP, index must not be RSP.
    void memSib(int regField, int base, int index, int scaleLog2, int32_t disp) {
        const bool noDisp = disp == 0 && (base & 7) != 5;
        const bool shortDisp = !noDisp && disp >= -128 && disp <= 127;
        const int mod = noDisp ? 0 : (shortDisp ? 1 : 2);
        modrm(mod, regField & 7, 4);  // rm = 100b -> SIB
        const int ss = (scaleLog2 & 3) << 6;
        u8(static_cast<uint8_t>(ss | ((index & 7) << 3) | (base & 7)));
        if (noDisp) return;
        if (shortDisp) { u8(static_cast<uint8_t>(static_cast<int8_t>(disp))); return; }
        u32(static_cast<uint32_t>(disp));
    }
    void loadRegSib64(int dst, int base, int index, int scaleLog2, int32_t disp) {
        rex(true, dst, index, base); u8(0x8B); memSib(dst, base, index, scaleLog2, disp);
    }
    void loadRegSib32(int dst, int base, int index, int scaleLog2, int32_t disp) {
        if (dst >= 8 || index >= 8 || base >= 8) rex(false, dst, index, base);
        u8(0x8B); memSib(dst, base, index, scaleLog2, disp);
    }
    void storeRegSib64(int base, int index, int scaleLog2, int32_t disp, int src) {
        rex(true, src, index, base); u8(0x89); memSib(src, base, index, scaleLog2, disp);
    }
    void storeRegSib32(int base, int index, int scaleLog2, int32_t disp, int src) {
        if (src >= 8 || index >= 8 || base >= 8) rex(false, src, index, base);
        u8(0x89); memSib(src, base, index, scaleLog2, disp);
    }
    void storeRegSib16(int base, int index, int scaleLog2, int32_t disp, int src) {
        u8(0x66); rexForced(false, src, index, base); u8(0x89); memSib(src, base, index, scaleLog2, disp);
    }
    void storeRegSib8(int base, int index, int scaleLog2, int32_t disp, int src) {
        rexForced(false, src, index, base); u8(0x88); memSib(src, base, index, scaleLog2, disp);
    }
    void loadRegSib8Sign(int dst, int base, int index, int scaleLog2, int32_t disp) {
        rex(true, dst, index, base); u8(0x0F); u8(0xBE); memSib(dst, base, index, scaleLog2, disp);
    }
    void loadRegSib8Zero(int dst, int base, int index, int scaleLog2, int32_t disp) {
        rex(true, dst, index, base); u8(0x0F); u8(0xB6); memSib(dst, base, index, scaleLog2, disp);
    }
    void loadRegSib16Sign(int dst, int base, int index, int scaleLog2, int32_t disp) {
        rex(true, dst, index, base); u8(0x0F); u8(0xBF); memSib(dst, base, index, scaleLog2, disp);
    }
    void loadRegSib16Zero(int dst, int base, int index, int scaleLog2, int32_t disp) {
        rex(true, dst, index, base); u8(0x0F); u8(0xB7); memSib(dst, base, index, scaleLog2, disp);
    }
    void loadRegSib32Sign(int dst, int base, int index, int scaleLog2, int32_t disp) {
        rex(true, dst, index, base); u8(0x63); memSib(dst, base, index, scaleLog2, disp);
    }
    void leaRegSib(int dst, int base, int index, int scaleLog2, int32_t disp) {
        rex(true, dst, index, base); u8(0x8D); memSib(dst, base, index, scaleLog2, disp);
    }
    void cmpRegImm32Any(int dst, int32_t imm) { rex(true, 0, 0, dst); u8(0x81); modrm(3, 7, dst & 7); u32(static_cast<uint32_t>(imm)); }
    void cmpRegImm8Any(int dst, int32_t imm) { rex(true, 0, 0, dst); u8(0x83); modrm(3, 7, dst & 7); u8(static_cast<uint8_t>(imm)); }
    void testRegReg(int a, int b) { rex(true, b, 0, a); u8(0x85); modrm(3, b & 7, a & 7); }
    void jumpCc(int cc, int label) {
        u8(0x0F); u8(static_cast<uint8_t>(0x80 | cc)); const size_t at = here(); u32(0);
        jumps_.push_back({at, label});
    }
    void shiftRegImm(int ext, int reg, uint8_t count) {
        rex(true, 0, 0, reg); u8(0xC1); modrm(3, ext, reg & 7); u8(count);
    }
    void shlRegImm(int reg, uint8_t count) { shiftRegImm(4, reg, count); }
    void shrRegImm(int reg, uint8_t count) { shiftRegImm(5, reg, count); }
    void sarRegImm(int reg, uint8_t count) { shiftRegImm(7, reg, count); }
    void orRegImmAny(int dst, int32_t imm) { rex(true, 0, 0, dst); u8(0x81); modrm(3, 1, dst & 7); u32(static_cast<uint32_t>(imm)); }
    void andRegImmAny(int dst, int32_t imm) { rex(true, 0, 0, dst); u8(0x81); modrm(3, 4, dst & 7); u32(static_cast<uint32_t>(imm)); }
    void subRegImmAny(int dst, int32_t imm) { rex(true, 0, 0, dst); u8(0x81); modrm(3, 5, dst & 7); u32(static_cast<uint32_t>(imm)); }
    void imulRegImm(int dst, int src, int32_t imm) {
        rex(true, dst, 0, src); u8(0x69); modrm(3, dst & 7, src & 7); u32(static_cast<uint32_t>(imm));
    }
    void movRegReg32(int dst, int src) {
        if (dst >= 8 || src >= 8) rex(false, src, 0, dst);
        u8(0x89); modrm(3, src & 7, dst & 7);
    }
    void movRegImm32(int dst, uint32_t value) {  // zero-extends into the 64-bit register
        if (dst >= 8) rex(false, 0, 0, dst);
        u8(static_cast<uint8_t>(0xB8 + (dst & 7))); u32(value);
    }
    void idivReg32(int divisor) {  // signed edx:eax / divisor
        if (divisor >= 8) rex(false, 0, 0, divisor);
        u8(0xF7); modrm(3, 7, divisor & 7);
    }
    void divReg32(int divisor) {  // unsigned edx:eax / divisor
        if (divisor >= 8) rex(false, 0, 0, divisor);
        u8(0xF7); modrm(3, 6, divisor & 7);
    }
    void cdq() { u8(0x99); }
    void cmovAe(int dst, int src) {  // dst = src when CF=0
        rex(true, dst, 0, src); u8(0x0F); u8(0x43); modrm(3, dst & 7, src & 7);
    }
    void cmovB(int dst, int src) {
        rex(true, dst, 0, src); u8(0x0F); u8(0x42); modrm(3, dst & 7, src & 7);
    }
    void incReg(int reg) { rex(true, 0, 0, reg); u8(0xFF); modrm(3, 0, reg & 7); }
    void decReg(int reg) { rex(true, 0, 0, reg); u8(0xFF); modrm(3, 1, reg & 7); }

    void xorRegReg(int dst, int src) { rex(true, src, 0, dst); u8(0x31); modrm(3, src & 7, dst & 7); }
    void xorEaxEax() { rex(false, RAX, 0, RAX); u8(0x31); modrm(3, RAX, RAX); }
    void xorEdxEdx() { rex(false, RDX, 0, RDX); u8(0x31); modrm(3, RDX, RDX); }
    void opRegReg(uint8_t opcode, int dst, int src) {
        rex(true, src, 0, dst); u8(opcode); modrm(3, src & 7, dst & 7);
    }
    void addRegReg(int dst, int src) { opRegReg(0x01, dst, src); }
    void subRegReg(int dst, int src) { opRegReg(0x29, dst, src); }
    void andRegReg(int dst, int src) { opRegReg(0x21, dst, src); }
    void orRegReg(int dst, int src) { opRegReg(0x09, dst, src); }
    void xorReg(int dst, int src) { opRegReg(0x31, dst, src); }
    void cmpRegReg(int dst, int src) { opRegReg(0x39, dst, src); }
    void addRegImm(int dst, int32_t imm) { rex(true, 0, 0, dst); u8(0x81); modrm(3, 0, dst & 7); u32(imm); }
    void subRegImm(int dst, int32_t imm) { rex(true, 0, 0, dst); u8(0x81); modrm(3, 5, dst & 7); u32(imm); }
    void andRegImm(int dst, int32_t imm) { rex(true, 0, 0, dst); u8(0x81); modrm(3, 4, dst & 7); u32(imm); }
    void cmpRegImm(int dst, int32_t imm) { rex(true, 0, 0, dst); u8(0x81); modrm(3, 7, dst & 7); u32(imm); }
    void imulRegReg(int dst, int src) { rex(true, dst, 0, src); u8(0x0F); u8(0xAF); modrm(3, dst & 7, src & 7); }
    void negRax() { rex(true, 0, 0, RAX); u8(0xF7); modrm(3, 3, RAX); }
    void notRax() { rex(true, 0, 0, RAX); u8(0xF7); modrm(3, 2, RAX); }
    void shiftRaxCl(int ext) { rex(true, 0, 0, RAX); u8(0xD3); modrm(3, ext, RAX); }
    void cqo() { rex(true, 0, 0, 0); u8(0x99); }
    void testRaxRax() { rex(true, RAX, 0, RAX); u8(0x85); modrm(3, RAX, RAX); }
    void setCcToRax(uint8_t cc) {
        u8(0x0F); u8(static_cast<uint8_t>(0x90 | cc)); modrm(3, 0, RAX);
        rex(true, RAX, 0, RAX); u8(0x0F); u8(0xB6); modrm(3, RAX, RAX);
    }
    void pushRax() { u8(0x50); ++stackWords_; }
    void popRax() { u8(0x58); --stackWords_; }
    void popRcx() { u8(0x59); --stackWords_; }
    void popRdx() { u8(0x5A); --stackWords_; }
    void subRsp(int32_t bytes) { rex(true, 0, 0, RSP); u8(0x81); modrm(3, 5, RSP); u32(bytes); }
    void addRsp(int32_t bytes) { rex(true, 0, 0, RSP); u8(0x81); modrm(3, 0, RSP); u32(bytes); }
    void callReg(int reg) { if (reg >= 8) rex(false, 0, 0, reg); u8(0xFF); modrm(3, 2, reg & 7); }

    void movqXmmGpr(int xmm, int gpr) {
        u8(0x66); rex(true, xmm, 0, gpr); u8(0x0F); u8(0x6E); modrm(3, xmm & 7, gpr & 7);
    }
    void movdXmmGpr(int xmm, int gpr) {
        u8(0x66); if (xmm >= 8 || gpr >= 8) rexForced(false, xmm, 0, gpr);
        u8(0x0F); u8(0x6E); modrm(3, xmm & 7, gpr & 7);
    }
    void movqGprXmm(int gpr, int xmm) {
        u8(0x66); rex(true, xmm, 0, gpr); u8(0x0F); u8(0x7E); modrm(3, xmm & 7, gpr & 7);
    }
    void movdGprXmm(int gpr, int xmm) {
        u8(0x66); if (xmm >= 8 || gpr >= 8) rexForced(false, xmm, 0, gpr);
        u8(0x0F); u8(0x7E); modrm(3, xmm & 7, gpr & 7);
    }
    void sseBinary(uint8_t prefix, uint8_t opcode, int dst, int src) {
        u8(prefix); if (dst >= 8 || src >= 8) rexForced(false, dst, 0, src);
        u8(0x0F); u8(opcode); modrm(3, dst & 7, src & 7);
    }
    void ucomis(bool dbl, int lhs, int rhs) {
        if (dbl) u8(0x66); if (lhs >= 8 || rhs >= 8) rexForced(false, lhs, 0, rhs);
        u8(0x0F); u8(0x2E); modrm(3, lhs & 7, rhs & 7);
    }
    void cvtsi2s(bool dbl, int xmm, int gpr) {
        u8(dbl ? 0xF2 : 0xF3); rex(true, xmm, 0, gpr); u8(0x0F); u8(0x2A); modrm(3, xmm & 7, gpr & 7);
    }
    void cvtts2si(bool dbl, int gpr, int xmm) {
        u8(dbl ? 0xF2 : 0xF3); rex(true, gpr, 0, xmm); u8(0x0F); u8(0x2C); modrm(3, gpr & 7, xmm & 7);
    }
    void cvtF32ToF64() { u8(0xF3); u8(0x0F); u8(0x5A); modrm(3, 0, 0); }
    void cvtF64ToF32() { u8(0xF2); u8(0x0F); u8(0x5A); modrm(3, 0, 0); }
    void loadXmmGpr(int xmm, int gpr, bool dbl) { if (dbl) movqXmmGpr(xmm, gpr); else movdXmmGpr(xmm, gpr); }
    void storeGprXmm(int gpr, int xmm, bool dbl) { if (dbl) movqGprXmm(gpr, xmm); else movdGprXmm(gpr, xmm); }

    int newLabel() { labels_.push_back(-1); return static_cast<int>(labels_.size() - 1); }
    void bindLabel(int label) { labels_[static_cast<size_t>(label)] = static_cast<int>(here()); }
    void jumpTo(int label) { u8(0xE9); const size_t at = here(); u32(0); jumps_.push_back({at, label}); }
    void jumpIfZero(int label) { u8(0x0F); u8(0x84); const size_t at = here(); u32(0); jumps_.push_back({at, label}); }
    void jumpIfNotZero(int label) { u8(0x0F); u8(0x85); const size_t at = here(); u32(0); jumps_.push_back({at, label}); }

    int internImport(const std::string& dllName, const std::string& functionName);
    int internString(const std::string& text);
    int internLitSlot(const std::string& text);
    // MKOD 1.0.6 stage 1b: block slot descriptors (see the runtime's ObjHeader).
    int internDesc(const std::vector<int64_t>& words);
    int descForType(const TypePtr& type);
    int descForEnumVariant(const TypePtr& type, int variant);
    int descForCaptureList(const std::vector<CaptureInfo>& caps);
    int descForRange();
    int descForInterface();
    int descForClosure();
    void emitNewArray(const TypePtr& arrayType);
    void emitDescArgIndex(int index, int slot);
    void emitDescArg(const TypePtr& type, int slot);
    StrOrigin origin_ = StrOrigin::Unknown;
    void emitCallImport(int slot);
    void emitCallFunction(const FuncInfo* target);
    void emitLoadFuncAddress(const FuncInfo* target);
    void emitCallAlignment(bool& padded);
    void emitCallAlignmentEnd(bool padded);
    int allocLocal(const std::string& name, const TypePtr& type);
    int allocTemp();
    int findLocal(const std::string& name) const;
    // MKOD 1.0.6: true when `name` is a local declared as `ref T` (a `ref`
    // parameter). Its slot holds the address of the caller's variable, so a read
    // dereferences it and a store writes through it.
    bool localIsReference(const std::string& name) const;
    const GlobalInfo* lookupGlobal(const std::string& emitName) const;

    int beginCall(int nArgs);
    void endCall(int areaWords);
    void putArg(int slot);
    void loadIntArgs(int count);
    void loadWin64Args(const std::vector<TypePtr>& params);

    // MKOD 1.0.2 panic locations: an interned "<file>:<line>:<col>|<fn>" string
    // read by the runtime `*_at` helpers (rt_core.cpp nativePanicSite and
    // rt_native.cpp nativePanicAt). Empty when the node has no location.
    std::string siteKey(const SourceLoc& loc) const;
    void emitSiteArg(const std::string& key, int slot);
    template <class Fill>
    void runtimeCall(const char* name, int nArgs, Fill&& fill) {
        if (traceCalls_ != nullptr) traceCalls_->push_back(name);
        const int area = beginCall(nArgs);
        fill();
        loadIntArgs(nArgs);
        emitCallImport(internImport("mkod_rt.dll", name));
        endCall(area);
    }
    // MKOD 1.0.6 debugging aid: MKOD_TRACE_CALLS=1 prints the runtime calls the
    // code generator emitted, in order, to stderr.
    std::vector<std::string>* traceCalls_ = nullptr;
    template <class Fill>
    void win64Call(const std::vector<TypePtr>& params, const TypePtr& ret,
                   const std::function<void()>& callTarget, Fill&& fill) {
        const int area = beginCall(static_cast<int>(params.size()));
        fill();
        loadWin64Args(params);
        callTarget();
        endCall(area);
        if (ret && ret->kind == TypeKind::Float) {
            if (ret->bits == 32) movdGprXmm(RAX, 0); else movqGprXmm(RAX, 0);
        }
    }

    bool compileFunction(const FuncInfo& fn);
    bool compileEntry();
    bool compileBlock(const BlockPtr& block);
    bool compileStmt(const StmtPtr& stmt);
    // MKOD 1.0.6: memory management. Every statement that can allocate runs
    // between a temp mark and a temp release; bindings whose object nothing
    // else can see are released when their scope ends and on every early exit.
    bool compileStatementInScope(const StmtPtr& stmt);
    bool stmtAllocates(const StmtPtr& stmt) const;
    bool blockAllocates(const BlockPtr& block) const;
    bool exprAllocates(const ExprPtr& expr) const;
    bool localCanRelease(const FuncInfo& fn, const std::string& name, const TypePtr& type) const;
    // MKOD 1.0.6: true when a `return` of this function can hand out an object
    // the function does not own (a shared parameter, a global, a field or an
    // element). The caller then keeps its hands off the result: it neither
    // releases it at the end of the statement nor expects a private copy.
    bool returnsBorrowed(const FuncInfo& fn) const;
    mutable std::unordered_map<const FuncInfo*, bool> borrowedReturnCache_;
    // MKOD 1.0.7: true when `value` is a view (`xs[i]`, `s.field`) of a binding
    // this function owns and releases on exit. The `return` then copies the
    // value, so the function hands out an object the caller owns.
    bool returnViewOfLocal(const FuncInfo& fn, const ExprPtr& value) const;
    bool fnAllocates(const FuncInfo& fn) const;
    mutable std::unordered_map<const FuncInfo*, bool> allocCache_;
    mutable std::unordered_set<const FuncInfo*> allocInProgress_;
    // MKOD 1.0.6 stage 1b: the function `fnAllocates` is examining, so its
    // `return` statements are judged by that function's return type.
    mutable const FuncInfo* allocTarget_ = nullptr;
    bool typeIsOwning(const TypePtr& type) const;
    void emitTempMarkToSlot(int slot);
    void emitTempReleaseToSlot(int slot);
    void emitKeepRax();
    void emitTrackRax();
    void emitOwnReleaseSlot(int slot);
    void emitReleaseLocalsFrom(size_t fromIndex, int exceptIndex = -1);
    void emitReleaseTempsForExit();
    bool compileIf(const IfStmt& stmt);
    bool compileWhile(const WhileStmt& stmt);
    bool compileFor(const ForStmt& stmt);
    bool compileForIn(const ForInStmt& stmt);
    bool compileMatch(const std::shared_ptr<MatchStmt>& stmt);
    // MKOD 1.0.5 stage 4: `defer` - one list of deferred statements per block.
    std::vector<std::vector<StmtPtr>> deferStack_;
    std::vector<size_t> loopDeferDepth_;
    bool emitDefersFrom(size_t depth);
    // MKOD 1.0.5 stage 3: shared case test + match as an expression.
    bool compileCaseCondition(const CasePattern& pattern, int subjectSlot, const TypePtr& subjectT,
                              int nextLabel);
    bool compileMatchExpr(const std::shared_ptr<MatchExpr>& expr);
    bool compileExpr(const ExprPtr& expr);
    bool compileExprCoerced(const ExprPtr& expr, const TypePtr& to);
    bool compileBinary(const BinaryExpr& bin);
    bool foldLiteralBinary(const BinaryExpr& bin);
    bool compileCondition(const ExprPtr& cond, int falseLabel);
    bool compileUnary(const UnaryExpr& unary);
    bool compileCall(const CallExpr& call);
    // MKOD 1.0.6: `move(x)` - the object leaves the binding.
    bool compileMove(const std::shared_ptr<CallExpr>& call);
    bool canInlineTiny(const FuncInfo* fn);
    bool inlineTiny(const FuncInfo* fn, const std::vector<int>& slots);
    bool compileBuiltinCall(const CallExpr& call, const BuiltinCall& builtin);
    // MKOD 1.0.5 stage 4: Option<T> / Result<T, E> constructors, methods and `?`.
    bool compileOptionBuiltin(const CallExpr& call, const BuiltinCall& builtin);
    // MKOD 1.0.6 stage 3: Box<T> / Rc<T> / Weak<T> methods.
    bool compileHeapBuiltin(const CallExpr& call, const BuiltinCall& builtin);
    bool compileCtorValue(const Expr* node, const std::string& op, const ExprPtr& arg);
    bool compileTry(const std::shared_ptr<TryExpr>& t);
    bool compileAssign(const std::shared_ptr<AssignStmt>& assign);
    LValue compileLValue(const ExprPtr& expr, bool& ok);
    bool compileAddressOf(const ExprPtr& expr);
    bool compileStringLiteral(const std::string& text);
    void loadFromAddress(LMode mode, const TypePtr& type);
    void storeToAddress(LMode mode, const TypePtr& type, int addrSlot);
    void loadLValue(const LValue& lv);
    bool defaultInit(const TypePtr& type);
    bool cloneValue(const TypePtr& type);
    void coerce(const TypePtr& from, const TypePtr& to);
    void emitValueToStr(const TypePtr& type);
    void emitBinaryCore(Tok op, const TypePtr& commonType, const SourceLoc& loc);
    void emitCompareCore(Tok op, const TypePtr& commonType);
    void emitCompareRegsCore(Tok op, const TypePtr& commonType);
    void canonicalize(const TypePtr& type);
    void loadRawFromRax(const TypePtr& type);
    void storeRawMem(int addrReg, const TypePtr& type);
    void emitLoadRaxFromMem(int base, int32_t disp, const TypePtr& type);
    void emitStoreMemFromRax(int base, int32_t disp, const TypePtr& type);
    void emitBranchIfFalse(const TypePtr& type);
    void emitBinaryOpCore(Tok op, int lhsReg, int rhsReg, const TypePtr& type);

    static TypePtr enumBase(const TypePtr& t);
    static int elementKind(const TypePtr& elem);
    int structSize(const TypePtr& t);
    TypePtr arithmeticCommon(const TypePtr& a, const TypePtr& b);
    bool isFloatTypeOf(const TypePtr& t) const { return t && t->kind == TypeKind::Float; }
    bool isStringTypeOf(const TypePtr& t) const { return t && t->kind == TypeKind::String; }
    bool isStructTypeOf(const TypePtr& t) const { return t && t->kind == TypeKind::Struct; }
    bool isArrayTypeOf(const TypePtr& t) const { return t && t->kind == TypeKind::Array; }
    bool isEnumTypeOf(const TypePtr& t) const { return t && t->kind == TypeKind::Enum; }
    // MKOD 1.0.5 stage 3(b): enums with payload variants.
    static bool isPayloadEnum(const TypePtr& t);
    int enumBlockSize(const TypePtr& t) const;
    bool compileEnumCtor(const EnumCtorInfo& ctor, const std::vector<ExprPtr>& args);
    bool bindCasePayload(const CasePattern& pattern, int subjectSlot, const TypePtr& subjectT);

    const SemaResult& sema_;
    std::string outputPath_;
    NativeOptions options_;
    std::string message_;
    bool unsupportedFlag_ = false;

    std::vector<uint8_t> code_;
    std::vector<int> labels_;
    std::vector<JumpFix> jumps_;
    std::vector<CallFix> callFixes_;
    std::vector<AddrFix> addrFixes_;
    std::vector<IatFix> iatFixes_;
    std::vector<StringFix> stringFixes_;
    std::vector<GlobalFix> globalFixes_;
    std::vector<LitSlotFix> litSlotFixes_;
    std::vector<std::string> litSlotText_;   // interned text of each literal slot
    std::vector<DescFix> descFixes_;
    std::vector<std::vector<int64_t>> descs_;   // slot descriptors of blocks
    std::unordered_map<std::string, int> descIndex_;

    std::vector<ImportDll> imports_;
    std::vector<ImportSlot> importSlots_;
    std::unordered_map<std::string, int> importIndex_;
    std::vector<std::string> strings_;
    std::unordered_map<std::string, int> stringIndex_;
    std::vector<const GlobalInfo*> globals_;
    std::unordered_map<std::string, const GlobalInfo*> globalsByEmit_;
    std::unordered_map<const GlobalInfo*, int> globalIndex_;

    std::vector<const FuncInfo*> functions_;
    std::unordered_map<const FuncInfo*, size_t> funcOffsets_;
    std::unordered_map<const FuncInfo*, size_t> funcEnds_;
    size_t entryOffset_ = 0;
    size_t entryEnd_ = 0;
    std::vector<uint32_t> stringRvas_;  // -g map: data RVA of each interned string
    std::vector<Local> locals_;
    std::vector<std::pair<int, int>> loopStack_;
    // MKOD 1.0.6: temp scope bookkeeping. `scopes_` mirrors the open blocks,
    // `loopTempMarkSlot_` / `loopBodyLocalMark_` / `loopVarLocalMark_` are
    // parallel to `loopStack_` and let `break` / `continue` release exactly the
    // bindings and temporaries of the loop body.
    std::vector<BlockScope> scopes_;
    std::vector<int> loopTempMarkSlot_;
    std::vector<size_t> loopBodyLocalMark_;
    std::vector<size_t> loopVarLocalMark_;
    int funcTempMarkSlot_ = -1;
    int stmtTempMarkSlot_ = -1;
    // Number of parameter (and environment) locals of the function being
    // compiled: `return p` on one of them gives the object to the caller, so
    // the shared function exit must not release it as a local.
    size_t paramLocalCount_ = 0;
    int returnLabel_ = -1;
    int stackWords_ = 0;
    int maxLocalOffset_ = 0;
    size_t framePatch_ = 0;
    const FuncInfo* currentFunction_ = nullptr;
    // MKOD 1.0.5 stage 5: closures. `envLocal_` holds the environment pointer of
    // the lambda being compiled (passed in R10), and `currentLambda_` is that
    // lambda, so a nested lambda can forward a value from its own environment.
    int envLocal_ = -1;
    const FuncInfo* currentLambda_ = nullptr;
    bool emitCaptureValue(const CaptureInfo& cap);
    // MKOD 1.0.5 stage 5: replaces the closure in `slot` with the bare code
    // address an extern "C" function pointer parameter expects.
    bool emitRawFnFromSlot(int slot, const SourceLoc& loc);
    int tempCounter_ = 0;
    std::vector<const FuncInfo*> inlineStack_;
    int inlineDepth_ = 0;
    bool writePe();
    bool writeDebugMap();
};

// ---------------------------------------------------------------------------
// MKOD 1.0.6: memory management.
//
// A value of an owning type (`str`, `[T]`, struct, closure, Option/Result,
// enum with data, interface box, range) lives in its own heap object. Two
// mechanisms release those objects:
//
//   * temporaries: every statement that can allocate runs between
//     `mk_nat_temp_mark` and `mk_nat_temp_release`; an object created in
//     between is released at the end of the statement unless it became the
//     content of a binding, a struct field, an array element or a return value
//     (`mk_nat_temp_keep` takes it off the temp list);
//   * bindings: a local (or a `for ... in` variable) whose every use is a read
//     is released when its block ends and on every early exit - `return`,
//     `break`, `continue`, `?`. A binding that hands out a raw pointer (`&s`,
//     `s as ptr u8`), passes its value to a function or loses it through an
//     interface box keeps its object alive: those cases are never released
//     (they leak, exactly like every binding did in MKOD 1.0.5).
//
// `return s` moves the object to the caller instead of releasing it, so
// returning a local costs no copy. Values stored into a field or an array
// element are copied (`cloneValue`), which is why a stored value never aliases
// the binding it came from.
// ---------------------------------------------------------------------------
// True when some `return` of the function (or of a nested block / closure in
// it) hands out a borrowed object. The scan lives in NativeCompiler: it needs
// the escape analysis to tell a private binding (moved out) from a shared one.
// MKOD 1.0.7: `xs[i]` and `s.field` are interior pointers into the store that
// holds the value. When that store is a binding of this function, the binding is
// released at the exit, so the pointer would dangle: the `return` copies the
// value instead (`cloneValue`) and the caller owns the copy. A parameter, a
// global and a capture outlive the call, so a view of those stays borrowed.
bool NativeCompiler::returnViewOfLocal(const FuncInfo& fn, const ExprPtr& value) const {
    ExprPtr root = viewRootIdent(value);
    if (!root) return false;
    const IdentExpr* ident = static_cast<const IdentExpr*>(root.get());
    for (const ParamInfo& param : fn.params) {
        if (param.name == ident->name) return false;
    }
    if (sema_.identNames.count(ident) != 0) return false;              // a global
    if (sema_.captureIndex.count(root.get()) != 0) return false;       // a capture
    return localCanRelease(fn, ident->name, sema_.typeOf(root.get()));
}

bool NativeCompiler::returnsBorrowed(const FuncInfo& fn) const {
    auto found = borrowedReturnCache_.find(&fn);
    if (found != borrowedReturnCache_.end()) return found->second;
    bool borrowed = false;
    struct Scan {
        const NativeCompiler* self;
        const FuncInfo* fn;
        bool* borrowed;

        bool paramIsCloned(const std::string& name) const {
            for (const ParamInfo& p : fn->params) {
                if (p.name != name) continue;
                // MKOD 1.0.6 stage 1b: `self` is never cloned (it is the
                // receiver's own block), so `return self` hands out a borrowed
                // object like any other shared parameter.
                if (p.isSelf) return false;
                if (self->isStructTypeOf(p.type)) return true;
                if (self->isStringTypeOf(p.type)) return !paramIsReadOnly(*fn, p.name, &self->sema_);
                return false;
            }
            return false;
        }
        bool isParam(const std::string& name) const {
            for (const ParamInfo& p : fn->params) {
                if (p.name == name) return true;
            }
            return false;
        }
        // A value the function created itself, or a private binding it moves
        // out, belongs to nobody else; everything else keeps its owner.
        bool fresh(const ExprPtr& value) const {
            if (!value) return true;
            if (returnIsFreshValue(value)) return true;
            // MKOD 1.0.7: an element of a local array or a field of a local
            // struct dies with the binding, so the `return` copies it and the
            // caller owns the copy (see `returnViewOfLocal`).
            if (value->kind != ExprKind::Ident) return self->returnViewOfLocal(*fn, value);
            auto id = std::static_pointer_cast<IdentExpr>(value);
            if (isParam(id->name)) return paramIsCloned(id->name);
            // A global and a captured variable belong to someone else.
            if (self->sema_.identNames.count(id.get()) != 0) return false;
            if (self->sema_.captureIndex.count(value.get()) != 0) return false;
            return self->localCanRelease(*fn, id->name, makeStringType());
        }
        void block(const BlockPtr& b) {
            if (!b || *borrowed) return;
            for (const StmtPtr& stmt : b->stmts) {
                if (!stmt || *borrowed) return;
                this->stmt(stmt);
            }
        }
        void expr(const ExprPtr& e) {
            if (!e || *borrowed) return;
            if (e->kind == ExprKind::MatchExpr) {
                auto match = std::static_pointer_cast<MatchExpr>(e);
                for (const auto& arm : match->cases) expr(arm.second);
                expr(match->defaultExpr);
            }
            // A lambda runs later: its own returns do not borrow from here.
        }
        void stmt(const StmtPtr& s) {
            if (!s || *borrowed) return;
            switch (s->kind) {
                case StmtKind::Return: {
                    auto ret = std::static_pointer_cast<ReturnStmt>(s);
                    if (!fresh(ret->value)) *borrowed = true;
                    return;
                }
                case StmtKind::Let: {
                    auto let = std::static_pointer_cast<LetStmt>(s);
                    expr(let->init);
                    return;
                }
                case StmtKind::ExprStmt: {
                    auto es = std::static_pointer_cast<ExprStmt>(s);
                    expr(es->expr);
                    return;
                }
                case StmtKind::Assign: {
                    auto assign = std::static_pointer_cast<AssignStmt>(s);
                    expr(assign->value);
                    return;
                }
                case StmtKind::If: {
                    auto branch = std::static_pointer_cast<IfStmt>(s);
                    expr(branch->cond);
                    block(branch->thenBlock);
                    for (const auto& elif : branch->elifs) block(elif.second);
                    block(branch->elseBlock);
                    return;
                }
                case StmtKind::While: {
                    auto loop = std::static_pointer_cast<WhileStmt>(s);
                    expr(loop->cond);
                    block(loop->body);
                    return;
                }
                case StmtKind::For: {
                    auto loop = std::static_pointer_cast<ForStmt>(s);
                    stmt(loop->init);
                    stmt(loop->step);
                    block(loop->body);
                    return;
                }
                case StmtKind::ForIn: {
                    auto loop = std::static_pointer_cast<ForInStmt>(s);
                    block(loop->body);
                    return;
                }
                case StmtKind::Match: {
                    auto match = std::static_pointer_cast<MatchStmt>(s);
                    expr(match->value);
                    for (const auto& clause : match->cases) block(clause.body);
                    block(match->defaultBlock);
                    return;
                }
                case StmtKind::Defer: {
                    auto d = std::static_pointer_cast<DeferStmt>(s);
                    stmt(d->stmt);
                    return;
                }
                default:
                    return;
            }
        }
    };
    if (fn.decl && fn.decl->body) {
        Scan scan{this, &fn, &borrowed};
        scan.block(fn.decl->body);
    }
    borrowedReturnCache_[&fn] = borrowed;
    return borrowed;
}

bool NativeCompiler::typeIsOwning(const TypePtr& type) const {
    if (!type) return false;
    switch (type->kind) {
        case TypeKind::String:
        case TypeKind::Array:
        case TypeKind::Struct:
        case TypeKind::Function:
        case TypeKind::Option:
        case TypeKind::Result:
        case TypeKind::Interface:
        case TypeKind::Range:
        case TypeKind::Box:
        case TypeKind::Rc:
        case TypeKind::Weak:
            return true;
        case TypeKind::Enum:
            return isPayloadEnum(type);
        default:
            return false;
    }
}

void NativeCompiler::emitTempMarkToSlot(int slot) {
    runtimeCall("mk_nat_temp_mark", 0, []() {});
    storeRaxLocal(slot);
}

void NativeCompiler::emitTempReleaseToSlot(int slot) {
    runtimeCall("mk_nat_temp_release", 1, [&]() { loadRaxLocal(slot); putArg(0); });
}

void NativeCompiler::emitKeepRax() {
    // The call clobbers RAX; every caller keeps the value in RAX across it.
    pushRax();
    runtimeCall("mk_nat_temp_keep", 1, [&]() { putArg(0); });
    popRax();
}

void NativeCompiler::emitTrackRax() {
    // Idempotent in the runtime: an object already on the temp list (or a
    // pinned literal) is left alone, and RAX keeps the value.
    pushRax();
    runtimeCall("mk_nat_temp_track", 1, [&]() { putArg(0); });
    popRax();
}

void NativeCompiler::emitOwnReleaseSlot(int slot) {
    loadRaxLocal(slot);
    runtimeCall("mk_nat_own_release", 1, [&]() { putArg(0); });
}

void NativeCompiler::emitReleaseLocalsFrom(size_t fromIndex, int exceptIndex) {
    if (currentFunction_ == nullptr || inlineDepth_ > 0) return;
    for (size_t i = locals_.size(); i > fromIndex; --i) {
        const Local& local = locals_[i - 1];
        if (!local.release) continue;
        if (static_cast<int>(i - 1) == exceptIndex) continue;
        emitOwnReleaseSlot(local.offset);
    }
}

void NativeCompiler::emitReleaseTempsForExit() {
    if (funcTempMarkSlot_ >= 0) emitTempReleaseToSlot(funcTempMarkSlot_);
}

// True for an expression that may create a heap object (a call, an interpolated
// string, a string concatenation, a struct literal, a closure, a match
// expression, `?`, or a conversion to `str`). Only statements that contain one
// are bracketed by a runtime temp mark, which keeps `for i in 1..n: total += i`
// free of runtime calls.
bool NativeCompiler::exprAllocates(const ExprPtr& expr) const {
    if (!expr) return false;
    switch (expr->kind) {
        case ExprKind::InterpString:
        case ExprKind::StructInit:
        case ExprKind::Lambda:
        case ExprKind::MatchExpr:
        case ExprKind::Try:
            return true;
        case ExprKind::Call: {
            // MKOD 1.0.6: a call to a function whose body creates no heap
            // object (`echo(s)`, `sized(s)`, a pure accessor) allocates nothing
            // either, so the statement around it needs no temp mark at all.
            auto call = std::static_pointer_cast<CallExpr>(expr);
            if (exprAllocates(call->callee)) return true;
            for (const ExprPtr& arg : call->args) {
                if (exprAllocates(arg)) return true;
            }
            // MKOD 1.0.6 stage 1b: a builtin that does not hand out an owning
            // value (`len`, `to_i32`, `starts_with`, `push`, `clear`, ...) leaves
            // nothing on the temp list, so `total += sized(a) + sized(b)` in a
            // tight loop needs no mark and no release either.
            if (sema_.builtinCtors.count(call.get()) != 0) return true;
            if (sema_.builtinCalls.count(call.get()) != 0) {
                TypePtr result = sema_.typeOf(expr.get());
                return result != nullptr && typeIsOwning(result);
            }
            auto found = sema_.calls.find(call.get());
            if (found != sema_.calls.end()) {
                const CallTarget& target = found->second;
                const TypePtr result = sema_.typeOf(expr.get());
                const bool direct = target.kind == CallTarget::Kind::Function ||
                                    target.kind == CallTarget::Kind::Method ||
                                    target.kind == CallTarget::Kind::InterfaceMethod;
                if (direct && target.func != nullptr) {
                    // Only the call whose fresh result the caller takes over (the
                    // `emitTrackRax` case in compileExpr) leaves an object on the
                    // calling statement's temp list; everything else the callee
                    // created it already released at its own exit.
                    return typeIsOwning(result) && fnAllocates(*target.func) &&
                           !returnsBorrowed(*target.func);
                }
                if (target.kind == CallTarget::Kind::Indirect) return false;
                return typeIsOwning(result);
            }
            return true;
        }
        case ExprKind::Await:
            return exprAllocates(std::static_pointer_cast<AwaitExpr>(expr)->expr);
        case ExprKind::Unary:
            return exprAllocates(std::static_pointer_cast<UnaryExpr>(expr)->operand);
        case ExprKind::Binary: {
            auto bin = std::static_pointer_cast<BinaryExpr>(expr);
            TypePtr type = sema_.typeOf(expr.get());
            if (type && (isStringTypeOf(type) || isArrayTypeOf(type))) return true;
            return exprAllocates(bin->lhs) || exprAllocates(bin->rhs);
        }
        case ExprKind::Index: {
            auto index = std::static_pointer_cast<IndexExpr>(expr);
            return exprAllocates(index->base) || exprAllocates(index->index);
        }
        case ExprKind::Member:
            return exprAllocates(std::static_pointer_cast<MemberExpr>(expr)->base);
        case ExprKind::Cast: {
            auto cast = std::static_pointer_cast<CastExpr>(expr);
            if (sema_.convOf(expr.get()) == ConvKind::Str) return true;
            TypePtr type = sema_.typeOf(expr.get());
            TypePtr from = sema_.typeOf(cast->expr.get());
            if (type && from && isStringTypeOf(type) && !isStringTypeOf(from)) return true;
            return exprAllocates(cast->expr);
        }
        default:
            return false;
    }
}

// MKOD 1.0.6: true when the body of `fn` can create a heap object. A function
// that never does (a getter, a comparison helper, `echo(s)`) costs its caller
// no temp mark and no release. A function without a visible body is assumed to
// allocate, and so is one that is already being examined (recursion).
bool NativeCompiler::fnAllocates(const FuncInfo& fn) const {
    auto found = allocCache_.find(&fn);
    if (found != allocCache_.end()) return found->second;
    if (!allocInProgress_.insert(&fn).second) return true;
    bool allocates = true;
    if (!fn.isExtern && fn.decl && fn.decl->body) {
        allocates = false;
        const FuncInfo* saved = allocTarget_;
        allocTarget_ = &fn;
        for (const StmtPtr& stmt : fn.decl->body->stmts) {
            if (stmtAllocates(stmt)) {
                allocates = true;
                break;
            }
        }
        allocTarget_ = saved;
    }
    allocInProgress_.erase(&fn);
    allocCache_[&fn] = allocates;
    return allocates;
}

bool NativeCompiler::blockAllocates(const BlockPtr& block) const {
    if (!block) return false;
    for (const StmtPtr& stmt : block->stmts) {
        if (stmtAllocates(stmt)) return true;
    }
    return false;
}

bool NativeCompiler::stmtAllocates(const StmtPtr& stmt) const {
    if (!stmt) return false;
    switch (stmt->kind) {
        case StmtKind::Let: {
            auto let = std::static_pointer_cast<LetStmt>(stmt);
            // MKOD 1.0.6: the binding's own copy is taken off the temp list by
            // `mk_nat_temp_keep`, so only an init expression that allocates
            // needs a temp mark around the statement.
            return exprAllocates(let->init);
        }
        case StmtKind::ExprStmt:
            return exprAllocates(std::static_pointer_cast<ExprStmt>(stmt)->expr);
        case StmtKind::Assign: {
            auto assign = std::static_pointer_cast<AssignStmt>(stmt);
            // The copy an assignment stores is kept by compileAssign, so only
            // the value expression can leave temporaries behind.
            return exprAllocates(assign->value) || exprAllocates(assign->target);
        }
        case StmtKind::If: {
            auto s = std::static_pointer_cast<IfStmt>(stmt);
            if (exprAllocates(s->cond) || blockAllocates(s->thenBlock) || blockAllocates(s->elseBlock))
                return true;
            for (const auto& elif : s->elifs) {
                if (exprAllocates(elif.first) || blockAllocates(elif.second)) return true;
            }
            return false;
        }
        case StmtKind::While: {
            auto s = std::static_pointer_cast<WhileStmt>(stmt);
            return exprAllocates(s->cond) || blockAllocates(s->body);
        }
        case StmtKind::For: {
            auto s = std::static_pointer_cast<ForStmt>(stmt);
            return stmtAllocates(s->init) || exprAllocates(s->cond) || stmtAllocates(s->step) ||
                   blockAllocates(s->body);
        }
        case StmtKind::ForIn: {
            auto s = std::static_pointer_cast<ForInStmt>(stmt);
            return exprAllocates(s->iterable) || blockAllocates(s->body);
        }
        case StmtKind::Return: {
            auto s = std::static_pointer_cast<ReturnStmt>(stmt);
            // MKOD 1.0.6 stage 1b: while `fnAllocates` examines another function
            // the return type is that function's, not the one being compiled. An
            // owning return type means the caller may receive a fresh object; the
            // statement bracket around the `return` only needs a mark when the
            // value expression itself allocates.
            const FuncInfo* owner = allocTarget_ != nullptr ? allocTarget_ : currentFunction_;
            TypePtr type = owner ? owner->ret : nullptr;
            if (exprAllocates(s->value)) return true;
            return allocTarget_ != nullptr && typeIsOwning(type);
        }
        case StmtKind::Match: {
            auto s = std::static_pointer_cast<MatchStmt>(stmt);
            if (exprAllocates(s->value) || blockAllocates(s->defaultBlock)) return true;
            for (const CaseClause& clause : s->cases) {
                if (blockAllocates(clause.body)) return true;
            }
            return false;
        }
        case StmtKind::Defer:
            return stmtAllocates(std::static_pointer_cast<DeferStmt>(stmt)->stmt);
        default:
            return false;
    }
}

// MKOD 1.0.6: can the binding `name` be released when its scope ends? Every
// use must be a plain read: no `&name`, no raw pointer conversion (`name as ptr
// u8`, `name as ptr`), no `name` passed as a function argument and no interface
// box around it. Indexing, field reads, comparisons, interpolation, string and
// array methods and stores (`let y = name`, `x = name`) are reads: every store
// copies the value, so the copy is what escapes, not the binding.
bool NativeCompiler::localCanRelease(const FuncInfo& fn, const std::string& name,
                                     const TypePtr& type) const {
    if (name.empty() || !fn.decl || !fn.decl->body) return false;
    if (name.rfind("__", 0) == 0) return false;
    if (!typeIsOwning(type)) return false;
    struct Scan {
        const NativeCompiler* self;
        const std::string& name;
        bool escaped = false;
        // MKOD 1.0.6 stage 1b: how many places declare a binding with this name
        // (the binding itself, a `for .. in` variable, a pattern binding).
        int declarations = 0;

        const SemaResult& sema() const { return self->sema_; }

        bool mentions(const ExprPtr& e) const {
            if (!e) return false;
            switch (e->kind) {
                case ExprKind::Ident:
                    return std::static_pointer_cast<IdentExpr>(e)->name == name;
                case ExprKind::InterpString: {
                    auto in = std::static_pointer_cast<InterpStringExpr>(e);
                    for (const ExprPtr& part : in->exprs) {
                        if (mentions(part)) return true;
                    }
                    return false;
                }
                case ExprKind::Unary:
                    return mentions(std::static_pointer_cast<UnaryExpr>(e)->operand);
                case ExprKind::Binary: {
                    auto bin = std::static_pointer_cast<BinaryExpr>(e);
                    return mentions(bin->lhs) || mentions(bin->rhs);
                }
                case ExprKind::Call: {
                    auto call = std::static_pointer_cast<CallExpr>(e);
                    if (mentions(call->callee)) return true;
                    for (const ExprPtr& arg : call->args) {
                        if (mentions(arg)) return true;
                    }
                    return false;
                }
                case ExprKind::Index: {
                    auto index = std::static_pointer_cast<IndexExpr>(e);
                    return mentions(index->base) || mentions(index->index);
                }
                case ExprKind::Member:
                    return mentions(std::static_pointer_cast<MemberExpr>(e)->base);
                case ExprKind::Cast:
                    return mentions(std::static_pointer_cast<CastExpr>(e)->expr);
                case ExprKind::StructInit: {
                    auto init = std::static_pointer_cast<StructInitExpr>(e);
                    for (const FieldInit& field : init->fields) {
                        if (mentions(field.value)) return true;
                    }
                    return false;
                }
                case ExprKind::MatchExpr: {
                    auto match = std::static_pointer_cast<MatchExpr>(e);
                    if (mentions(match->value)) return true;
                    for (const auto& arm : match->cases) {
                        if (arm.first.literal && mentions(arm.first.literal)) return true;
                        if (arm.first.rangeHigh && mentions(arm.first.rangeHigh)) return true;
                        if (arm.second && mentions(arm.second)) return true;
                    }
                    return mentions(match->defaultExpr);
                }
                case ExprKind::Try:
                    return mentions(std::static_pointer_cast<TryExpr>(e)->expr);
                case ExprKind::Await:
                    return mentions(std::static_pointer_cast<AwaitExpr>(e)->expr);
                default:
                    // A lambda captures by value (cloneValue) and a literal
                    // cannot mention a binding.
                    return false;
            }
        }

        // True when `e` is `name` itself or an element / field of it.
        bool rooted(const ExprPtr& e) const {
            if (!e) return false;
            if (e->kind == ExprKind::Ident)
                return std::static_pointer_cast<IdentExpr>(e)->name == name;
            if (e->kind == ExprKind::Index)
                return rooted(std::static_pointer_cast<IndexExpr>(e)->base);
            if (e->kind == ExprKind::Member)
                return rooted(std::static_pointer_cast<MemberExpr>(e)->base);
            return false;
        }

        // A conversion of the binding itself (or of a value rooted at it, like
        // `s.f`) into a raw pointer lets the alias out of the binding.
        void checkRawConversion(const ExprPtr& value) {
            if (!value || escaped) return;
            const ConvKind conv = sema().convOf(value.get());
            if (conv != ConvKind::CStr && conv != ConvKind::VoidPtr && conv != ConvKind::Data &&
                conv != ConvKind::BytePtr) {
                return;
            }
            // MKOD 1.0.6 stage 1b: a temporary that merely mentions the binding
            // (an interpolation, a concatenation, a call result) has an object of
            // its own, so converting it is not an escape. An interface box owns a
            // copy of the struct, so boxing the binding is not one either.
            const ExprPtr source = value->kind == ExprKind::Cast
                                       ? std::static_pointer_cast<CastExpr>(value)->expr
                                       : value;
            if (rooted(source)) escaped = true;
        }

        // MKOD 1.0.7: `extern "C"` calls fill an `out` parameter during the call
        // and never keep the pointer (`mk_rt_env_get(name, &value)`), so the
        // address of a binding that is only passed to one is a borrow.
        bool externCall(const CallExpr* call) const {
            auto found = self->sema_.calls.find(call);
            return found != self->sema_.calls.end() &&
                   found->second.kind == CallTarget::Kind::Extern;
        }

        // `borrowArgument` is true for an expression that is a direct argument of
        // an extern "C" call: `&name` there is a borrow, everything else is not.
        void expr(const ExprPtr& e, bool borrowArgument = false) {
            if (!e || escaped) return;
            switch (e->kind) {
                case ExprKind::InterpString: {
                    auto in = std::static_pointer_cast<InterpStringExpr>(e);
                    for (const ExprPtr& part : in->exprs) expr(part);
                    return;
                }
                case ExprKind::Unary: {
                    auto unary = std::static_pointer_cast<UnaryExpr>(e);
                    if (unary->op == Tok::Amp && rooted(unary->operand)) {
                        // A raw pointer to the object. Handed straight to an
                        // extern "C" call it lives no longer than the call - the
                        // runtime writes the new value into the object and the
                        // binding releases it when its block ends - so only any
                        // other use keeps the object alive.
                        if (!borrowArgument) {
                            escaped = true;
                            return;
                        }
                        expr(unary->operand);   // e.g. the index of `&xs[i]`
                        return;
                    }
                    expr(unary->operand);
                    return;
                }
                case ExprKind::Binary: {
                    auto bin = std::static_pointer_cast<BinaryExpr>(e);
                    expr(bin->lhs);
                    expr(bin->rhs);
                    return;
                }
                case ExprKind::Call: {
                    auto call = std::static_pointer_cast<CallExpr>(e);
                    // MKOD 1.0.6 stage 1b: passing the value to a function is a
                    // read. The callee clones whatever it stores (a field, an
                    // element, a global, a capture), a returned pointer stays
                    // borrowed (`returnsBorrowed`), and a struct parameter is
                    // copied at entry. A raw pointer conversion of the value
                    // (`s as ptr u8`, `s as cstr`, `&s`) is still an escape:
                    // that pointer may outlive the call - except `&s` as a plain
                    // argument of an `extern "C"` call, which only fills the
                    // `out` parameter while the call runs.
                    const bool extern_ = externCall(call.get());
                    for (const ExprPtr& arg : call->args) {
                        checkRawConversion(arg);
                        expr(arg, extern_);
                    }
                    if (call->callee && call->callee->kind == ExprKind::Member) {
                        auto member = std::static_pointer_cast<MemberExpr>(call->callee);
                        expr(member->base);   // a method receiver is a read
                        return;
                    }
                    expr(call->callee);
                    return;
                }
                case ExprKind::Index: {
                    auto index = std::static_pointer_cast<IndexExpr>(e);
                    expr(index->base);
                    expr(index->index);
                    return;
                }
                case ExprKind::Member:
                    expr(std::static_pointer_cast<MemberExpr>(e)->base);
                    return;
                case ExprKind::Cast: {
                    checkRawConversion(e);
                    expr(std::static_pointer_cast<CastExpr>(e)->expr);
                    return;
                }
                case ExprKind::StructInit: {
                    auto init = std::static_pointer_cast<StructInitExpr>(e);
                    for (const FieldInit& field : init->fields) expr(field.value);
                    return;
                }
                case ExprKind::MatchExpr: {
                    auto match = std::static_pointer_cast<MatchExpr>(e);
                    expr(match->value);
                    for (const auto& arm : match->cases) {
                        if (arm.second) expr(arm.second);
                    }
                    expr(match->defaultExpr);
                    return;
                }
                case ExprKind::Try:
                    expr(std::static_pointer_cast<TryExpr>(e)->expr);
                    return;
                case ExprKind::Await:
                    expr(std::static_pointer_cast<AwaitExpr>(e)->expr);
                    return;
                default:
                    return;
            }
        }

        void block(const BlockPtr& b) {
            if (!b || escaped) return;
            for (const StmtPtr& stmt : b->stmts) {
                this->stmt(stmt);
                if (escaped) return;
            }
        }

        void stmt(const StmtPtr& s) {
            if (!s || escaped) return;
            switch (s->kind) {
                case StmtKind::Let: {
                    auto let = std::static_pointer_cast<LetStmt>(s);
                    checkRawConversion(let->init);
                    expr(let->init);
                    if (let->name == name) ++declarations;
                    return;
                }
                case StmtKind::ExprStmt:
                    expr(std::static_pointer_cast<ExprStmt>(s)->expr);
                    return;
                case StmtKind::Assign: {
                    auto assign = std::static_pointer_cast<AssignStmt>(s);
                    checkRawConversion(assign->value);
                    expr(assign->target);
                    expr(assign->value);
                    return;
                }
                case StmtKind::If: {
                    auto branch = std::static_pointer_cast<IfStmt>(s);
                    expr(branch->cond);
                    block(branch->thenBlock);
                    for (const auto& elif : branch->elifs) {
                        expr(elif.first);
                        block(elif.second);
                    }
                    block(branch->elseBlock);
                    return;
                }
                case StmtKind::While: {
                    auto loop = std::static_pointer_cast<WhileStmt>(s);
                    expr(loop->cond);
                    block(loop->body);
                    return;
                }
                case StmtKind::For: {
                    auto loop = std::static_pointer_cast<ForStmt>(s);
                    stmt(loop->init);
                    expr(loop->cond);
                    stmt(loop->step);
                    block(loop->body);
                    return;
                }
                case StmtKind::ForIn: {
                    auto loop = std::static_pointer_cast<ForInStmt>(s);
                    // MKOD 1.0.6 stage 1b: the declaration of the binding itself
                    // (`for c in ...` when we are scanning `c`) is not an escape -
                    // the loop variable is released at the end of every iteration.
                    if (loop->varName == name) ++declarations;
                    expr(loop->iterable);
                    block(loop->body);
                    return;
                }
                case StmtKind::Return: {
                    auto ret = std::static_pointer_cast<ReturnStmt>(s);
                    // `return s` moves the object out (the return path skips the
                    // release), so only a raw pointer conversion escapes here.
                    checkRawConversion(ret->value);
                    expr(ret->value);
                    return;
                }
                case StmtKind::Match: {
                    auto match = std::static_pointer_cast<MatchStmt>(s);
                    expr(match->value);
                    for (const CaseClause& clause : match->cases) {
                        if (clause.pattern.bindingName == name) ++declarations;
                        block(clause.body);
                    }
                    block(match->defaultBlock);
                    return;
                }
                case StmtKind::Defer:
                    stmt(std::static_pointer_cast<DeferStmt>(s)->stmt);
                    return;
                default:
                    return;
            }
        }
    } scan{this, name};
    scan.block(fn.decl->body);
    return !scan.escaped;
}

int NativeCompiler::internImport(const std::string& dllName, const std::string& functionName) {
    const std::string key = lowerText(dllName) + "!" + functionName;
    auto found = importIndex_.find(key);
    if (found != importIndex_.end()) return found->second;
    int dllIndex = -1;
    for (size_t i = 0; i < imports_.size(); ++i) {
        if (lowerText(imports_[i].name) == lowerText(dllName)) { dllIndex = static_cast<int>(i); break; }
    }
    if (dllIndex < 0) {
        dllIndex = static_cast<int>(imports_.size());
        imports_.push_back(ImportDll{dllName, {}});
    }
    const int slot = static_cast<int>(importSlots_.size());
    importSlots_.push_back(ImportSlot{dllIndex, functionName, 0});
    imports_[static_cast<size_t>(dllIndex)].funcs.push_back(ImportFunc{functionName, slot});
    importIndex_[key] = slot;
    return slot;
}

int NativeCompiler::internString(const std::string& text) {
    auto found = stringIndex_.find(text);
    if (found != stringIndex_.end()) return found->second;
    const int index = static_cast<int>(strings_.size());
    strings_.push_back(text);
    stringIndex_[text] = index;
    return index;
}

// MKOD 1.0.2: one 8-byte .data cell per string literal holds the shared
// std::string* once the literal has been evaluated for the first time.
int NativeCompiler::internLitSlot(const std::string& text) {
    for (size_t i = 0; i < litSlotText_.size(); ++i) {
        if (litSlotText_[i] == text) return static_cast<int>(i);
    }
    litSlotText_.push_back(text);
    return static_cast<int>(litSlotText_.size() - 1);
}

// MKOD 1.0.6 stage 1b: "<file.mkod>:<line>:<col>|<fn>" for the runtime `*_at` helpers.
int NativeCompiler::internDesc(const std::vector<int64_t>& words) {
    std::string key;
    for (int64_t word : words) {
        key += std::to_string(word);
        key += ',';
    }
    auto found = descIndex_.find(key);
    if (found != descIndex_.end()) return found->second;
    const int index = static_cast<int>(descs_.size());
    descs_.push_back(words);
    descIndex_[key] = index;
    return index;
}

// Descriptor of a block type: slot 0 of the table is the slot count, slot 1 + i
// is the kind of slot i (0 scalar, 2 an owned heap object).
int NativeCompiler::descForType(const TypePtr& type) {
    if (!type) return -1;
    switch (type->kind) {
        case TypeKind::Struct: {
            const auto* info = static_cast<const StructInfo*>(type->decl);
            const size_t slots = info == nullptr ? 0 : info->fields.size();
            std::vector<int64_t> words;
            words.push_back(static_cast<int64_t>(slots));
            for (size_t i = 0; i < slots; ++i) {
                words.push_back(typeIsOwning(info->fields[i].type) ? 2 : 0);
            }
            return internDesc(words);
        }
        case TypeKind::Function: {
            // {code, environment}: the environment block is shared by every
            // closure value that points at it.
            return internDesc({2, 0, 1});
        }
        case TypeKind::Option: {
            return internDesc({2, 0, typeIsOwning(type->elem) ? 2 : 0});
        }
        case TypeKind::Result: {
            return internDesc({3, 0, typeIsOwning(type->elem) ? 2 : 0,
                               typeIsOwning(type->elem2) ? 2 : 0});
        }
        case TypeKind::Interface: {
            // {data, tag}: the box owns its copy of the struct.
            return internDesc({2, 2, 0});
        }
        case TypeKind::Range:
            return internDesc({2, 0, 0});
        // MKOD 1.0.6 stage 3: a `Box<T>` is a one-slot block `{value}`; an
        // `Rc<T>` control block is `{weak count, value}`. A `Weak<T>` handle is
        // allocated by the runtime itself (see mk_nat_rc_downgrade).
        case TypeKind::Box:
            return internDesc({1, typeIsOwning(type->elem) ? 2 : 0});
        case TypeKind::Rc:
            return internDesc({2, 0, typeIsOwning(type->elem) ? 2 : 0});
        default:
            // A payload enum carries the descriptor of its variant in the block
            // header (see descForEnumVariant); everything else is not a block.
            return -1;
    }
}

int NativeCompiler::descForEnumVariant(const TypePtr& type, int variant) {
    if (!isPayloadEnum(type)) return -1;
    const auto* info = static_cast<const EnumInfo*>(type->decl);
    if (info == nullptr || variant < 0 || static_cast<size_t>(variant) >= info->variants.size())
        return -1;
    const VariantInfo& v = info->variants[static_cast<size_t>(variant)];
    std::vector<int64_t> words;
    words.push_back(1 + info->payloadSlots);
    words.push_back(0);   // the tag
    for (int i = 0; i < info->payloadSlots; ++i) {
        const bool owning = static_cast<size_t>(i) < v.payloadTypes.size() &&
                            typeIsOwning(v.payloadTypes[i]);
        words.push_back(owning ? 2 : 0);
    }
    return internDesc(words);
}

int NativeCompiler::descForCaptureList(const std::vector<CaptureInfo>& caps) {
    std::vector<int64_t> words;
    words.push_back(static_cast<int64_t>(caps.size()));
    for (const CaptureInfo& cap : caps) words.push_back(typeIsOwning(cap.type) ? 2 : 0);
    return internDesc(words);
}

int NativeCompiler::descForRange() { return internDesc({2, 0, 0}); }

int NativeCompiler::descForInterface() { return internDesc({2, 2, 0}); }

int NativeCompiler::descForClosure() { return internDesc({2, 0, 1}); }

// MKOD 1.0.6 stage 1b: a new array of struct values gets the descriptor of its
// element struct, so its elements' owning fields are released with the array.
void NativeCompiler::emitNewArray(const TypePtr& arrayType) {
    TypePtr elem = arrayType ? arrayType->elem : nullptr;
    const int kind = elementKind(elem);
    if (isStructTypeOf(elem)) {
        const int desc = descForType(elem);
        runtimeCall("mk_nat_arr_new_desc", 2, [&]() {
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(0);
            emitDescArgIndex(desc, 1);
        });
        return;
    }
    runtimeCall("mk_nat_arr_new", 1, [&]() {
        movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(0);
    });
}

void NativeCompiler::emitDescArgIndex(int index, int slot) {
    if (index < 0) {
        xorEaxEax();
        putArg(slot);
        return;
    }
    const size_t at = leaRegRip(RAX);
    descFixes_.push_back({at, index});
    putArg(slot);
}

void NativeCompiler::emitDescArg(const TypePtr& type, int slot) {
    emitDescArgIndex(descForType(type), slot);
}

// MKOD 1.0.2: "<file.mkod>:<line>:<col>|<fn>" for the runtime `*_at` helpers.
std::string NativeCompiler::siteKey(const SourceLoc& loc) const {
    if (loc.file.empty()) return std::string();
    std::string out = loc.file + ":" + std::to_string(loc.line) + ":" +
                      std::to_string(loc.column) + "|";
    if (currentFunction_ != nullptr && !currentFunction_->name.empty())
        out += currentFunction_->name;
    return out;
}

// Loads the pointer to the interned site string into `slot` (null when the
// node has no source location).
void NativeCompiler::emitSiteArg(const std::string& key, int slot) {
    if (key.empty()) {
        xorEaxEax();
        putArg(slot);
        return;
    }
    const int index = internString(key);
    const size_t at = leaRegRip(RAX);
    stringFixes_.push_back({at, index});
    putArg(slot);
}

void NativeCompiler::emitCallImport(int slot) {
    u8(0xFF); u8(0x15);
    const size_t at = here();
    u32(0);
    iatFixes_.push_back({at, slot});
}

void NativeCompiler::emitCallFunction(const FuncInfo* target) {
    // MKOD 1.0.5 stage 5: a lambda reads its environment pointer from R10, so a
    // direct call (never produced for a source-level lambda, but possible for
    // one reached through the function pool) passes a null environment.
    if (target != nullptr && target->isLambda) {
        xorEaxEax();
        movRegReg(R10, RAX);
    }
    u8(0xE8);
    const size_t at = here();
    u32(0);
    callFixes_.push_back({at, target});
}

void NativeCompiler::emitLoadFuncAddress(const FuncInfo* target) {
    // MKOD 1.0.5 stage 5: a function value is a {code, env} fat pointer, so a
    // named function becomes a closure with a null environment.
    const int slot = allocTemp();
    runtimeCall("mk_nat_block_alloc", 2, [&]() {
        movRegImm64(RAX, 16); putArg(0);
        emitDescArgIndex(descForClosure(), 1);
    });
    storeRaxLocal(slot);
    const size_t at = leaRegRip(RAX);
    addrFixes_.push_back({at, target});
    loadRegMem64(RCX, RBP, -slot);
    storeRegMem64(RCX, 0, RAX);
    xorEaxEax();
    loadRegMem64(RCX, RBP, -slot);
    storeRegMem64(RCX, 8, RAX);
    loadRaxLocal(slot);
}

// MKOD 1.0.5 stage 5: loads the value a closure captures into RAX. When the
// enclosing function is itself a lambda that captured the same name, the value
// is forwarded from its own environment; otherwise it is a local of the
// enclosing function (or `self`).
bool NativeCompiler::emitCaptureValue(const CaptureInfo& cap) {
    if (currentLambda_ != nullptr && envLocal_ >= 0) {
        auto found = sema_.lambdaCaptures.find(currentLambda_);
        if (found != sema_.lambdaCaptures.end()) {
            for (size_t i = 0; i < found->second.size(); ++i) {
                if (found->second[i].name != cap.name) continue;
                loadRaxLocal(envLocal_);
                loadRegMem64(RAX, RAX, static_cast<int32_t>(i * 8));
                origin_ = StrOrigin::Unknown;
                return true;
            }
        }
    }
    const int offset = findLocal(cap.name == "self" ? std::string("self") : cap.name);
    if (offset < 0) {
        return fail("native backend: cannot capture '" + cap.name + "'");
    }
    loadRaxLocal(offset);
    origin_ = StrOrigin::Unknown;
    return true;
}

// MKOD 1.0.5 stage 5: an extern "C" parameter of function type keeps the plain C
// function-pointer ABI (mk_thread_spawn takes a bare code address), so the
// closure in `slot` is replaced by its code pointer. A closure that captured
// values has no C equivalent and panics; a null value passes a null pointer.
bool NativeCompiler::emitRawFnFromSlot(int slot, const SourceLoc& loc) {
    const int storeNull = newLabel();
    const int takeCode = newLabel();
    const int done = newLabel();
    loadRaxLocal(slot);
    testRaxRax();
    jumpIfZero(storeNull);
    loadRegMem64(RCX, RAX, 8);   // environment pointer
    movRegReg(RAX, RCX);
    testRaxRax();
    jumpIfZero(takeCode);
    {
        const std::string site = siteKey(loc);
        runtimeCall("mk_rt_panic_extern_closure", 1, [&]() { emitSiteArg(site, 0); });
    }
    bindLabel(takeCode);
    loadRaxLocal(slot);
    loadRegMem64(RAX, RAX, 0);   // code pointer
    storeRaxLocal(slot);
    jumpTo(done);
    bindLabel(storeNull);
    xorEaxEax();
    storeRaxLocal(slot);
    bindLabel(done);
    origin_ = StrOrigin::Unknown;
    return true;
}

void NativeCompiler::emitCallAlignment(bool& padded) {
    padded = (stackWords_ % 2) != 0;
    if (padded) { subRsp(8); ++stackWords_; }
    subRsp(32); stackWords_ += 4;
}
void NativeCompiler::emitCallAlignmentEnd(bool padded) {
    addRsp(32); stackWords_ -= 4;
    if (padded) { addRsp(8); --stackWords_; }
}

int NativeCompiler::allocLocal(const std::string& name, const TypePtr& type) {
    const int offset = 8 + static_cast<int>(locals_.size()) * 8;
    if (offset > 0x3E00) { fail("native backend: too many local variables"); return -1; }
    if (offset > maxLocalOffset_) maxLocalOffset_ = offset;
    locals_.push_back(Local{name, offset, type});
    return offset;
}

int NativeCompiler::allocTemp() {
    return allocLocal("__mkot_" + std::to_string(tempCounter_++), nullptr);
}

int NativeCompiler::findLocal(const std::string& name) const {
    for (size_t i = locals_.size(); i > 0; --i) {
        if (locals_[i - 1].name == name) return locals_[i - 1].offset;
    }
    return -1;
}

bool NativeCompiler::localIsReference(const std::string& name) const {
    for (size_t i = locals_.size(); i > 0; --i) {
        if (locals_[i - 1].name == name) {
            const TypePtr& type = locals_[i - 1].type;
            return type != nullptr && type->kind == TypeKind::Reference;
        }
    }
    return false;
}

const GlobalInfo* NativeCompiler::lookupGlobal(const std::string& emitName) const {
    auto found = globalsByEmit_.find(emitName);
    return found == globalsByEmit_.end() ? nullptr : found->second;
}

int NativeCompiler::beginCall(int nArgs) {
    int areaWords = 4 + (nArgs > 4 ? nArgs - 4 : 0);
    if ((stackWords_ + areaWords) & 1) ++areaWords;
    subRsp(areaWords * 8);
    stackWords_ += areaWords;
    return areaWords;
}
void NativeCompiler::endCall(int areaWords) {
    addRsp(areaWords * 8);
    stackWords_ -= areaWords;
}
void NativeCompiler::putArg(int slot) { storeRaxRsp(slot * 8); }
void NativeCompiler::loadIntArgs(int count) {
    static const int regs[4] = {RCX, RDX, R8, R9};
    for (int i = 0; i < count && i < 4; ++i) loadRegMem64(regs[i], RSP, i * 8);
}
void NativeCompiler::loadWin64Args(const std::vector<TypePtr>& params) {
    static const int regs[4] = {RCX, RDX, R8, R9};
    for (size_t i = 0; i < params.size() && i < 4; ++i) {
        const TypePtr& type = params[i];
        if (type && type->kind == TypeKind::Float) {
            loadRaxRsp(static_cast<int>(i) * 8);
            loadXmmGpr(static_cast<int>(i), RAX, type->bits != 32);
        } else {
            loadRegMem64(regs[i], RSP, static_cast<int>(i) * 8);
        }
    }
}

TypePtr NativeCompiler::enumBase(const TypePtr& t) {
    if (!t || t->kind != TypeKind::Enum) return nullptr;
    const auto* info = static_cast<const EnumInfo*>(t->decl);
    if (info != nullptr && info->base) return info->base;
    return nullptr;
}

int NativeCompiler::elementKind(const TypePtr& elem) {
    if (!elem) return 0;
    switch (elem->kind) {
        case TypeKind::Bool: return 0;
        case TypeKind::Char: return 1;
        case TypeKind::Int:
            if (elem->bits <= 8) return 1;
            if (elem->bits <= 16) return 3;
            if (elem->bits <= 32) return 5;
            return 7;
        case TypeKind::Uint:
            if (elem->bits <= 8) return 0;
            if (elem->bits <= 16) return 2;
            if (elem->bits <= 32) return 4;
            return 6;
        case TypeKind::Float: return elem->bits <= 32 ? 8 : 9;
        case TypeKind::String: return 10;
        case TypeKind::Struct: {
            // MKOD 1.0.6: a struct element keeps its fields inline in the array
            // (`kStructKindBase + slots` in the runtime), so `arr` is a
            // contiguous run of field blocks and converts to `ptr T`.
            const auto* info = static_cast<const StructInfo*>(elem->decl);
            int slots = info == nullptr ? 1 : static_cast<int>(info->fields.size());
            if (slots < 1) slots = 1;
            return 100 + slots;
        }
        case TypeKind::Enum: {
            // MKOD 1.0.5 stage 3(b): an enum with data is a block pointer; the
            // array owns those blocks since MKOD 1.0.6 stage 1b.
            if (isPayloadEnum(elem)) return 12;
            TypePtr base = enumBase(elem);
            return base ? elementKind(base) : 5;
        }
        case TypeKind::Array:
        case TypeKind::Function:
        case TypeKind::Option:
        case TypeKind::Result:
        case TypeKind::Interface:
        case TypeKind::Range:
        case TypeKind::Box:
        case TypeKind::Rc:
        case TypeKind::Weak:
            // MKOD 1.0.6 stage 1b: the element owns a heap object (K_OBJ), so
            // the array releases it when it is destroyed, cleared or shrunk.
            return 12;
        case TypeKind::Pointer: return 11;
        default: return 11;
    }
}

bool NativeCompiler::isPayloadEnum(const TypePtr& t) {
    if (!t || t->kind != TypeKind::Enum || t->decl == nullptr) return false;
    const auto* info = static_cast<const EnumInfo*>(t->decl);
    return info != nullptr && info->hasPayload;
}

// MKOD 1.0.5 stage 3(b): a payload enum is a heap block `{tag, payload...}`.
int NativeCompiler::enumBlockSize(const TypePtr& t) const {
    if (!isPayloadEnum(t)) return 8;
    const auto* info = static_cast<const EnumInfo*>(t->decl);
    return 8 * (1 + info->payloadSlots);
}

bool NativeCompiler::compileEnumCtor(const EnumCtorInfo& ctor, const std::vector<ExprPtr>& args) {
    if (ctor.info == nullptr || ctor.variant < 0 ||
        static_cast<size_t>(ctor.variant) >= ctor.info->variants.size())
        return fail("native backend: unresolved enum constructor");
    const VariantInfo& v = ctor.info->variants[static_cast<size_t>(ctor.variant)];
    const int size = 8 * (1 + ctor.info->payloadSlots);
    std::vector<int> slots;
    for (size_t i = 0; i < args.size() && i < v.payloadTypes.size(); ++i) {
        if (!compileExprCoerced(args[i], v.payloadTypes[i])) return false;
        cloneValue(v.payloadTypes[i]);
        // MKOD 1.0.6 stage 1b: the payload slot owns the value, so it is taken
        // off the temp list when the expression handed out a temporary.
        if (typeIsOwning(v.payloadTypes[i]) && exprAllocates(args[i])) emitKeepRax();
        const int slot = allocTemp();
        storeRaxLocal(slot);
        slots.push_back(slot);
    }
    // MKOD 1.0.6 stage 1b: the block carries the descriptor of this variant, so
    // the payload slots it owns are released with it.
    std::vector<int64_t> descWords;
    descWords.push_back(1 + ctor.info->payloadSlots);
    descWords.push_back(0);   // the tag
    for (int i = 0; i < ctor.info->payloadSlots; ++i) {
        const bool owning = static_cast<size_t>(i) < v.payloadTypes.size() &&
                            typeIsOwning(v.payloadTypes[i]);
        descWords.push_back(owning ? 2 : 0);
    }
    const int variantDesc = internDesc(descWords);
    runtimeCall("mk_nat_block_alloc", 2, [&]() {
        movRegImm64(RAX, static_cast<uint64_t>(size));
        putArg(0);
        emitDescArgIndex(variantDesc, 1);
    });
    const int blockSlot = allocTemp();
    storeRaxLocal(blockSlot);
    loadRegMem64(RCX, RBP, -blockSlot);
    movRegImm64(RAX, static_cast<uint64_t>(v.value));
    storeRegMem64(RCX, 0, RAX);
    for (size_t i = 0; i < slots.size(); ++i) {
        loadRegMem64(RCX, RBP, -blockSlot);
        loadRaxLocal(slots[i]);
        storeRegMem64(RCX, static_cast<int32_t>(8 * (i + 1)), RAX);
    }
    loadRaxLocal(blockSlot);
    return true;
}

// MKOD 1.0.5 stage 3(b): after a payload pattern matched, copy each bound value
// into its own local (`case Circle(r):`).
bool NativeCompiler::bindCasePayload(const CasePattern& pattern, int subjectSlot,
                                     const TypePtr& subjectT) {
    if (pattern.kind != PatternKind::EnumVariant || pattern.bindings.empty()) return true;
    if (!isPayloadEnum(subjectT)) return true;
    const auto* info = static_cast<const EnumInfo*>(subjectT->decl);
    const VariantInfo* v = info ? info->findVariant(pattern.variant) : nullptr;
    if (v == nullptr) return true;
    for (size_t i = 0; i < pattern.bindings.size() && i < v->payloadTypes.size(); ++i) {
        if (pattern.bindings[i].empty()) continue;   // '_'
        loadRaxLocal(subjectSlot);
        loadRegMem64(RAX, RAX, static_cast<int32_t>(8 * (i + 1)));
        origin_ = StrOrigin::Unknown;
        cloneValue(v->payloadTypes[i]);
        // MKOD 1.0.6 stage 1b: the bound value is a copy owned by the new local.
        const bool owning = typeIsOwning(v->payloadTypes[i]);
        const int offset = allocLocal(pattern.bindings[i], v->payloadTypes[i]);
        if (offset < 0) return false;
        storeRaxLocal(offset);
        if (owning && currentFunction_ != nullptr && inlineDepth_ == 0)
            locals_.back().release =
                localCanRelease(*currentFunction_, pattern.bindings[i], v->payloadTypes[i]);
    }
    return true;
}

int NativeCompiler::structSize(const TypePtr& t) {
    if (!t) return 8;
    if (t->kind == TypeKind::Pointer && t->elem) return structSize(t->elem);
    if (t->kind != TypeKind::Struct) return 8;
    const auto* info = static_cast<const StructInfo*>(t->decl);
    if (info == nullptr) return 8;
    return static_cast<int>(info->fields.size() * 8);
}

TypePtr NativeCompiler::arithmeticCommon(const TypePtr& a, const TypePtr& b) {
    if (isFloatTypeOf(a) || isFloatTypeOf(b)) {
        const int bits = (isFloatTypeOf(a) && a->bits == 64) || (isFloatTypeOf(b) && b->bits == 64) ? 64 : 32;
        return makeFloatType(bits);
    }
    TypePtr ea = isEnumTypeOf(a) ? enumBase(a) : a;
    TypePtr eb = isEnumTypeOf(b) ? enumBase(b) : b;
    if (!ea) ea = makeIntType(32, true);
    if (!eb) eb = makeIntType(32, true);
    int bits = 32;
    if (ea->kind == TypeKind::Int || ea->kind == TypeKind::Uint) bits = std::max(bits, ea->bits);
    if (eb->kind == TypeKind::Int || eb->kind == TypeKind::Uint) bits = std::max(bits, eb->bits);
    const bool aUns = ea->kind == TypeKind::Uint;
    const bool bUns = eb->kind == TypeKind::Uint;
    // Match C++ usual arithmetic conversions (the MSVC backend emits C++):
    // a mixed signed/unsigned expression is evaluated as unsigned.
    return makeIntType(bits, !(aUns || bUns));
}

bool NativeCompiler::writePe() {
    const uint32_t kSectionAlign = 0x1000;
    const uint32_t kFileAlign = 0x200;
    const uint32_t kHeadersSize = 0x200;
    const uint32_t textRva = 0x1000;
    const uint32_t textVirtualSize = static_cast<uint32_t>(std::max<size_t>(code_.size(), 1));
    const uint32_t textRawSize = alignUp(textVirtualSize, kFileAlign);
    const uint32_t dataRva = alignUp(textRva + textVirtualSize, kSectionAlign);

    const size_t descriptorCount = imports_.size() + 1;
    const uint32_t descriptorsSize = static_cast<uint32_t>(descriptorCount * 20);
    std::vector<uint32_t> iatOffset(imports_.size(), 0);
    uint32_t cursor = descriptorsSize;
    for (size_t d = 0; d < imports_.size(); ++d) {
        iatOffset[d] = cursor;
        cursor += static_cast<uint32_t>((imports_[d].funcs.size() + 1) * 8);
    }
    std::vector<uint32_t> hintOffset(importSlots_.size(), 0);
    for (size_t d = 0; d < imports_.size(); ++d) {
        for (const ImportFunc& f : imports_[d].funcs) {
            hintOffset[static_cast<size_t>(f.slot)] = cursor;
            cursor += 2 + static_cast<uint32_t>(f.name.size()) + 1;
            cursor = alignUp(cursor, 2);
        }
    }
    std::vector<uint32_t> dllNameOffset(imports_.size(), 0);
    for (size_t d = 0; d < imports_.size(); ++d) {
        dllNameOffset[d] = cursor;
        cursor += static_cast<uint32_t>(imports_[d].name.size()) + 1;
    }
    std::vector<uint32_t> stringOffset(strings_.size(), 0);
    for (size_t s = 0; s < strings_.size(); ++s) {
        stringOffset[s] = cursor;
        cursor += static_cast<uint32_t>(strings_[s].size()) + 1;
    }
    cursor = alignUp(cursor, 8);
    std::vector<uint32_t> globalOffset(globals_.size(), 0);
    for (size_t g = 0; g < globals_.size(); ++g) {
        globalOffset[g] = cursor;
        cursor += 8;
    }
    std::vector<uint32_t> litSlotOffset(litSlotText_.size(), 0);
    for (size_t l = 0; l < litSlotText_.size(); ++l) {
        litSlotOffset[l] = cursor;
        cursor += 8;
    }
    cursor = alignUp(cursor, 8);
    // MKOD 1.0.6 stage 1b: the slot descriptors of the block types the program
    // uses (see the runtime's ObjHeader).
    std::vector<uint32_t> descOffset(descs_.size(), 0);
    for (size_t d = 0; d < descs_.size(); ++d) {
        descOffset[d] = cursor;
        cursor += static_cast<uint32_t>(descs_[d].size() * 8);
    }
    const uint32_t dataVirtualSize = std::max<uint32_t>(cursor, 1);
    const uint32_t dataRawSize = alignUp(dataVirtualSize, kFileAlign);
    std::vector<uint8_t> data(dataVirtualSize, 0);
    for (size_t d = 0; d < imports_.size(); ++d) {
        const size_t base = d * 20;
        putU32(data, base + 12, dataRva + dllNameOffset[d]);
        putU32(data, base + 16, dataRva + iatOffset[d]);
        for (size_t i = 0; i < imports_[d].funcs.size(); ++i) {
            const ImportFunc& f = imports_[d].funcs[i];
            importSlots_[static_cast<size_t>(f.slot)].iatRva =
                dataRva + iatOffset[d] + static_cast<uint32_t>(i * 8);
            putU32(data, iatOffset[d] + i * 8, dataRva + hintOffset[static_cast<size_t>(f.slot)]);
        }
    }
    for (size_t d = 0; d < imports_.size(); ++d) {
        const std::string& dllName = imports_[d].name;
        std::memcpy(data.data() + dllNameOffset[d], dllName.data(), dllName.size());
    }
    for (size_t d = 0; d < imports_.size(); ++d) {
        for (const ImportFunc& f : imports_[d].funcs) {
            const uint32_t at = hintOffset[static_cast<size_t>(f.slot)];
            putU16(data, at, 0);
            std::memcpy(data.data() + at + 2, f.name.data(), f.name.size());
        }
    }
    for (size_t s = 0; s < strings_.size(); ++s) {
        std::memcpy(data.data() + stringOffset[s], strings_[s].data(), strings_[s].size());
    }
    for (size_t d = 0; d < descs_.size(); ++d) {
        for (size_t i = 0; i < descs_[d].size(); ++i) {
            const int64_t word = descs_[d][i];
            std::memcpy(data.data() + descOffset[d] + i * 8, &word, sizeof(word));
        }
    }
    stringRvas_.resize(strings_.size(), 0);
    for (size_t s = 0; s < strings_.size(); ++s) stringRvas_[s] = dataRva + stringOffset[s];
    for (const IatFix& fix : iatFixes_) {
        if (fix.slot < 0 || static_cast<size_t>(fix.slot) >= importSlots_.size())
            return fail("native backend internal error: bad import slot");
        const int32_t disp = static_cast<int32_t>(importSlots_[static_cast<size_t>(fix.slot)].iatRva) -
                             static_cast<int32_t>(textRva + fix.dispOffset + 4);
        putU32(code_, fix.dispOffset, static_cast<uint32_t>(disp));
    }
    for (const StringFix& fix : stringFixes_) {
        if (fix.index < 0 || static_cast<size_t>(fix.index) >= stringOffset.size())
            return fail("native backend internal error: bad string index");
        const int32_t disp = static_cast<int32_t>(dataRva + stringOffset[static_cast<size_t>(fix.index)]) -
                             static_cast<int32_t>(textRva + fix.dispOffset + 4);
        putU32(code_, fix.dispOffset, static_cast<uint32_t>(disp));
    }
    for (const GlobalFix& fix : globalFixes_) {
        if (fix.index < 0 || static_cast<size_t>(fix.index) >= globalOffset.size())
            return fail("native backend internal error: bad global index");
        const int32_t disp = static_cast<int32_t>(dataRva + globalOffset[static_cast<size_t>(fix.index)]) -
                             static_cast<int32_t>(textRva + fix.dispOffset + 4);
        putU32(code_, fix.dispOffset, static_cast<uint32_t>(disp));
    }
    for (const LitSlotFix& fix : litSlotFixes_) {
        if (fix.index < 0 || static_cast<size_t>(fix.index) >= litSlotOffset.size())
            return fail("native backend internal error: bad literal slot index");
        const int32_t disp = static_cast<int32_t>(dataRva + litSlotOffset[static_cast<size_t>(fix.index)]) -
                             static_cast<int32_t>(textRva + fix.dispOffset + 4);
        putU32(code_, fix.dispOffset, static_cast<uint32_t>(disp));
    }
    for (const DescFix& fix : descFixes_) {
        if (fix.index < 0 || static_cast<size_t>(fix.index) >= descOffset.size())
            return fail("native backend internal error: bad descriptor index");
        const int32_t disp = static_cast<int32_t>(dataRva + descOffset[static_cast<size_t>(fix.index)]) -
                             static_cast<int32_t>(textRva + fix.dispOffset + 4);
        putU32(code_, fix.dispOffset, static_cast<uint32_t>(disp));
    }

    // MKOD 1.0.2: PE resources (version info, manifest, optional icon).
    std::string exeName = std::filesystem::path(outputPath_).filename().string();
    const size_t exeDot = exeName.rfind('.');
    if (exeDot != std::string::npos && exeDot > 0) exeName = exeName.substr(0, exeDot);

    std::vector<ResEntry> resources;
    {
        ResEntry version;
        version.typeId = RT_VERSION_ID;
        version.nameId = 1;
        version.data = buildVersionInfo(options_, exeName);
        resources.push_back(std::move(version));
    }
    {
        ResEntry manifest;
        manifest.typeId = RT_MANIFEST_ID;
        manifest.nameId = 1;
        std::string text;
        if (!options_.manifest.empty()) {
            std::vector<uint8_t> raw;
            if (!readBinaryFile(options_.manifest, raw))
                return fail("native backend: cannot read manifest '" + options_.manifest + "'");
            text.assign(raw.begin(), raw.end());
        } else {
            text = defaultManifest(exeName, options_.fileVersion);
        }
        manifest.data.assign(text.begin(), text.end());
        resources.push_back(std::move(manifest));
    }
    if (!options_.icon.empty()) {
        std::string iconError;
        if (!addIconResources(options_.icon, resources, iconError))
            return fail("native backend: " + iconError);
    }
    const uint32_t rsrcRva = alignUp(dataRva + dataVirtualSize, kSectionAlign);
    std::vector<uint8_t> rsrc = buildResourceSection(resources, rsrcRva);
    const uint32_t rsrcVirtualSize = static_cast<uint32_t>(rsrc.size());
    const uint32_t rsrcRawSize = alignUp(rsrcVirtualSize, kFileAlign);

    const uint32_t sizeOfImage = alignUp(rsrcRva + rsrcVirtualSize, kSectionAlign);
    const uint32_t dataRawOffset = kHeadersSize + textRawSize;
    const uint32_t rsrcRawOffset = dataRawOffset + dataRawSize;
    const uint32_t fileSize = rsrcRawOffset + rsrcRawSize;
    std::vector<uint8_t> image(fileSize, 0);
    image[0] = 'M'; image[1] = 'Z';
    putU32(image, 0x3C, 0x40);
    image[0x40] = 'P'; image[0x41] = 'E';
    putU16(image, 0x44, 0x8664);
    putU16(image, 0x46, 3);  // .text, .data, .rsrc
    putU32(image, 0x48, deterministicTimestamp());  // TimeDateStamp: SOURCE_DATE_EPOCH or 0
    putU16(image, 0x54, 0xF0);
    putU16(image, 0x56, 0x0023);
    const size_t opt = 0x58;
    putU16(image, opt + 0, 0x20B);
    image[opt + 2] = 1;
    putU32(image, opt + 4, textRawSize);
    putU32(image, opt + 8, dataRawSize + rsrcRawSize);
    putU32(image, opt + 16, textRva);
    putU32(image, opt + 20, textRva);
    putU32(image, opt + 24, 0);
    putU32(image, opt + 28, 1);
    putU32(image, opt + 32, kSectionAlign);
    putU32(image, opt + 36, kFileAlign);
    putU16(image, opt + 40, 6);
    putU16(image, opt + 48, 6);
    putU32(image, opt + 56, sizeOfImage);
    putU32(image, opt + 60, kHeadersSize);
    putU32(image, opt + 64, 0);  // CheckSum, patched once the image is complete
    putU16(image, opt + 68, options_.subsystem == "windows" ? 2 : 3);  // Subsystem
    putU16(image, opt + 70, 0x0160);  // DllCharacteristics: HIGH_ENTROPY_VA|DYNAMIC_BASE|NX_COMPAT
    putU32(image, opt + 72, 0x00100000u);
    putU32(image, opt + 80, 0x00001000u);
    putU32(image, opt + 88, 0x00100000u);
    putU32(image, opt + 96, 0x00001000u);
    putU32(image, opt + 108, 16);
    const size_t dataDirs = opt + 112;
    putU32(image, dataDirs + 8, dataRva);
    putU32(image, dataDirs + 12, descriptorsSize);
    putU32(image, dataDirs + 16, rsrcRva);        // resource table RVA
    putU32(image, dataDirs + 20, rsrcVirtualSize);  // resource table size
    const size_t textHeader = opt + 0xF0;
    const char textName[8] = {'.', 't', 'e', 'x', 't', 0, 0, 0};
    std::memcpy(image.data() + textHeader, textName, 8);
    putU32(image, textHeader + 8, textVirtualSize);
    putU32(image, textHeader + 12, textRva);
    putU32(image, textHeader + 16, textRawSize);
    putU32(image, textHeader + 20, kHeadersSize);
    putU32(image, textHeader + 36, 0x60000020);
    const size_t dataHeader = textHeader + 40;
    const char dataName[8] = {'.', 'd', 'a', 't', 'a', 0, 0, 0};
    std::memcpy(image.data() + dataHeader, dataName, 8);
    putU32(image, dataHeader + 8, dataVirtualSize);
    putU32(image, dataHeader + 12, dataRva);
    putU32(image, dataHeader + 16, dataRawSize);
    putU32(image, dataHeader + 20, dataRawOffset);
    putU32(image, dataHeader + 36, 0xC0000040);
    const size_t rsrcHeader = dataHeader + 40;
    const char rsrcName[8] = {'.', 'r', 's', 'r', 'c', 0, 0, 0};
    std::memcpy(image.data() + rsrcHeader, rsrcName, 8);
    putU32(image, rsrcHeader + 8, rsrcVirtualSize);
    putU32(image, rsrcHeader + 12, rsrcRva);
    putU32(image, rsrcHeader + 16, rsrcRawSize);
    putU32(image, rsrcHeader + 20, rsrcRawOffset);
    putU32(image, rsrcHeader + 36, 0x40000040);
    std::memcpy(image.data() + kHeadersSize, code_.data(), code_.size());
    std::memcpy(image.data() + dataRawOffset, data.data(), data.size());
    std::memcpy(image.data() + rsrcRawOffset, rsrc.data(), rsrc.size());
    putU32(image, opt + 64, peChecksum(image, opt + 64));

    std::error_code ec;
    std::filesystem::path target(outputPath_);
    if (target.has_parent_path()) std::filesystem::create_directories(target.parent_path(), ec);
    std::ofstream out(outputPath_, std::ios::binary | std::ios::trunc);
    if (!out) return fail("native backend: cannot create '" + outputPath_ + "'");
    out.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
    if (!out) return fail("native backend: failed while writing '" + outputPath_ + "'");
    return true;
}

void NativeCompiler::canonicalize(const TypePtr& type) {
    if (!type) return;
    // MKOD 1.0.5 stage 3(b): an enum with data is a block pointer - the value in
    // RAX must not be narrowed to the enum's base integer.
    if (isPayloadEnum(type)) return;
    TypePtr t = type;
    if (t->kind == TypeKind::Enum) {
        TypePtr base = enumBase(t);
        if (!base) { andRegImm(RAX, 0xFFFFFFFFu); return; }
        t = base;
    }
    if (t->kind == TypeKind::Bool) { andRegImm(RAX, 1); return; }
    if (t->kind == TypeKind::Char) {
        rex(true, RAX, 0, RAX); u8(0x0F); u8(0xBE); modrm(3, RAX, RAX);
        return;
    }
    if (t->kind != TypeKind::Int && t->kind != TypeKind::Uint) return;
    const bool signedTy = t->kind == TypeKind::Int;
    if (t->bits >= 64) return;
    if (t->bits > 32) return;
    if (t->bits > 16) {
        if (signedTy) { rex(true, RAX, 0, RAX); u8(0x63); modrm(3, RAX, RAX); }
        else { rex(false, RAX, 0, RAX); u8(0x89); modrm(3, RAX, RAX); }
        return;
    }
    if (t->bits > 8) {
        rex(true, RAX, 0, RAX); u8(0x0F); u8(signedTy ? 0xBF : 0xB7); modrm(3, RAX, RAX);
        return;
    }
    rex(true, RAX, 0, RAX); u8(0x0F); u8(signedTy ? 0xBE : 0xB6); modrm(3, RAX, RAX);
}

void NativeCompiler::loadRawFromRax(const TypePtr& type) {
    if (!type) return;
    TypePtr t = type;
    if (t->kind == TypeKind::Enum) {
        TypePtr base = enumBase(t);
        t = base ? base : makeIntType(32, true);
    }
    if (t->kind == TypeKind::Pointer || t->kind == TypeKind::Struct || t->kind == TypeKind::Array ||
        t->kind == TypeKind::Function || t->kind == TypeKind::String) {
        loadRegMem64(RAX, RAX, 0); return;
    }
    if (t->kind == TypeKind::Float) {
        if (t->bits == 32) loadRegMem32(RAX, RAX, 0); else loadRegMem64(RAX, RAX, 0);
        return;
    }
    if (t->kind == TypeKind::Bool || t->kind == TypeKind::Char) {
        // mod=0 -> [rax] with no displacement (mod=3 would read the register).
        rex(true, RAX, 0, RAX); u8(0x0F); u8(t->kind == TypeKind::Char ? 0xBE : 0xB6);
        modrm(0, RAX, RAX); return;
    }
    if (!isIntegerType(t)) { loadRegMem64(RAX, RAX, 0); return; }
    const bool signedTy = t->kind == TypeKind::Int;
    if (t->bits > 32) { loadRegMem64(RAX, RAX, 0); return; }
    if (t->bits > 16) {
        if (signedTy) { rex(true, RAX, 0, RAX); u8(0x63); modrm(0, RAX, RAX); }
        else loadRegMem32(RAX, RAX, 0);
        return;
    }
    if (t->bits > 8) {
        rex(true, RAX, 0, RAX); u8(0x0F); u8(signedTy ? 0xBF : 0xB7); modrm(0, RAX, RAX); return;
    }
    rex(true, RAX, 0, RAX); u8(0x0F); u8(signedTy ? 0xBE : 0xB6); modrm(0, RAX, RAX);
}

void NativeCompiler::storeRawMem(int addrReg, const TypePtr& type) {
    if (!type) return;
    TypePtr t = type;
    if (t->kind == TypeKind::Enum) { TypePtr base = enumBase(t); t = base ? base : makeIntType(32, true); }
    int size = 8;
    if (t->kind == TypeKind::Bool || t->kind == TypeKind::Char) size = 1;
    else if (t->kind == TypeKind::Float) size = t->bits == 32 ? 4 : 8;
    else if (t->kind == TypeKind::Int || t->kind == TypeKind::Uint) size = t->bits <= 8 ? 1 : (t->bits <= 16 ? 2 : (t->bits <= 32 ? 4 : 8));
    if (size == 1) storeRegMem8(addrReg, 0, RAX);
    else if (size == 2) storeRegMem16(addrReg, 0, RAX);
    else if (size == 4) storeRegMem32(addrReg, 0, RAX);
    else storeRegMem64(addrReg, 0, RAX);
}

void NativeCompiler::emitLoadRaxFromMem(int base, int32_t disp, const TypePtr& type) {
    if (!type) { loadRegMem64(RAX, base, disp); return; }
    TypePtr t = type;
    if (t->kind == TypeKind::Enum) { TypePtr b = enumBase(t); t = b ? b : makeIntType(32, true); }
    if (t->kind == TypeKind::Pointer || t->kind == TypeKind::Struct || t->kind == TypeKind::Array ||
        t->kind == TypeKind::Function || t->kind == TypeKind::String) {
        loadRegMem64(RAX, base, disp); return;
    }
    if (t->kind == TypeKind::Float) {
        if (t->bits == 32) loadRegMem32(RAX, base, disp); else loadRegMem64(RAX, base, disp);
        return;
    }
    if (t->kind == TypeKind::Bool || t->kind == TypeKind::Char) {
        rex(true, RAX, 0, base); u8(0x0F); u8(t->kind == TypeKind::Char ? 0xBE : 0xB6);
        memModrm(RAX, base, disp); return;
    }
    if (!isIntegerType(t)) { loadRegMem64(RAX, base, disp); return; }
    const bool signedTy = t->kind == TypeKind::Int;
    if (t->bits > 32) { loadRegMem64(RAX, base, disp); return; }
    if (t->bits > 16) {
        if (signedTy) { rex(true, RAX, 0, base); u8(0x63); memModrm(RAX, base, disp); }
        else loadRegMem32(RAX, base, disp);
        return;
    }
    if (t->bits > 8) {
        rex(true, RAX, 0, base); u8(0x0F); u8(signedTy ? 0xBF : 0xB7); memModrm(RAX, base, disp); return;
    }
    rex(true, RAX, 0, base); u8(0x0F); u8(signedTy ? 0xBE : 0xB6); memModrm(RAX, base, disp);
}

void NativeCompiler::emitStoreMemFromRax(int base, int32_t disp, const TypePtr& type) {
    if (!type) { storeRegMem64(base, disp, RAX); return; }
    TypePtr t = type;
    if (t->kind == TypeKind::Enum) { TypePtr b = enumBase(t); t = b ? b : makeIntType(32, true); }
    int size = 8;
    if (t->kind == TypeKind::Bool || t->kind == TypeKind::Char) size = 1;
    else if (t->kind == TypeKind::Float) size = t->bits == 32 ? 4 : 8;
    else if (t->kind == TypeKind::Int || t->kind == TypeKind::Uint) size = t->bits <= 8 ? 1 : (t->bits <= 16 ? 2 : (t->bits <= 32 ? 4 : 8));
    if (size == 1) storeRegMem8(base, disp, RAX);
    else if (size == 2) storeRegMem16(base, disp, RAX);
    else if (size == 4) storeRegMem32(base, disp, RAX);
    else storeRegMem64(base, disp, RAX);
}

bool NativeCompiler::defaultInit(const TypePtr& type) {
    if (!type) { xorEaxEax(); return true; }
    if (isStringTypeOf(type)) {
        runtimeCall("mk_nat_str_new", 0, []() {});
        return true;
    }
    if (isArrayTypeOf(type)) {
        emitNewArray(type);
        return true;
    }
    if (isStructTypeOf(type)) {
        const int size = structSize(type);
        runtimeCall("mk_nat_block_alloc", 2, [&]() {
            movRegImm64(RAX, static_cast<uint64_t>(size)); putArg(0);
            emitDescArg(type, 1);
        });
        return true;
    }
    // MKOD 1.0.5 stage 5: a closure is a heap block of {code, env}; an
    // uninitialised one is a zeroed block, so calling it panics like the MSVC
    // backend instead of jumping through a null pointer.
    if (isFunctionType(type)) {
        runtimeCall("mk_nat_block_alloc", 2, [&]() {
            movRegImm64(RAX, 16); putArg(0);
            emitDescArgIndex(descForClosure(), 1);
        });
        return true;
    }
    // MKOD 1.0.5 stage 4: an uninitialised Option / Result is the empty one
    // (None / Err), a zeroed block of 2 / 3 slots.
    if (isOptionType(type) || isResultType(type)) {
        const int size = isResultType(type) ? 24 : 16;
        runtimeCall("mk_nat_block_alloc", 2, [&]() {
            movRegImm64(RAX, static_cast<uint64_t>(size)); putArg(0);
            emitDescArg(type, 1);
        });
        return true;
    }
    // MKOD 1.0.5 stage 3(b): an enum with data is a zeroed `{tag, payload...}`
    // block (the first variant with no values).
    if (isPayloadEnum(type)) {
        const int size = enumBlockSize(type);
        // The default value is the first variant with no payload, so its
        // descriptor only has scalar slots.
        std::vector<int64_t> words;
        words.push_back(size / 8);
        for (int i = 0; i < size / 8; ++i) words.push_back(0);
        const int desc = internDesc(words);
        runtimeCall("mk_nat_block_alloc", 2, [&]() {
            movRegImm64(RAX, static_cast<uint64_t>(size)); putArg(0);
            emitDescArgIndex(desc, 1);
        });
        return true;
    }
    xorEaxEax();
    return true;
}

bool NativeCompiler::cloneValue(const TypePtr& type) {
    if (!type) return true;
    if (isStringTypeOf(type)) {
        // MKOD 1.0.2: a fresh value is already an owned object, so storing it
        // into the new binding needs no second copy. Anything else (an alias
        // of another binding, an array element or a raw parameter) still gets
        // a copy to preserve value semantics.
        if (origin_ == StrOrigin::Fresh) return true;
        runtimeCall("mk_nat_str_clone", 1, [&]() { putArg(0); });
        origin_ = StrOrigin::Fresh;
        return true;
    }
    if (isArrayTypeOf(type)) {
        const int kind = elementKind(type->elem);
        // MKOD 1.0.6 stage 1b: the copy belongs to the binding, field or element
        // the compiler stores it in (`mk_nat_arr_clone_owned`), so it is owned
        // from the start and needs no temp keep.
        runtimeCall("mk_nat_arr_clone_owned", 2, [&]() {
            putArg(0);
            movRegImm64(RAX, static_cast<uint64_t>(kind));
            putArg(1);
        });
        return true;
    }
    if (isStructTypeOf(type)) {
        // MKOD 1.0.6 stage 1b: the copy owns clones of the fields the struct
        // owns (`desc`), so a struct copy never shares a mutable field.
        runtimeCall("mk_nat_block_clone", 2, [&]() {
            putArg(0);
            emitDescArg(type, 1);
        });
        return true;
    }
    // MKOD 1.0.5 stage 5: a closure value is a block of {code, env}. Copying it
    // keeps value semantics; a null value (an unassigned `fn` variable) stays
    // null.
    if (isFunctionType(type)) {
        const int skip = newLabel();
        testRaxRax();
        jumpIfZero(skip);
        runtimeCall("mk_nat_block_clone", 2, [&]() {
            putArg(0);
            emitDescArgIndex(descForClosure(), 1);
        });
        bindLabel(skip);
        return true;
    }
    // MKOD 1.0.5 stage 4: an Option / Result value is a block of 2 / 3 slots.
    // MKOD 1.0.6 stage 3: a block a constructor or `upgrade()` just built is
    // already the binding's own block, so it needs no copy.
    if (isOptionType(type) || isResultType(type)) {
        if (origin_ == StrOrigin::Fresh) return true;
        runtimeCall("mk_nat_block_clone", 2, [&]() {
            putArg(0);
            emitDescArg(type, 1);
        });
        return true;
    }
    // MKOD 1.0.6: an interface value is a {data, tag} box and a range is a
    // {low, high} block - both are copied so a binding owns its own box.
    if (type->kind == TypeKind::Interface || type->kind == TypeKind::Range) {
        const int skip = newLabel();
        testRaxRax();
        jumpIfZero(skip);
        runtimeCall("mk_nat_block_clone", 2, [&]() {
            putArg(0);
            emitDescArg(type, 1);
        });
        bindLabel(skip);
        return true;
    }
    // MKOD 1.0.6 stage 3: a `Box<T>` copy owns its own slot, so it is a deep
    // copy of the one-slot block. A fresh box (`Box(v)`) is already the binding's
    // own block and needs no copy.
    if (type->kind == TypeKind::Box) {
        if (origin_ == StrOrigin::Fresh) return true;
        const int skip = newLabel();
        testRaxRax();
        jumpIfZero(skip);
        runtimeCall("mk_nat_block_clone", 2, [&]() {
            putArg(0);
            emitDescArg(type, 1);
        });
        bindLabel(skip);
        return true;
    }
    // An `Rc<T>` copy is another handle to the same control block (one more
    // strong count); a `Weak<T>` copy is another handle to the same control
    // block too, so both only retain the handle they already have. A fresh
    // handle (`Rc(v)`, `clone()`, `downgrade()`, `upgrade()`) already counts
    // its own handle, so it is not retained a second time.
    if (type->kind == TypeKind::Rc) {
        if (origin_ == StrOrigin::Fresh) return true;
        runtimeCall("mk_nat_rc_clone", 1, [&]() { putArg(0); });
        origin_ = StrOrigin::Fresh;
        return true;
    }
    if (type->kind == TypeKind::Weak) {
        if (origin_ == StrOrigin::Fresh) return true;
        runtimeCall("mk_nat_weak_clone", 1, [&]() { putArg(0); });
        origin_ = StrOrigin::Fresh;
        return true;
    }
    // MKOD 1.0.5 stage 3(b): an enum with data is a block too - copy it so the
    // variant and its values keep value semantics. The source block carries the
    // descriptor of its variant in its header, so no descriptor is passed here.
    if (isPayloadEnum(type)) {
        const int skip = newLabel();
        testRaxRax();
        jumpIfZero(skip);
        runtimeCall("mk_nat_block_clone", 2, [&]() {
            putArg(0);
            xorEaxEax();
            putArg(1);
        });
        bindLabel(skip);
        return true;
    }
    return true;
}

void NativeCompiler::loadFromAddress(LMode mode, const TypePtr& type) {
    switch (mode) {
        case LMode::Slot64: loadRegMem64(RAX, RAX, 0); break;
        case LMode::Raw: loadRawFromRax(type); break;
        case LMode::StringObj:
        case LMode::StructBlock:
        case LMode::StructOwned: break;
    }
}

void NativeCompiler::storeToAddress(LMode mode, const TypePtr& type, int addrSlot) {
    if (mode == LMode::Slot64) {
        loadRegMem64(RCX, RBP, -addrSlot);
        storeRegMem64(RCX, 0, RAX);
        return;
    }
    if (mode == LMode::Raw) {
        loadRegMem64(RCX, RBP, -addrSlot);
        storeRawMem(RCX, type);
        return;
    }
    if (mode == LMode::StringObj) {
        const int valueSlot = allocTemp();
        storeRaxLocal(valueSlot);
        runtimeCall("mk_nat_str_assign", 2, [&]() {
            loadRaxLocal(addrSlot); putArg(0);
            loadRaxLocal(valueSlot); putArg(1);
        });
        return;
    }
    if (mode == LMode::StructBlock || mode == LMode::StructOwned) {
        // MKOD 1.0.6 stage 1b: the fields of the value are copied into the struct
        // block (a field the block owns is released first when the block belongs
        // to the program), so the target owns its own fields.
        const int valueSlot = allocTemp();
        storeRaxLocal(valueSlot);
        const int releaseOld = mode == LMode::StructOwned ? 1 : 0;
        runtimeCall("mk_nat_struct_store", 4, [&]() {
            loadRaxLocal(addrSlot); putArg(0);
            loadRaxLocal(valueSlot); putArg(1);
            emitDescArg(type, 2);
            movRegImm64(RAX, static_cast<uint64_t>(releaseOld)); putArg(3);
        });
    }
}

void NativeCompiler::loadLValue(const LValue& lv) { loadFromAddress(lv.mode, lv.type); }

bool NativeCompiler::compileStringLiteral(const std::string& text) {
    // MKOD 1.0.2: read the shared std::string* from a per-literal .data cell;
    // only the first evaluation in the process calls the runtime helper. The
    // returned pointer is never mutated by the program (all mutations create a
    // fresh string or go through clone-on-store), so it is `Immutable`.
    const int slot = internLitSlot(text);
    const size_t at = leaRegRip(RAX);
    litSlotFixes_.push_back({at, slot});
    loadRegMem64(RAX, RAX, 0);
    const int readyLabel = newLabel();
    testRegReg(RAX, RAX);
    jumpIfNotZero(readyLabel);
    {
        const int textIndex = internString(text);
        const size_t textAt = leaRegRip(RAX);
        stringFixes_.push_back({textAt, textIndex});
        runtimeCall("mk_nat_str_lit_slot_n", 3, [&]() {
            putArg(0);
            movRegImm64(RAX, static_cast<uint64_t>(text.size()));
            putArg(1);
            const size_t slotAt = leaRegRip(RAX);
            litSlotFixes_.push_back({slotAt, slot});
            putArg(2);
        });
    }
    bindLabel(readyLabel);
    origin_ = StrOrigin::Immutable;
    return true;
}

void NativeCompiler::emitValueToStr(const TypePtr& type) {
    if (!type || isStringTypeOf(type)) return;
    const char* helper = "mk_nat_str_from_i64";
    if (type->kind == TypeKind::Bool) helper = "mk_nat_str_from_bool";
    else if (type->kind == TypeKind::Char) helper = "mk_nat_str_from_char";
    else if (type->kind == TypeKind::Uint) helper = "mk_nat_str_from_u64";
    else if (type->kind == TypeKind::Float) helper = type->bits == 32 ? "mk_nat_str_from_f32_bits" : "mk_nat_str_from_f64_bits";
    runtimeCall(helper, 1, [&]() { putArg(0); });
}

void NativeCompiler::coerce(const TypePtr& from, const TypePtr& to) {
    if (!from || !to) return;
    if (to->kind == TypeKind::Error || to->kind == TypeKind::Unknown || to->kind == TypeKind::Void) return;
    if (isStringTypeOf(to)) {
        if (!isStringTypeOf(from)) emitValueToStr(from);
        return;
    }
    if (isStringTypeOf(from)) return;
    if (isFloatTypeOf(to)) {
        if (isFloatTypeOf(from)) {
            if (from->bits == to->bits) return;
            if (to->bits == 64) {
                movdXmmGpr(0, RAX); cvtF32ToF64(); movqGprXmm(RAX, 0);
            } else {
                movqXmmGpr(0, RAX); cvtF64ToF32(); movdGprXmm(RAX, 0);
            }
            return;
        }
        const bool dbl = to->bits != 32;
        cvtsi2s(dbl, 0, RAX);
        storeGprXmm(RAX, 0, dbl);
        return;
    }
    if (isFloatTypeOf(from)) {
        const bool dbl = from->bits != 32;
        loadXmmGpr(0, RAX, dbl);
        cvtts2si(dbl, RAX, 0);
        canonicalize(to);
        return;
    }
    canonicalize(to);
}

NativeCompiler::LValue NativeCompiler::compileLValue(const ExprPtr& expr, bool& ok) {
    LValue lv;
    ok = false;
    if (!expr) return lv;
    if (expr->kind == ExprKind::Ident) {
        auto id = std::static_pointer_cast<IdentExpr>(expr);
        const TypePtr type = sema_.typeOf(expr.get());
        // MKOD 1.0.5 stage 5: a captured variable lives in the closure
        // environment block, so its address is `env + slot * 8`.
        auto capIt = sema_.captureIndex.find(expr.get());
        if (capIt != sema_.captureIndex.end() && envLocal_ >= 0) {
            loadRaxLocal(envLocal_);
            const int disp = capIt->second * 8;
            if (disp != 0) addRegImm(RAX, disp);
            lv.type = type; lv.mode = LMode::Slot64; ok = true; return lv;
        }
        const int offset = findLocal(id->name);
        if (offset >= 0) {
            if (localIsReference(id->name)) {
                // MKOD 1.0.6: the slot of a `ref T` local holds the address of the
                // caller's variable, so it *is* the address of the target.
                loadRaxLocal(offset);
                const TypePtr pointee = (type && type->kind == TypeKind::Reference) ? type->elem : type;
                lv.type = pointee;
                lv.mode = LMode::Slot64;
                ok = true;
                return lv;
            }
            leaRegMem(RAX, RBP, -offset);
            lv.type = type; lv.mode = LMode::Slot64; ok = true; return lv;
        }
        auto found = sema_.identNames.find(id.get());
        if (found != sema_.identNames.end()) {
            const GlobalInfo* g = lookupGlobal(found->second);
            if (g != nullptr) {
                const size_t at = leaRegRip(RAX);
                globalFixes_.push_back({at, globalIndex_[g]});
                lv.type = g->type; lv.mode = LMode::Slot64; ok = true; return lv;
            }
        }
        return lv;
    }
    if (expr->kind == ExprKind::Self) {
        const TypePtr type = sema_.typeOf(expr.get());
        compileExpr(expr);
        lv.type = type; lv.mode = LMode::StructOwned; ok = true; return lv;
    }
    if (expr->kind == ExprKind::Member) {
        auto m = std::static_pointer_cast<MemberExpr>(expr);
        auto found = sema_.members.find(m.get());
        if (found == sema_.members.end()) return lv;
        const MemberRef& ref = found->second;
        if (ref.kind == MemberRef::Kind::Field) {
            if (!compileExpr(m->base)) return lv;
            const int offset = ref.fieldIndex * 8;
            if (offset != 0) addRegImm(RAX, offset);
            lv.type = sema_.typeOf(expr.get());
            lv.mode = LMode::Slot64;
            ok = true; return lv;
        }
        if (ref.kind == MemberRef::Kind::Qualified) {
            const GlobalInfo* g = lookupGlobal(ref.emitName);
            if (g != nullptr) {
                const size_t at = leaRegRip(RAX);
                globalFixes_.push_back({at, globalIndex_[g]});
                lv.type = g->type; lv.mode = LMode::Slot64; ok = true; return lv;
            }
        }
        return lv;
    }
    if (expr->kind == ExprKind::Index) {
        auto ix = std::static_pointer_cast<IndexExpr>(expr);
        TypePtr baseType = sema_.typeOf(ix->base.get());
        const std::string site = siteKey(ix->loc);
        if (isArrayTypeOf(baseType)) {
            const int kind = elementKind(baseType->elem);
            runtimeCall("mk_nat_arr_elem_addr_at", 4, [&]() {
                compileExpr(ix->base); putArg(0);
                movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
                compileExpr(ix->index); putArg(2);
                emitSiteArg(site, 3);
            });
            TypePtr elem = baseType->elem;
            lv.type = elem;
            if (isStringTypeOf(elem)) lv.mode = LMode::StringObj;
            else if (isStructTypeOf(elem)) lv.mode = LMode::StructOwned;   // fields live inline
            else if (typeIsOwning(elem) || isPointerType(elem)) lv.mode = LMode::Slot64;
            else lv.mode = LMode::Raw;
            ok = true; return lv;
        }
        if (isStringTypeOf(baseType)) {
            runtimeCall("mk_nat_str_char_addr_at", 3, [&]() {
                compileExpr(ix->base); putArg(0);
                compileExpr(ix->index); putArg(1);
                emitSiteArg(site, 2);
            });
            lv.type = makeCharType(); lv.mode = LMode::Raw; ok = true; return lv;
        }
        if (baseType && baseType->kind == TypeKind::Pointer && baseType->elem) {
            TypePtr elem = baseType->elem;
            int stride = 8;
            if (isStructTypeOf(elem)) stride = structSize(elem);
            else if (isStringTypeOf(elem)) stride = 32;
            else if (isArrayTypeOf(elem)) stride = 24;
            else if (elem->kind == TypeKind::Bool || elem->kind == TypeKind::Char) stride = 1;
            else if (elem->kind == TypeKind::Int || elem->kind == TypeKind::Uint) stride = elem->bits <= 8 ? 1 : (elem->bits <= 16 ? 2 : (elem->bits <= 32 ? 4 : 8));
            else if (elem->kind == TypeKind::Float) stride = elem->bits <= 32 ? 4 : 8;
            else if (isEnumTypeOf(elem)) { TypePtr b = enumBase(elem); stride = b && b->bits <= 32 ? 4 : 8; }
            const int baseSlot = allocTemp();
            compileExpr(ix->base); storeRaxLocal(baseSlot);
            compileExpr(ix->index);
            movRegReg(RCX, RAX);                    // rcx = index
            loadRaxLocal(baseSlot);                 // rax = pointer
            if (stride != 1) {
                // The element offset is `index * stride`: the index has to be
                // scaled, not the base pointer (scaling the pointer produced a
                // wild address and an access violation as soon as a `ptr T`
                // parameter was indexed with `p[i]`).
                movRegImm64(RDX, static_cast<uint64_t>(stride));
                imulRegReg(RCX, RDX);               // rcx = index * stride
            }
            addRegReg(RAX, RCX);                    // rax = pointer + offset
            lv.type = elem;
            if (isStringTypeOf(elem)) lv.mode = LMode::StringObj;
            else if (isStructTypeOf(elem) || isArrayTypeOf(elem)) lv.mode = LMode::StructBlock;
            else lv.mode = LMode::Raw;
            ok = true; return lv;
        }
        return lv;
    }
    if (expr->kind == ExprKind::Unary) {
        auto unary = std::static_pointer_cast<UnaryExpr>(expr);
        if (unary->op == Tok::Star) {
            TypePtr operand = sema_.typeOf(unary->operand.get());
            if (!operand || operand->kind != TypeKind::Pointer || !operand->elem) return lv;
            compileExpr(unary->operand);
            TypePtr elem = operand->elem;
            lv.type = elem;
            if (isStringTypeOf(elem)) lv.mode = LMode::StringObj;
            else if (isStructTypeOf(elem) || isArrayTypeOf(elem)) lv.mode = LMode::StructBlock;
            else lv.mode = LMode::Raw;
            ok = true; return lv;
        }
    }
    return lv;
}

bool NativeCompiler::compileAddressOf(const ExprPtr& expr) {
    if (!expr) return fail("native backend: missing address operand");
    if (expr->kind == ExprKind::Ident) {
        auto id = std::static_pointer_cast<IdentExpr>(expr);
        const TypePtr type = sema_.typeOf(expr.get());
        const int offset = findLocal(id->name);
        if (offset >= 0) {
            if (isStringTypeOf(type) || isArrayTypeOf(type) || isStructTypeOf(type)) loadRaxLocal(offset);
            else leaRegMem(RAX, RBP, -offset);
            return true;
        }
        auto found = sema_.identNames.find(id.get());
        if (found != sema_.identNames.end()) {
            const GlobalInfo* g = lookupGlobal(found->second);
            if (g != nullptr) {
                const int index = globalIndex_[g];
                if (isStringTypeOf(g->type) || isArrayTypeOf(g->type) || isStructTypeOf(g->type)) {
                    size_t at = 0; loadRaxRip(at); globalFixes_.push_back({at, index});
                } else {
                    size_t at = 0; leaRaxRip(at); globalFixes_.push_back({at, index});
                }
                return true;
            }
        }
        return fail("native backend: cannot take address of '" + id->name + "'");
    }
    if (expr->kind == ExprKind::Self) return compileExpr(expr);
    if (expr->kind == ExprKind::Member) {
        auto m = std::static_pointer_cast<MemberExpr>(expr);
        auto found = sema_.members.find(m.get());
        if (found == sema_.members.end()) return fail("native backend: unresolved member address");
        const MemberRef& ref = found->second;
        if (ref.kind == MemberRef::Kind::Field) {
            if (!compileExpr(m->base)) return false;
            const int offset = ref.fieldIndex * 8;
            if (offset != 0) addRegImm(RAX, offset);
            const TypePtr fieldType = sema_.typeOf(expr.get());
            if (isStringTypeOf(fieldType) || isArrayTypeOf(fieldType) || isStructTypeOf(fieldType))
                loadRegMem64(RAX, RAX, 0);
            return true;
        }
        if (ref.kind == MemberRef::Kind::Qualified) {
            const GlobalInfo* g = lookupGlobal(ref.emitName);
            if (g != nullptr) {
                const int index = globalIndex_[g];
                if (isStringTypeOf(g->type) || isArrayTypeOf(g->type) || isStructTypeOf(g->type)) {
                    size_t at = 0; loadRaxRip(at); globalFixes_.push_back({at, index});
                } else {
                    size_t at = 0; leaRaxRip(at); globalFixes_.push_back({at, index});
                }
                return true;
            }
        }
        return fail("native backend: cannot take address of member");
    }
    if (expr->kind == ExprKind::Index) {
        auto ix = std::static_pointer_cast<IndexExpr>(expr);
        TypePtr baseType = sema_.typeOf(ix->base.get());
        if (isStringTypeOf(baseType)) {
            runtimeCall("mk_nat_str_char_addr", 2, [&]() {
                compileExpr(ix->base); putArg(0);
                compileExpr(ix->index); putArg(1);
            });
            return true;
        }
        bool ok = false;
        LValue lv = compileLValue(expr, ok);
        if (!ok) return fail("native backend: cannot take address of index expression");
        if (isArrayTypeOf(baseType)) {
            // A struct element lives inline, so the computed address already is
            // the address of its fields; every other block element sits in a
            // pointer slot that has to be loaded.
            if (lv.mode != LMode::StructBlock && lv.mode != LMode::StructOwned &&
                (isStructTypeOf(lv.type) || isArrayTypeOf(lv.type)))
                loadRegMem64(RAX, RAX, 0);
        }
        return true;
    }
    if (expr->kind == ExprKind::Unary) {
        auto unary = std::static_pointer_cast<UnaryExpr>(expr);
        if (unary->op == Tok::Star) return compileExpr(unary->operand);
    }
    return fail("native backend: expression is not addressable");
}

bool NativeCompiler::compileExprCoerced(const ExprPtr& expr, const TypePtr& to) {
    TypePtr from = sema_.typeOf(expr.get());
    origin_ = StrOrigin::Unknown;
    if (!compileExpr(expr)) return false;
    TypePtr effectiveFrom = from;
    const ConvKind conv = sema_.convOf(expr.get());
    if (conv == ConvKind::CStr || (conv == ConvKind::VoidPtr && isStringTypeOf(from))) {
        runtimeCall("mk_nat_cstr", 1, [&]() { putArg(0); });
        effectiveFrom = makePointerType(makeIntType(8, false));
    } else if (conv == ConvKind::Data || conv == ConvKind::BytePtr) {
        if (from && isArrayTypeOf(from)) {
            const int kind = elementKind(from->elem);
            runtimeCall("mk_nat_arr_data", 2, [&]() {
                putArg(0);
                movRegImm64(RAX, static_cast<uint64_t>(kind));
                putArg(1);
            });
            effectiveFrom = makePointerType(nullptr);
        }
    } else if (conv == ConvKind::Interface) {
        // MKOD 1.0.5 stage 2: a struct becomes a fat interface value: a
        // 16-byte box {data pointer, implementation tag}. The struct value is
        // already a pointer to its field block in this backend.
        const auto* iface = to ? static_cast<const InterfaceInfo*>(to->decl) : nullptr;
        const StructInfo* st = isStructTypeOf(from) ? static_cast<const StructInfo*>(from->decl)
                                                    : nullptr;
        const int tag = sema_.implTagOf(iface, st);
        if (iface == nullptr || st == nullptr || tag == 0)
            return fail("native backend: interface conversion without an impl block");
        // MKOD 1.0.6 stage 1b: the box owns its own copy of the struct value
        // (the box descriptor clones it again whenever the box itself is copied,
        // and releases it when the box dies), so the binding a struct came from
        // can be released at the end of its block.
        runtimeCall("mk_nat_block_clone", 2, [&]() {
            putArg(0);
            emitDescArg(from, 1);
        });
        const int dataSlot = allocTemp();
        storeRaxLocal(dataSlot);
        runtimeCall("mk_nat_block_alloc", 2, [&]() {
            movRegImm64(RAX, 16); putArg(0);
            emitDescArgIndex(descForInterface(), 1);
        });
        const int boxSlot = allocTemp();
        storeRaxLocal(boxSlot);
        loadRegMem64(RCX, RBP, -boxSlot);
        loadRaxLocal(dataSlot);
        storeRegMem64(RCX, 0, RAX);
        loadRegMem64(RCX, RBP, -boxSlot);
        movRegImm64(RAX, static_cast<uint64_t>(tag));
        storeRegMem64(RCX, 8, RAX);
        loadRaxLocal(boxSlot);
        effectiveFrom = to;
    } else if (conv == ConvKind::Str || (isStringTypeOf(to) && !isStringTypeOf(from))) {
        emitValueToStr(from);
        effectiveFrom = makeStringType();
    }
    coerce(effectiveFrom, to);
    return true;
}

bool NativeCompiler::compileExpr(const ExprPtr& expr) {
    if (!expr) return fail("native backend: missing expression");
    // MKOD 1.0.6: `include_text("path")` is a pinned literal whose text the
    // semantic pass read from the file.
    if (sema_.includedTexts.count(expr.get()) != 0) {
        origin_ = StrOrigin::Unknown;
        return compileStringLiteral(sema_.includedTexts.at(expr.get()));
    }
    // MKOD 1.0.2: the origin of a string value is only valid for the expression
    // that just produced it; never let a stale `Fresh` leak into the next one.
    origin_ = StrOrigin::Unknown;
    switch (expr->kind) {
        case ExprKind::Int: {
            auto lit = std::static_pointer_cast<IntLitExpr>(expr);
            const uint64_t bits = lit->isUnsigned ? lit->uvalue : static_cast<uint64_t>(lit->value);
            movRegImm64(RAX, bits);
            canonicalize(sema_.typeOf(expr.get()));
            return true;
        }
        case ExprKind::Float: {
            auto lit = std::static_pointer_cast<FloatLitExpr>(expr);
            uint64_t bits = 0;
            std::memcpy(&bits, &lit->value, 8);
            movRegImm64(RAX, bits);
            return true;
        }
        case ExprKind::Bool:
            movRegImm64(RAX, std::static_pointer_cast<BoolLitExpr>(expr)->value ? 1 : 0);
            return true;
        case ExprKind::Char: {
            movRegImm64(RAX, static_cast<uint64_t>(static_cast<int64_t>(std::static_pointer_cast<CharLitExpr>(expr)->value)));
            canonicalize(makeCharType());
            return true;
        }
        case ExprKind::Null:
            xorEaxEax();
            return true;
        case ExprKind::String:
            return compileStringLiteral(std::static_pointer_cast<StringLitExpr>(expr)->value);
        case ExprKind::InterpString: {
            auto is = std::static_pointer_cast<InterpStringExpr>(expr);
            const int resultSlot = allocTemp();
            runtimeCall("mk_nat_str_new", 0, []() {});
            storeRaxLocal(resultSlot);
            // MKOD 1.0.3: build the fresh result in place with the typed append
            // helpers instead of allocating a new string per part (concat chain).
            auto appendPart = [&](const char* helper, int partSlot) {
                runtimeCall(helper, 2, [&]() {
                    loadRaxLocal(resultSlot); putArg(0);
                    loadRaxLocal(partSlot); putArg(1);
                });
            };
            for (size_t i = 0; i < is->text.size(); ++i) {
                if (!is->text[i].empty()) {
                    compileStringLiteral(is->text[i]);
                    const int partSlot = allocTemp();
                    storeRaxLocal(partSlot);
                    appendPart("mk_nat_str_append", partSlot);
                }
                if (i < is->exprs.size() && is->exprs[i]) {
                    TypePtr partType = sema_.typeOf(is->exprs[i].get());
                    if (!compileExpr(is->exprs[i])) return false;
                    const int partSlot = allocTemp();
                    storeRaxLocal(partSlot);
                    if (!partType || isStringTypeOf(partType)) appendPart("mk_nat_str_append", partSlot);
                    else if (partType->kind == TypeKind::Bool) appendPart("mk_nat_str_append_bool", partSlot);
                    else if (partType->kind == TypeKind::Char) appendPart("mk_nat_str_append_char", partSlot);
                    else if (partType->kind == TypeKind::Uint) appendPart("mk_nat_str_append_u64", partSlot);
                    else if (isFloatTypeOf(partType))
                        appendPart(partType->bits == 32 ? "mk_nat_str_append_f32_bits" : "mk_nat_str_append_f64_bits", partSlot);
                    else appendPart("mk_nat_str_append_i64", partSlot);
                }
            }
            loadRaxLocal(resultSlot);
            origin_ = StrOrigin::Fresh;
            return true;
        }

        case ExprKind::Ident: {
            // MKOD 1.0.5 stage 4: the bare `None` constructor.
            if (sema_.builtinCtors.count(expr.get()) != 0) {
                return compileCtorValue(expr.get(), "optNone", nullptr);
            }
            if (const FuncInfo* fn = sema_.funcValueOf(expr.get())) {
                emitLoadFuncAddress(fn);
                return true;
            }
            auto id = std::static_pointer_cast<IdentExpr>(expr);
            // MKOD 1.0.5 stage 5: a captured variable lives in the closure
            // environment, not in a local of this function.
            auto capIt = sema_.captureIndex.find(expr.get());
            if (capIt != sema_.captureIndex.end() && envLocal_ >= 0) {
                loadRaxLocal(envLocal_);
                loadRegMem64(RAX, RAX, static_cast<int32_t>(capIt->second * 8));
                origin_ = StrOrigin::Unknown;
                return true;
            }
            const int offset = findLocal(id->name);
            if (offset >= 0) {
                loadRaxLocal(offset);
                // MKOD 1.0.6: a `ref T` local holds the address of the caller's
                // variable, so reading it loads the value the reference points at.
                if (localIsReference(id->name)) {
                    loadRegMem64(RAX, RAX, 0);
                    origin_ = StrOrigin::Unknown;
                }
                return true;
            }
            auto found = sema_.identNames.find(id.get());
            if (found != sema_.identNames.end()) {
                const GlobalInfo* g = lookupGlobal(found->second);
                if (g != nullptr) {
                    size_t at = 0; loadRaxRip(at);
                    globalFixes_.push_back({at, globalIndex_[g]});
                    return true;
                }
            }
            return fail("native backend: unknown identifier '" + id->name + "'");
        }
        case ExprKind::Self: {
            // MKOD 1.0.5 stage 5: `self` captured by a closure in a method.
            auto capIt = sema_.captureIndex.find(expr.get());
            if (capIt != sema_.captureIndex.end() && envLocal_ >= 0) {
                loadRaxLocal(envLocal_);
                loadRegMem64(RAX, RAX, static_cast<int32_t>(capIt->second * 8));
                origin_ = StrOrigin::Unknown;
                return true;
            }
            const int offset = findLocal("self");
            if (offset < 0) return fail("native backend: 'self' outside a method");
            loadRaxLocal(offset);
            return true;
        }
        case ExprKind::Unary: return compileUnary(*std::static_pointer_cast<UnaryExpr>(expr));
        case ExprKind::Binary: return compileBinary(*std::static_pointer_cast<BinaryExpr>(expr));
        case ExprKind::Call: {
            auto call = std::static_pointer_cast<CallExpr>(expr);
            // MKOD 1.0.6: `move(x)` hands the object of a binding over: the slot
            // is cleared and the value is the result (no copy).
            if (sema_.moveCalls.count(call.get()) != 0) return compileMove(call);
            if (!compileCall(*call)) return false;
            // MKOD 1.0.6 stage 1b: the origin of a call result is not the origin
            // of the last argument the call compiled (`"a".replace("b", "c")`
            // left `Immutable` behind from the literal `"c"`).
            origin_ = StrOrigin::Unknown;
            // MKOD 1.0.6: a user function hands a fresh object to the caller
            // (see the `return` code in compileStmt), so the result joins the
            // temp list of the calling statement: it is released at the end of
            // the statement unless the value became the content of a binding,
            // a field or an element. Foreign and builtin calls register their
            // own objects, so they are not tracked twice.
            if (typeIsOwning(sema_.typeOf(expr.get()))) {
                auto found = sema_.calls.find(call.get());
                if (found != sema_.calls.end()) {
                    const CallTarget& target = found->second;
                    // Only a call to a known function that returns a fresh
                    // object hands ownership to the caller. A function whose
                    // `return` can hand out a borrowed object (a shared
                    // parameter, a global, a field, an element), an indirect
                    // (closure) call and a builtin keep their hands off the
                    // result: the object still belongs to its owner, so the
                    // statement must not release it.
                    const bool direct = target.kind == CallTarget::Kind::Function ||
                                        target.kind == CallTarget::Kind::Method ||
                                        target.kind == CallTarget::Kind::InterfaceMethod;
                    if (direct && target.func != nullptr && fnAllocates(*target.func) &&
                        !returnsBorrowed(*target.func)) {
                        emitTrackRax();
                        // MKOD 1.0.6 stage 1b: the caller owns a brand-new string,
                        // so a binding needs no second copy of it.
                        origin_ = StrOrigin::Fresh;
                    }
                }
            }
            // MKOD 1.0.6 stage 3: `Box(v)` / `Rc(v)` build a brand-new block (and
            // `Rc(v)` a control block with one strong handle), so a binding may
            // take the result over without a copy.
            if (origin_ == StrOrigin::Unknown && sema_.builtinCtors.count(call.get()) != 0) {
                TypePtr ctorType = sema_.typeOf(expr.get());
                if (ctorType && (ctorType->kind == TypeKind::Box ||
                                 ctorType->kind == TypeKind::Rc ||
                                 ctorType->kind == TypeKind::Weak ||
                                 ctorType->kind == TypeKind::Option ||
                                 ctorType->kind == TypeKind::Result)) {
                    origin_ = StrOrigin::Fresh;
                }
            }
            // MKOD 1.0.6 stage 3: every `Rc<T>` / `Weak<T>` method hands out a
            // fresh handle (`clone()`, `downgrade()`, `upgrade()`) or a count.
            if (origin_ == StrOrigin::Unknown) {
                auto builtinIt = sema_.builtinCalls.find(call.get());
                if (builtinIt != sema_.builtinCalls.end()) {
                    TypePtr recvType = builtinIt->second.receiverType;
                    if (recvType && (recvType->kind == TypeKind::Rc ||
                                     recvType->kind == TypeKind::Weak)) {
                        origin_ = StrOrigin::Fresh;
                    }
                }
            }
            // MKOD 1.0.6 stage 1b: every string builtin (`replace`, `trim`,
            // `sub`, `repeat`, `upper`, `lower`, `join`, ...) builds a brand-new
            // string object, so a binding may take it over without a copy.
            if (origin_ == StrOrigin::Unknown &&
                sema_.builtinCalls.count(call.get()) != 0 &&
                isStringTypeOf(sema_.typeOf(expr.get()))) {
                origin_ = StrOrigin::Fresh;
            }
            return true;
        }
        case ExprKind::Cast: {
            auto cast = std::static_pointer_cast<CastExpr>(expr);
            TypePtr to = sema_.typeOf(expr.get());
            // MKOD 1.0.5: `n as Color` is checked: the value must equal one of
            // the variant values, otherwise mk_rt_panic_enum reports it (the
            // MSVC backend emits mkod::castToEnum with the same message).
            if (to && to->kind == TypeKind::Enum && to->decl != nullptr) {
                TypePtr from = sema_.typeOf(cast->expr.get());
                if (from && (from->kind == TypeKind::Int || from->kind == TypeKind::Uint)) {
                    if (!compileExpr(cast->expr)) return false;
                    canonicalize(from);
                    const auto* info = static_cast<const EnumInfo*>(to->decl);
                    const int slot = allocTemp();
                    storeRaxLocal(slot);
                    const int ok = newLabel();
                    for (const VariantInfo& v : info->variants) {
                        loadRaxLocal(slot);
                        if (v.value >= -2147483648LL && v.value <= 2147483647LL) {
                            cmpRegImm(RAX, static_cast<int32_t>(v.value));
                        } else {
                            movRegImm64(R11, static_cast<uint64_t>(v.value));
                            cmpRegReg(RAX, R11);
                        }
                        jumpCc(0x4, ok);   // je
                    }
                    const std::string site = siteKey(cast->loc);
                    runtimeCall("mk_rt_panic_enum", 3, [&]() {
                        emitSiteArg(info->name, 0);
                        loadRaxLocal(slot);
                        putArg(1);
                        if (site.empty()) {
                            xorEaxEax();
                            putArg(2);
                        } else {
                            emitSiteArg(site, 2);
                        }
                    });
                    bindLabel(ok);
                    loadRaxLocal(slot);
                    return true;
                }
            }
            return compileExprCoerced(cast->expr, to);
        }
        case ExprKind::Index: {
            auto ix = std::static_pointer_cast<IndexExpr>(expr);
            TypePtr baseType = sema_.typeOf(ix->base.get());
            const std::string site = siteKey(ix->loc);
            if (isArrayTypeOf(baseType)) {
                const int kind = elementKind(baseType->elem);
                // MKOD 1.0.4: for the numeric element kinds `a[i]` is a bounds
                // check and a load in machine code. Only a null array or an
                // index outside [0, len) calls the runtime helper, which
                // reports the panic with its source location. `[str]` keeps
                // the helper: its elements are std::string objects, not
                // machine words. A struct element (kind >= 100) is also loaded
                // through the helper: the helper returns the address of the
                // element's fields, and an element is several words wide. The
                // vector layout used here is the MSVC std::vector one (_Myfirst
                // at +0, _Mylast at +8); the runtime and the generated code are
                // always built with the same toolset.
                if (kind != 10 && kind < 100) {
                    int shift = 3;
                    if (kind == 0 || kind == 1) shift = 0;
                    else if (kind == 2 || kind == 3) shift = 1;
                    else if (kind == 4 || kind == 5 || kind == 8) shift = 2;
                    const int slow = newLabel();
                    const int done = newLabel();
                    compileExpr(ix->base);
                    pushRax();                       // [rsp] = vector pointer
                    compileExpr(ix->index);          // rax = index (canonical)
                    movRegReg(RDX, RAX);
                    popRcx();                        // rcx = vector pointer
                    testRegReg(RCX, RCX);
                    jumpIfZero(slow);                // null array
                    loadRegMem64(RAX, RCX, 0);       // _Myfirst
                    loadRegMem64(R8, RCX, 8);        // _Mylast
                    subRegReg(R8, RAX);
                    if (shift != 0) shrRegImm(R8, static_cast<uint8_t>(shift));
                    cmpRegReg(RDX, R8);
                    jumpCc(0xD, slow);               // index >= length
                    testRegReg(RDX, RDX);
                    jumpCc(0x8, slow);               // index < 0
                    switch (kind) {
                        case 0: loadRegSib8Zero(RAX, RAX, RDX, shift, 0); break;
                        case 1: loadRegSib8Sign(RAX, RAX, RDX, shift, 0); break;
                        case 2: loadRegSib16Zero(RAX, RAX, RDX, shift, 0); break;
                        case 3: loadRegSib16Sign(RAX, RAX, RDX, shift, 0); break;
                        case 4: case 8: loadRegSib32(RAX, RAX, RDX, shift, 0); break;
                        case 5: loadRegSib32Sign(RAX, RAX, RDX, shift, 0); break;
                        default: loadRegSib64(RAX, RAX, RDX, shift, 0); break;
                    }
                    jumpTo(done);
                    bindLabel(slow);
                    runtimeCall("mk_nat_arr_get_at", 4, [&]() {
                        movRegReg(RAX, RCX); putArg(0);
                        movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
                        movRegReg(RAX, RDX); putArg(2);
                        emitSiteArg(site, 3);
                    });
                    bindLabel(done);
                    origin_ = StrOrigin::Unknown;
                    return true;
                }
                runtimeCall("mk_nat_arr_get_at", 4, [&]() {
                    compileExpr(ix->base); putArg(0);
                    movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
                    compileExpr(ix->index); putArg(2);
                    emitSiteArg(site, 3);
                });
                // MKOD 1.0.6 stage 1b: an element is borrowed from its array.
                origin_ = StrOrigin::Unknown;
                return true;
            }
            if (isStringTypeOf(baseType)) {
                runtimeCall("mk_nat_str_char_at_at", 3, [&]() {
                    compileExpr(ix->base); putArg(0);
                    compileExpr(ix->index); putArg(1);
                    emitSiteArg(site, 2);
                });
                canonicalize(makeCharType());
                origin_ = StrOrigin::Unknown;
                return true;
            }
            bool ok = false;
            LValue lv = compileLValue(expr, ok);
            if (!ok) return fail("native backend: invalid index expression");
            loadLValue(lv);
            origin_ = StrOrigin::Unknown;
            return true;
        }
        case ExprKind::Member: {
            auto m = std::static_pointer_cast<MemberExpr>(expr);
            // MKOD 1.0.5 stage 3(b): `Shape.Point` - a variant without data in
            // an enum that has payload variants.
            auto enumCtor = sema_.enumCtors.find(expr.get());
            if (enumCtor != sema_.enumCtors.end()) {
                return compileEnumCtor(enumCtor->second, std::vector<ExprPtr>());
            }
            if (const FuncInfo* fn = sema_.funcValueOf(expr.get())) {
                emitLoadFuncAddress(fn);
                return true;
            }
            auto found = sema_.members.find(m.get());
            if (found == sema_.members.end()) return fail("native backend: unresolved member '" + m->name + "'");
            const MemberRef& ref = found->second;
            if (ref.kind == MemberRef::Kind::EnumVariant) {
                TypePtr enumType = sema_.typeOf(expr.get());
                const auto* info = enumType ? static_cast<const EnumInfo*>(enumType->decl) : nullptr;
                const VariantInfo* variant = info ? info->findVariant(m->name) : nullptr;
                if (variant == nullptr) return fail("native backend: unresolved enum variant");
                movRegImm64(RAX, static_cast<uint64_t>(variant->value));
                return true;
            }
            if (ref.kind == MemberRef::Kind::Qualified) {
                const GlobalInfo* g = lookupGlobal(ref.emitName);
                if (g != nullptr) {
                    size_t at = 0; loadRaxRip(at);
                    globalFixes_.push_back({at, globalIndex_[g]});
                    return true;
                }
                return fail("native backend: unresolved qualified member '" + m->name + "'");
            }
            if (ref.kind == MemberRef::Kind::Field) {
                if (!compileExpr(m->base)) return false;
                const int offset = ref.fieldIndex * 8;
                if (offset != 0) addRegImm(RAX, offset);
                loadRegMem64(RAX, RAX, 0);
                // MKOD 1.0.6 stage 1b: a field is borrowed from its struct.
                origin_ = StrOrigin::Unknown;
                return true;
            }
            return fail("native backend: unsupported member value '" + m->name + "'");
        }
        case ExprKind::Lambda: {
            // MKOD 1.0.5 stage 5: build the environment block from the captured
            // values, then the {code, env} closure that points at it.
            auto lam = std::static_pointer_cast<LambdaExpr>(expr);
            auto found = sema_.lambdaFuncs.find(lam.get());
            if (found == sema_.lambdaFuncs.end() || found->second == nullptr)
                return fail("native backend: unresolved lambda");
            const FuncInfo* lambda = found->second;
            std::vector<CaptureInfo> caps;
            auto capIt = sema_.lambdaCaptures.find(lambda);
            if (capIt != sema_.lambdaCaptures.end()) caps = capIt->second;
            int envSlot = -1;
            if (!caps.empty()) {
                const int envDesc = descForCaptureList(caps);
                runtimeCall("mk_nat_block_alloc_owned", 2, [&]() {
                    movRegImm64(RAX, static_cast<uint64_t>(caps.size() * 8)); putArg(0);
                    emitDescArgIndex(envDesc, 1);
                });
                // MKOD 1.0.6 stage 1b: every closure value that points at this
                // block shares the environment (the closure descriptor retains
                // it); the block is released with the last closure that uses it.
                envSlot = allocTemp();
                storeRaxLocal(envSlot);
                for (size_t i = 0; i < caps.size(); ++i) {
                    if (!emitCaptureValue(caps[i])) return false;
                    origin_ = StrOrigin::Unknown;
                    cloneValue(caps[i].type);
                    const int valueSlot = allocTemp();
                    storeRaxLocal(valueSlot);
                    loadRegMem64(RCX, RBP, -envSlot);
                    loadRaxLocal(valueSlot);
                    storeRegMem64(RCX, static_cast<int32_t>(i * 8), RAX);
                }
            }
            const int blockSlot = allocTemp();
            runtimeCall("mk_nat_block_alloc", 2, [&]() {
                movRegImm64(RAX, 16); putArg(0);
                emitDescArgIndex(descForClosure(), 1);
            });
            storeRaxLocal(blockSlot);
            const size_t at = leaRegRip(RAX);
            addrFixes_.push_back({at, lambda});
            loadRegMem64(RCX, RBP, -blockSlot);
            storeRegMem64(RCX, 0, RAX);
            if (envSlot >= 0) loadRaxLocal(envSlot); else xorEaxEax();
            loadRegMem64(RCX, RBP, -blockSlot);
            storeRegMem64(RCX, 8, RAX);
            loadRaxLocal(blockSlot);
            origin_ = StrOrigin::Unknown;
            return true;
        }
        case ExprKind::MatchExpr: {
            if (!compileMatchExpr(std::static_pointer_cast<MatchExpr>(expr))) return false;
            // MKOD 1.0.6 stage 1b: the value comes from an arm, so the origin the
            // last compiled arm left behind says nothing about the result.
            origin_ = StrOrigin::Unknown;
            return true;
        }
        case ExprKind::Try: {
            if (!compileTry(std::static_pointer_cast<TryExpr>(expr))) return false;
            origin_ = StrOrigin::Unknown;
            return true;
        }
        case ExprKind::Await:
            // MKOD 1.0.5 stage 8: an eager task already holds its value, so
            // `await` compiles to the operand.
            return compileExpr(std::static_pointer_cast<AwaitExpr>(expr)->expr);
        case ExprKind::StructInit: {
            auto si = std::static_pointer_cast<StructInitExpr>(expr);
            auto found = sema_.structInits.find(si.get());
            if (found == sema_.structInits.end() || found->second == nullptr)
                return fail("native backend: unresolved struct initialiser");
            const StructInfo* info = found->second;
            const int size = static_cast<int>(info->fields.size() * 8);
            const int blockSlot = allocTemp();
            // MKOD 1.0.6 stage 1b: the block carries the descriptor of its slots,
            // so a release frees the fields and a copy clones them. The initialiser
            // of `new T{...}` is compiled without a type of its own on the node, so
            // the descriptor is taken from the struct itself in that case.
            TypePtr blockType = sema_.typeOf(expr.get());
            if (!blockType) blockType = makeStructType(info->name, info->emitName, info);
            runtimeCall("mk_nat_block_alloc", 2, [&]() {
                movRegImm64(RAX, static_cast<uint64_t>(size)); putArg(0);
                emitDescArg(blockType, 1);
            });
            storeRaxLocal(blockSlot);
            for (const FieldInit& fi : si->fields) {
                const FieldInfo* field = info->findField(fi.name);
                if (field == nullptr || !fi.value) continue;
                if (!compileExprCoerced(fi.value, field->type)) return false;
                cloneValue(field->type);
                // MKOD 1.0.6 stage 1b: a value the expression left on the temp
                // list (a concatenation, an interpolation, a call result) is
                // taken off it - the field owns it now.
                if (typeIsOwning(field->type) && exprAllocates(fi.value)) emitKeepRax();
                const int valueSlot = allocTemp();
                storeRaxLocal(valueSlot);
                loadRegMem64(RCX, RBP, -blockSlot);
                loadRaxLocal(valueSlot);
                storeRegMem64(RCX, field->index * 8, RAX);
            }
            loadRaxLocal(blockSlot);
            // MKOD 1.0.6 stage 1b: the block is not a string; the origin the last
            // field initialiser left behind must not leak into `Point{..}.name`.
            origin_ = StrOrigin::Unknown;
            return true;
        }
    }
    return fail("native backend: unsupported expression");
}

bool NativeCompiler::compileUnary(const UnaryExpr& unary) {
    TypePtr operandType = sema_.typeOf(unary.operand.get());
    if (unary.op == Tok::Amp) return compileAddressOf(unary.operand);
    if (unary.op == Tok::Star) {
        if (!operandType || operandType->kind != TypeKind::Pointer || !operandType->elem)
            return fail("native backend: dereference of a non-pointer");
        if (!compileExpr(unary.operand)) return false;
        TypePtr elem = operandType->elem;
        if (isStringTypeOf(elem) || isStructTypeOf(elem) || isArrayTypeOf(elem)) return true;
        loadRawFromRax(elem);
        return true;
    }
    if (unary.op == Tok::KwDelete) {
        if (!compileExpr(unary.operand)) return false;
        runtimeCall("mk_nat_free", 1, [&]() { putArg(0); });
        xorEaxEax();
        return true;
    }
    if (!compileExpr(unary.operand)) return false;
    if (unary.op == Tok::Minus) {
        if (isFloatTypeOf(operandType)) {
            if (operandType->bits == 32) {
                movRegImm64(RCX, 0x80000000ull);
            } else {
                movRegImm64(RCX, 0x8000000000000000ull);
            }
            xorReg(RAX, RCX);
            return true;
        }
        negRax();
        canonicalize(operandType);
        return true;
    }
    if (unary.op == Tok::Plus) { canonicalize(operandType); return true; }
    if (unary.op == Tok::Bang || unary.op == Tok::KwNot) {
        testRaxRax();
        setCcToRax(0x4);
        return true;
    }
    if (unary.op == Tok::Tilde) { notRax(); canonicalize(operandType); return true; }
    return fail("native backend: unsupported unary operator");
}

// MKOD 1.0.4 - constant folding: an operation on two literals is computed at
// compile time and emitted as one constant, so `1 + 2` needs no loads and no
// operation and `1 + 2 + 3` folds completely (the folded node is a constant
// again). Division by zero and 64-bit overflow cases are left to the runtime
// panic, exactly as before.
bool NativeCompiler::foldLiteralBinary(const BinaryExpr& bin) {
    auto intOf = [](const ExprPtr& e, int64_t& out) -> bool {
        if (!e) return false;
        switch (e->kind) {
            case ExprKind::Int: {
                auto lit = std::static_pointer_cast<IntLitExpr>(e);
                out = lit->isUnsigned ? static_cast<int64_t>(lit->uvalue) : lit->value;
                return true;
            }
            case ExprKind::Char: out = std::static_pointer_cast<CharLitExpr>(e)->value; return true;
            case ExprKind::Bool: out = std::static_pointer_cast<BoolLitExpr>(e)->value ? 1 : 0; return true;
            default: return false;
        }
    };
    if (bin.op == Tok::Plus && bin.lhs && bin.rhs && bin.lhs->kind == ExprKind::String &&
        bin.rhs->kind == ExprKind::String) {
        compileStringLiteral(std::static_pointer_cast<StringLitExpr>(bin.lhs)->value +
                             std::static_pointer_cast<StringLitExpr>(bin.rhs)->value);
        return true;
    }
    int64_t a = 0;
    int64_t b = 0;
    if (!intOf(bin.lhs, a) || !intOf(bin.rhs, b)) return false;
    TypePtr resultT = sema_.typeOf(&bin);
    // Only an integer result is folded here: a float, str or pointer result
    // keeps the normal path (the literals are coerced there).
    if (resultT && resultT->kind != TypeKind::Int && resultT->kind != TypeKind::Uint &&
        resultT->kind != TypeKind::Bool && resultT->kind != TypeKind::Char) {
        return false;
    }
    const bool unsignedResult = resultT && resultT->kind == TypeKind::Uint;
    int64_t value = 0;
    switch (bin.op) {
        case Tok::Plus: value = a + b; break;
        case Tok::Minus: value = a - b; break;
        case Tok::Star: value = a * b; break;
        case Tok::Slash:
        case Tok::Percent:
            if (b == 0 || (a == INT64_MIN && b == -1)) return false;
            value = bin.op == Tok::Slash ? a / b : a % b;
            break;
        case Tok::Amp: value = a & b; break;
        case Tok::Pipe: value = a | b; break;
        case Tok::Caret: value = a ^ b; break;
        case Tok::Shl:
            if (b < 0 || b >= 64) return false;
            value = static_cast<int64_t>(static_cast<uint64_t>(a) << b);
            break;
        case Tok::Shr:
            if (b < 0 || b >= 64) return false;
            value = unsignedResult ? static_cast<int64_t>(static_cast<uint64_t>(a) >> b) : (a >> b);
            break;
        case Tok::EqEq: value = a == b ? 1 : 0; break;
        case Tok::NotEq: value = a != b ? 1 : 0; break;
        case Tok::Lt: value = a < b ? 1 : 0; break;
        case Tok::Le: value = a <= b ? 1 : 0; break;
        case Tok::Gt: value = a > b ? 1 : 0; break;
        case Tok::Ge: value = a >= b ? 1 : 0; break;
        default: return false;
    }
    movRegImm64(RAX, static_cast<uint64_t>(value));
    canonicalize(resultT);
    return true;
}

bool NativeCompiler::compileBinary(const BinaryExpr& bin) {
    // MKOD 1.0.4: fold an operation on two literals before any code is emitted.
    if (foldLiteralBinary(bin)) return true;
    TypePtr lhsT = sema_.typeOf(bin.lhs.get());
    TypePtr rhsT = sema_.typeOf(bin.rhs.get());
    if (bin.op == Tok::KwAnd || bin.op == Tok::AmpAmp) {
        const int falseLabel = newLabel();
        const int endLabel = newLabel();
        if (!compileExpr(bin.lhs)) return false;
        testRaxRax();
        jumpIfZero(falseLabel);
        if (!compileExpr(bin.rhs)) return false;
        testRaxRax();
        jumpIfZero(falseLabel);
        movRegImm64(RAX, 1);
        jumpTo(endLabel);
        bindLabel(falseLabel);
        xorEaxEax();
        bindLabel(endLabel);
        return true;
    }
    if (bin.op == Tok::KwOr || bin.op == Tok::PipePipe) {
        const int trueLabel = newLabel();
        const int endLabel = newLabel();
        if (!compileExpr(bin.lhs)) return false;
        testRaxRax();
        jumpIfNotZero(trueLabel);
        if (!compileExpr(bin.rhs)) return false;
        testRaxRax();
        jumpIfNotZero(trueLabel);
        xorEaxEax();
        jumpTo(endLabel);
        bindLabel(trueLabel);
        movRegImm64(RAX, 1);
        bindLabel(endLabel);
        return true;
    }
    if (bin.op == Tok::Plus && isStringTypeOf(lhsT)) {
        const int aSlot = allocTemp();
        const int bSlot = allocTemp();
        if (!compileExpr(bin.lhs)) return false;
        storeRaxLocal(aSlot);
        if (!compileExprCoerced(bin.rhs, makeStringType())) return false;
        storeRaxLocal(bSlot);
        runtimeCall("mk_nat_str_concat", 2, [&]() {
            loadRaxLocal(aSlot); putArg(0);
            loadRaxLocal(bSlot); putArg(1);
        });
        origin_ = StrOrigin::Fresh;
        return true;
    }
    const bool comparison = bin.op == Tok::EqEq || bin.op == Tok::NotEq || bin.op == Tok::KwIs ||
                            bin.op == Tok::Lt || bin.op == Tok::Le || bin.op == Tok::Gt || bin.op == Tok::Ge;
    if (comparison) {
        if (isStringTypeOf(lhsT) || isStringTypeOf(rhsT)) {
            const int aSlot = allocTemp();
            const int bSlot = allocTemp();
            if (!compileExprCoerced(bin.lhs, makeStringType())) return false;
            storeRaxLocal(aSlot);
            if (!compileExprCoerced(bin.rhs, makeStringType())) return false;
            storeRaxLocal(bSlot);
            runtimeCall("mk_nat_str_cmp", 2, [&]() {
                loadRaxLocal(aSlot); putArg(0);
                loadRaxLocal(bSlot); putArg(1);
            });
            // mk_nat_str_cmp returns int32_t in EAX; writing to a 32-bit
            // register zero-extends the upper half, so a -1 result would read
            // as +4294967295 and `>`/`>=` would answer the wrong way.
            // Sign-extend EAX into RAX before comparing.
            rex(true, RAX, 0, RAX); u8(0x63); modrm(3, RAX, RAX);
            cmpRegImm(RAX, 0);
            uint8_t cc = 0x4;
            if (bin.op == Tok::NotEq) cc = 0x5;
            else if (bin.op == Tok::Lt) cc = 0xC;
            else if (bin.op == Tok::Le) cc = 0xE;
            else if (bin.op == Tok::Gt) cc = 0xF;
            else if (bin.op == Tok::Ge) cc = 0xD;
            setCcToRax(cc);
            return true;
        }
        TypePtr common;
        if ((lhsT && lhsT->kind == TypeKind::Pointer) || (rhsT && rhsT->kind == TypeKind::Pointer) ||
            (lhsT && lhsT->kind == TypeKind::Null) || (rhsT && rhsT->kind == TypeKind::Null))
            common = makeIntType(64, false);
        else if (lhsT && (lhsT->kind == TypeKind::Bool || lhsT->kind == TypeKind::Char) &&
                 rhsT && (rhsT->kind == TypeKind::Bool || rhsT->kind == TypeKind::Char))
            common = makeIntType(32, true);
        else common = arithmeticCommon(lhsT, rhsT);
        if (!compileExpr(bin.lhs)) return false;
        coerce(lhsT, common);
        pushRax();
        if (!compileExpr(bin.rhs)) return false;
        coerce(rhsT, common);
        emitCompareCore(bin.op, common);
        return true;
    }

    TypePtr common;
    if (bin.op == Tok::Shl || bin.op == Tok::Shr) {
        common = lhsT && (isIntegerType(lhsT) || isEnumTypeOf(lhsT)) ? lhsT : makeIntType(32, true);
        if (isEnumTypeOf(common)) common = enumBase(common) ? enumBase(common) : makeIntType(32, true);
    } else {
        common = arithmeticCommon(lhsT, rhsT);
    }
    if (!compileExpr(bin.lhs)) return false;
    coerce(lhsT, common);
    pushRax();
    if (!compileExpr(bin.rhs)) return false;
    if (bin.op == Tok::Shl || bin.op == Tok::Shr) {
        canonicalize(rhsT);
    } else {
        coerce(rhsT, common);
    }
    emitBinaryCore(bin.op, common, bin.loc);
    return true;
}

void NativeCompiler::emitBinaryCore(Tok op, const TypePtr& commonType, const SourceLoc& loc) {
    if (isFloatTypeOf(commonType)) {
        const bool dbl = commonType->bits != 32;
        popRcx();
        loadXmmGpr(0, RCX, dbl);
        loadXmmGpr(1, RAX, dbl);
        uint8_t opcode = 0x58;
        if (op == Tok::Minus) opcode = 0x5C;
        else if (op == Tok::Star) opcode = 0x59;
        else if (op == Tok::Slash) opcode = 0x5E;
        sseBinary(dbl ? 0xF2 : 0xF3, opcode, 0, 1);
        storeGprXmm(RAX, 0, dbl);
        return;
    }
    if (op == Tok::Slash || op == Tok::Percent) {
        movRegReg(R8, RAX);
        popRax();
        rex(true, R8, 0, R8); u8(0x85); modrm(3, R8 & 7, R8 & 7);
        const int ok = newLabel();
        jumpIfNotZero(ok);
        const std::string site = siteKey(loc);
        if (site.empty()) {
            runtimeCall(op == Tok::Slash ? "mk_rt_panic_div_zero" : "mk_rt_panic_mod_zero", 0, []() {});
        } else {
            runtimeCall(op == Tok::Slash ? "mk_rt_panic_div_zero_at" : "mk_rt_panic_mod_zero_at", 1,
                        [&]() { emitSiteArg(site, 0); });
        }
        bindLabel(ok);
        // MKOD 1.0.4: a division whose operands are 32-bit (i32/u32) runs in
        // the 32-bit form (cdq + idiv r32d): the operands are already
        // canonical 32-bit values, and the 32-bit divide is about twice as
        // fast as the 64-bit one on x64. 64-bit operands keep idiv r64.
        const bool narrow = commonType &&
                            (commonType->kind == TypeKind::Int || commonType->kind == TypeKind::Uint) &&
                            commonType->bits <= 32;
        if (narrow) {
            auto divReg32 = [&](int ext) {
                if (R8 >= 8) rex(false, 0, 0, R8);
                u8(0xF7); modrm(3, ext, R8 & 7);
            };
            if (commonType->kind == TypeKind::Uint) {
                xorEdxEdx();
                divReg32(6);
            } else {
                cdq();
                divReg32(7);
            }
            if (op == Tok::Percent) movRegReg32(RAX, RDX);
            canonicalize(commonType);
            return;
        }
        auto divReg = [&](int ext) { rex(true, 0, 0, R8); u8(0xF7); modrm(3, ext, R8 & 7); };
        if (commonType && commonType->kind == TypeKind::Uint) {
            xorEdxEdx();
            divReg(6);
        } else {
            cqo();
            divReg(7);
        }
        if (op == Tok::Percent) movRegReg(RAX, RDX);
        canonicalize(commonType);
        return;
    }
    if (op == Tok::Shl || op == Tok::Shr) {
        movRegReg(RCX, RAX);
        popRax();
        if (op == Tok::Shl) shiftRaxCl(4);
        else shiftRaxCl(commonType && commonType->kind == TypeKind::Uint ? 5 : 7);
        canonicalize(commonType);
        return;
    }
    popRcx();
    if (op == Tok::Plus) addRegReg(RAX, RCX);
    else if (op == Tok::Minus) { subRegReg(RCX, RAX); movRegReg(RAX, RCX); }
    else if (op == Tok::Star) imulRegReg(RAX, RCX);
    else if (op == Tok::Amp) andRegReg(RAX, RCX);
    else if (op == Tok::Pipe) orRegReg(RAX, RCX);
    else if (op == Tok::Caret) xorReg(RAX, RCX);
    canonicalize(commonType);
}

void NativeCompiler::emitCompareCore(Tok op, const TypePtr& commonType) {
    if (isFloatTypeOf(commonType)) {
        popRcx();
        emitCompareRegsCore(op, commonType);
        return;
    }
    popRcx();
    emitCompareRegsCore(op, commonType);
}

// MKOD 1.0.3: compare with the lhs already in RCX and the rhs in RAX. Lets
// loop headers load the bound straight from its stack slot instead of pushing
// and popping the lhs every iteration.
void NativeCompiler::emitCompareRegsCore(Tok op, const TypePtr& commonType) {
    if (isFloatTypeOf(commonType)) {
        const bool dbl = commonType->bits != 32;
        loadXmmGpr(0, RCX, dbl);
        loadXmmGpr(1, RAX, dbl);
        ucomis(dbl, 0, 1);
        uint8_t cc = 0x4;
        if (op == Tok::NotEq) cc = 0x5;
        else if (op == Tok::Lt) cc = 0x2;
        else if (op == Tok::Le) cc = 0x6;
        else if (op == Tok::Gt) cc = 0x7;
        else if (op == Tok::Ge) cc = 0x3;
        setCcToRax(cc);
        return;
    }
    cmpRegReg(RCX, RAX);
    const bool unsignedCmp = commonType && commonType->kind == TypeKind::Uint;
    uint8_t cc = 0x4;
    if (op == Tok::NotEq) cc = 0x5;
    else if (op == Tok::Lt) cc = unsignedCmp ? 0x2 : 0xC;
    else if (op == Tok::Le) cc = unsignedCmp ? 0x6 : 0xE;
    else if (op == Tok::Gt) cc = unsignedCmp ? 0x7 : 0xF;
    else if (op == Tok::Ge) cc = unsignedCmp ? 0x3 : 0xD;
    setCcToRax(cc);
}

// MKOD 1.0.3: branch on an integer comparison without materialising the 0/1
// result. `if a < b` / `while i < n` used to emit setcc + movzx + test + jz;
// here the comparison jumps straight to the false label, and a constant
// right-hand side folds into the `cmp` immediate. Conditions that are not
// plain integer comparisons keep the evaluate-then-test path.
bool NativeCompiler::compileCondition(const ExprPtr& cond, int falseLabel) {
    // MKOD 1.0.4: a literal condition needs no code at all - `if true` never
    // jumps, `if false` always does (a folded `1 + 1 == 2` lands here too).
    if (cond && cond->kind == ExprKind::Bool) {
        if (!std::static_pointer_cast<BoolLitExpr>(cond)->value) jumpTo(falseLabel);
        return true;
    }
    if (cond && cond->kind == ExprKind::Binary) {
        auto bin = std::static_pointer_cast<BinaryExpr>(cond);
        const Tok op = bin->op;
        const bool comparison = op == Tok::EqEq || op == Tok::NotEq || op == Tok::Lt ||
                                op == Tok::Le || op == Tok::Gt || op == Tok::Ge;
        TypePtr lhsT = sema_.typeOf(bin->lhs.get());
        TypePtr rhsT = sema_.typeOf(bin->rhs.get());
        if (comparison && !isStringTypeOf(lhsT) && !isStringTypeOf(rhsT) &&
            !isFloatTypeOf(lhsT) && !isFloatTypeOf(rhsT)) {
            TypePtr common;
            if ((lhsT && lhsT->kind == TypeKind::Pointer) || (rhsT && rhsT->kind == TypeKind::Pointer) ||
                (lhsT && lhsT->kind == TypeKind::Null) || (rhsT && rhsT->kind == TypeKind::Null))
                common = makeIntType(64, false);
            else if (lhsT && (lhsT->kind == TypeKind::Bool || lhsT->kind == TypeKind::Char) &&
                     rhsT && (rhsT->kind == TypeKind::Bool || rhsT->kind == TypeKind::Char))
                common = makeIntType(32, true);
            else common = arithmeticCommon(lhsT, rhsT);
            const bool unsignedCmp = common && common->kind == TypeKind::Uint;
            // Condition code for "the comparison is false" (jump to falseLabel).
            uint8_t cc = 0x5;  // == -> jump when not equal
            if (op == Tok::NotEq) cc = 0x4;
            else if (op == Tok::Lt) cc = unsignedCmp ? 0x3 : 0xD;
            else if (op == Tok::Le) cc = unsignedCmp ? 0x7 : 0xF;
            else if (op == Tok::Gt) cc = unsignedCmp ? 0x6 : 0xE;
            else if (op == Tok::Ge) cc = unsignedCmp ? 0x2 : 0xC;
            if (bin->rhs && bin->rhs->kind == ExprKind::Int) {
                auto lit = std::static_pointer_cast<IntLitExpr>(bin->rhs);
                const int64_t raw = lit->isUnsigned ? static_cast<int64_t>(lit->uvalue) : lit->value;
                if (raw >= -2147483648LL && raw <= 2147483647LL) {
                    if (!compileExpr(bin->lhs)) return false;
                    coerce(lhsT, common);
                    cmpRegImm(RAX, static_cast<int32_t>(raw));
                    jumpCc(cc, falseLabel);
                    return true;
                }
            }
            if (!compileExpr(bin->lhs)) return false;
            coerce(lhsT, common);
            pushRax();
            if (!compileExpr(bin->rhs)) return false;
            coerce(rhsT, common);
            popRcx();
            cmpRegReg(RCX, RAX);
            jumpCc(cc, falseLabel);
            return true;
        }
    }
    if (!compileExpr(cond)) return false;
    testRaxRax();
    jumpIfZero(falseLabel);
    return true;
}

bool NativeCompiler::compileAssign(const std::shared_ptr<AssignStmt>& assign) {
    if (!assign || !assign->target) return fail("native backend: missing assignment target");
    // MKOD 1.0.3: a plain local scalar target lives in a fixed [rbp-offset]
    // slot, so `x = e` / `x op= e` needs no lvalue address round-trip (lea ->
    // address temp -> load address -> load old -> ... -> store through address).
    if (assign->target->kind == ExprKind::Ident) {
        auto id = std::static_pointer_cast<IdentExpr>(assign->target);
        const int offset = findLocal(id->name);
        const TypePtr slotT = sema_.typeOf(assign->target.get());
        // MKOD 1.0.4: `s += x` and `s = s + x` on a local str append to the
        // object the binding already owns instead of building a new std::string
        // per iteration (the concat object was leaked right after being copied
        // into `s`). Only when the right-hand side does not mention `s` itself:
        // that keeps the runtime call away from appending a string to itself.
        if (offset >= 0 && isStringTypeOf(slotT) && !localIsReference(id->name) &&
            (assign->op == Tok::PlusEq || assign->op == Tok::Assign)) {
            ExprPtr rhs;
            if (assign->op == Tok::PlusEq) {
                rhs = assign->value;
            } else if (assign->value && assign->value->kind == ExprKind::Binary) {
                auto bin = std::static_pointer_cast<BinaryExpr>(assign->value);
                if (bin->op == Tok::Plus && bin->lhs && bin->lhs->kind == ExprKind::Ident &&
                    std::static_pointer_cast<IdentExpr>(bin->lhs)->name == id->name) {
                    rhs = bin->rhs;
                }
            }
            if (rhs) {
                ParamWriteScan mention(id->name);
                if (!mention.mentions(rhs)) {
                    if (!compileExprCoerced(rhs, makeStringType())) return false;
                    const int rhsSlot = allocTemp();
                    storeRaxLocal(rhsSlot);
                    runtimeCall("mk_nat_str_append", 2, [&]() {
                        loadRaxLocal(offset); putArg(0);
                        loadRaxLocal(rhsSlot); putArg(1);
                    });
                    return true;
                }
            }
        }
        // MKOD 1.0.6: every owning type (str, array, struct, closure, Option,
        // Result, enum with data, interface box, range) is a heap object, so an
        // assignment to such a local goes through the copying path below.
        const bool localScalar = offset >= 0 && slotT && !typeIsOwning(slotT) &&
                                 !localIsReference(id->name);
        if (localScalar) {
            if (assign->op == Tok::Assign) {
                if (!compileExprCoerced(assign->value, slotT)) return false;
                storeRaxLocal(offset);
                return true;
            }
            TypePtr valueT = sema_.typeOf(assign->value.get());
            const bool shift = assign->op == Tok::ShlEq || assign->op == Tok::ShrEq;
            TypePtr common = shift ? slotT : arithmeticCommon(slotT, valueT);
            if (isEnumTypeOf(common)) common = enumBase(common) ? enumBase(common) : makeIntType(32, true);
            loadRaxLocal(offset);
            coerce(slotT, common);
            pushRax();
            if (!compileExpr(assign->value)) return false;
            if (shift) canonicalize(valueT); else coerce(valueT, common);
            Tok binOp = Tok::Plus;
            switch (assign->op) {
                case Tok::PlusEq: binOp = Tok::Plus; break;
                case Tok::MinusEq: binOp = Tok::Minus; break;
                case Tok::StarEq: binOp = Tok::Star; break;
                case Tok::SlashEq: binOp = Tok::Slash; break;
                case Tok::PercentEq: binOp = Tok::Percent; break;
                case Tok::AmpEq: binOp = Tok::Amp; break;
                case Tok::PipeEq: binOp = Tok::Pipe; break;
                case Tok::CaretEq: binOp = Tok::Caret; break;
                case Tok::ShlEq: binOp = Tok::Shl; break;
                case Tok::ShrEq: binOp = Tok::Shr; break;
                default: return fail("native backend: unsupported compound assignment");
            }
            emitBinaryCore(binOp, common, assign->loc);
            coerce(common, slotT);
            storeRaxLocal(offset);
            return true;
        }
    }
    bool ok = false;
    LValue lv = compileLValue(assign->target, ok);
    if (!ok) return fail("native backend: invalid assignment target");
    const int addrSlot = allocTemp();
    storeRaxLocal(addrSlot);
    const TypePtr targetT = lv.type;
    if (assign->op == Tok::Assign) {
        if (!compileExprCoerced(assign->value, targetT)) return false;
        const bool owning = typeIsOwning(targetT);
        if (owning && lv.mode != LMode::StringObj && lv.mode != LMode::StructBlock &&
            lv.mode != LMode::StructOwned)
            cloneValue(targetT);
        if (owning && lv.mode == LMode::Slot64) {
            // MKOD 1.0.6: a plain store (`x = v`, `p.f = v`, `a[i] = v`) makes
            // the target own the value: the value is taken off the temp list
            // and the old object of a releasable local target is released. Any
            // other old object is left alone, it may still be referenced.
            const int newSlot = allocTemp();
            storeRaxLocal(newSlot);
            int oldOffset = -1;
            bool refTarget = false;
            if (assign->target->kind == ExprKind::Ident) {
                const std::string& name = std::static_pointer_cast<IdentExpr>(assign->target)->name;
                // MKOD 1.0.6: an assignment through a `ref T` parameter replaces
                // the caller's value, so the object the caller owned is released
                // through the address instead of the reference slot itself.
                if (localIsReference(name)) {
                    refTarget = true;
                } else {
                    for (size_t i = locals_.size(); i > 0; --i) {
                        if (locals_[i - 1].name == name && locals_[i - 1].release) {
                            oldOffset = locals_[i - 1].offset;
                            break;
                        }
                    }
                }
            }
            if (oldOffset >= 0) emitOwnReleaseSlot(oldOffset);
            if (refTarget) {
                loadRaxLocal(addrSlot);
                loadRegMem64(RAX, RAX, 0);
                runtimeCall("mk_nat_own_release", 1, [&]() { putArg(0); });
            }
            // MKOD 1.0.6 stage 1b: a struct field or an array element owns its
            // object, so the old one is released before the new one is stored.
            bool ownedSlot = false;
            if (assign->target->kind == ExprKind::Member) {
                auto member = std::static_pointer_cast<MemberExpr>(assign->target);
                auto it = sema_.members.find(member.get());
                // MKOD 1.0.6 stage 1b: a field of a struct reached through a
                // pointer (`p.f = v`, the object of a `new`) owns its value just
                // like a field of a struct binding does, so the old object is
                // released before the new one is stored.
                const TypePtr baseT = member->base ? sema_.typeOf(member->base.get()) : nullptr;
                ownedSlot = it != sema_.members.end() &&
                            it->second.kind == MemberRef::Kind::Field && baseT != nullptr &&
                            (isStructTypeOf(baseT) || isPointerType(baseT));
            } else if (assign->target->kind == ExprKind::Index) {
                auto index = std::static_pointer_cast<IndexExpr>(assign->target);
                ownedSlot = index->base && isArrayTypeOf(sema_.typeOf(index->base.get()));
            }
            if (oldOffset < 0 && ownedSlot) {
                loadRaxLocal(addrSlot);
                loadRegMem64(RAX, RAX, 0);
                runtimeCall("mk_nat_own_release", 1, [&]() { putArg(0); });
            }
            loadRaxLocal(newSlot);
            // MKOD 1.0.6 stage 1b: only a value the statement tracked (a call
            // that hands over a fresh object) needs the keep; a copy the
            // compiler made for this store is owned from the start. A `Weak<T>`
            // copy is the exception again: it is a fresh handle on the temp list.
            const bool weakCopy = targetT != nullptr && targetT->kind == TypeKind::Weak;
            if (weakCopy || exprAllocates(assign->value)) emitKeepRax();
        }
        storeToAddress(lv.mode, targetT, addrSlot);
        return true;
    }
    loadRaxLocal(addrSlot);
    loadFromAddress(lv.mode, lv.type);
    if (assign->op == Tok::PlusEq && isStringTypeOf(targetT)) {
        const int oldSlot = allocTemp();
        storeRaxLocal(oldSlot);
        if (!compileExprCoerced(assign->value, targetT)) return false;
        const int newSlot = allocTemp();
        storeRaxLocal(newSlot);
        runtimeCall("mk_nat_str_concat", 2, [&]() {
            loadRaxLocal(oldSlot); putArg(0);
            loadRaxLocal(newSlot); putArg(1);
        });
        storeToAddress(lv.mode, targetT, addrSlot);
        return true;
    }
    TypePtr valueT = sema_.typeOf(assign->value.get());
    const bool shift = assign->op == Tok::ShlEq || assign->op == Tok::ShrEq;
    TypePtr common = shift ? targetT : arithmeticCommon(targetT, valueT);
    if (isEnumTypeOf(common)) common = enumBase(common) ? enumBase(common) : makeIntType(32, true);
    coerce(targetT, common);
    const int oldSlot = allocTemp();
    storeRaxLocal(oldSlot);
    if (!compileExpr(assign->value)) return false;
    if (shift) canonicalize(valueT); else coerce(valueT, common);
    const int rhsSlot = allocTemp();
    storeRaxLocal(rhsSlot);
    loadRaxLocal(oldSlot);
    pushRax();
    loadRaxLocal(rhsSlot);
    Tok binOp = Tok::Plus;
    switch (assign->op) {
        case Tok::PlusEq: binOp = Tok::Plus; break;
        case Tok::MinusEq: binOp = Tok::Minus; break;
        case Tok::StarEq: binOp = Tok::Star; break;
        case Tok::SlashEq: binOp = Tok::Slash; break;
        case Tok::PercentEq: binOp = Tok::Percent; break;
        case Tok::AmpEq: binOp = Tok::Amp; break;
        case Tok::PipeEq: binOp = Tok::Pipe; break;
        case Tok::CaretEq: binOp = Tok::Caret; break;
        case Tok::ShlEq: binOp = Tok::Shl; break;
        case Tok::ShrEq: binOp = Tok::Shr; break;
        default: return fail("native backend: unsupported compound assignment");
    }
    emitBinaryCore(binOp, common, assign->loc);
    coerce(common, targetT);
    storeToAddress(lv.mode, targetT, addrSlot);
    return true;
}

// ---------------------------------------------------------------------------
// MKOD 1.0.5 stage 4: Option<T> / Result<T, E>.
//
// A value is a heap block of 8-byte slots, the same shape as a struct:
//   Option<T>      [0] has  [8] value
//   Result<T, E>   [0] ok   [8] value   [16] error
// The C++ backend uses mkod::Option / mkod::Result with the same fields.
// ---------------------------------------------------------------------------
bool NativeCompiler::compileCtorValue(const Expr* node, const std::string& op, const ExprPtr& arg) {
    const TypePtr type = sema_.typeOf(node);
    if (!type) return fail("native backend: untyped Option/Result constructor");
    // MKOD 1.0.6 stage 3: `Box(v)` / `Rc(v)`. A `Box<T>` is a one-slot block that
    // owns the value; an `Rc<T>` is the runtime's control block `{weak, value}`
    // with one strong handle.
    if (op == "boxNew" || op == "rcNew") {
        const TypePtr want = type->elem;
        if (!arg) return fail("native backend: Box/Rc constructor without a value");
        if (!compileExprCoerced(arg, want)) return false;
        cloneValue(want);
        // The payload slot owns the value.
        if (typeIsOwning(want) && exprAllocates(arg)) emitKeepRax();
        const int valueSlot = allocTemp();
        storeRaxLocal(valueSlot);
        if (op == "boxNew") {
            runtimeCall("mk_nat_block_alloc", 2, [&]() {
                movRegImm64(RAX, 8);
                putArg(0);
                emitDescArg(type, 1);
            });
            const int blockSlot = allocTemp();
            storeRaxLocal(blockSlot);
            loadRegMem64(RCX, RBP, -blockSlot);
            loadRaxLocal(valueSlot);
            storeRegMem64(RCX, 0, RAX);
            loadRaxLocal(blockSlot);
        } else {
            runtimeCall("mk_nat_rc_new", 2, [&]() {
                loadRaxLocal(valueSlot);
                putArg(0);
                emitDescArg(type, 1);
            });
        }
        // The handle is a fresh one: a binding that takes it over keeps it as it is.
        origin_ = StrOrigin::Fresh;
        return true;
    }
    const bool result = isResultType(type);
    const bool isErr = op == "resErr";
    const bool carries = op == "optSome" || op == "resOk" || isErr;
    const int size = result ? 24 : 16;
    int valueSlot = -1;
    if (carries) {
        const TypePtr want = isErr ? type->elem2 : type->elem;
        if (!arg) return fail("native backend: Option/Result constructor without a value");
        if (!compileExprCoerced(arg, want)) return false;
        cloneValue(want);
        // MKOD 1.0.6 stage 1b: the payload slot owns the value.
        if (typeIsOwning(want) && exprAllocates(arg)) emitKeepRax();
        valueSlot = allocTemp();
        storeRaxLocal(valueSlot);
    }
    runtimeCall("mk_nat_block_alloc", 2, [&]() {
        movRegImm64(RAX, static_cast<uint64_t>(size));
        putArg(0);
        emitDescArg(type, 1);
    });
    const int blockSlot = allocTemp();
    storeRaxLocal(blockSlot);
    if (op == "optSome" || op == "resOk") {
        loadRegMem64(RCX, RBP, -blockSlot);
        movRegImm64(RAX, 1);
        storeRegMem64(RCX, 0, RAX);
    }
    if (valueSlot >= 0) {
        loadRegMem64(RCX, RBP, -blockSlot);
        loadRaxLocal(valueSlot);
        storeRegMem64(RCX, isErr ? 16 : 8, RAX);
    }
    loadRaxLocal(blockSlot);
    return true;
}

bool NativeCompiler::compileOptionBuiltin(const CallExpr& call, const BuiltinCall& builtin) {
    const std::string& op = builtin.op;
    const TypePtr recvType = builtin.receiverType;
    if (!recvType) return fail("native backend: Option/Result method without a receiver type");
    const bool result = isResultType(recvType);
    const TypePtr payload = recvType->elem;
    const TypePtr errType = result ? recvType->elem2 : nullptr;
    ExprPtr recv;
    if (call.callee && call.callee->kind == ExprKind::Member) {
        recv = std::static_pointer_cast<MemberExpr>(call.callee)->base;
    }
    if (!recv) return fail("native backend: Option/Result method without a receiver");
    if (!compileExpr(recv)) return false;
    const int recvSlot = allocTemp();
    storeRaxLocal(recvSlot);

    // is_some / is_none / is_ok / is_err: a bool from the flag word.
    if (op == "optIsSome" || op == "optIsNone" || op == "resIsOk" || op == "resIsErr") {
        const bool wantSet = op == "optIsSome" || op == "resIsOk";
        loadRaxLocal(recvSlot);
        loadRegMem64(RAX, RAX, 0);
        testRegReg(RAX, RAX);
        setCcToRax(wantSet ? 0x5 : 0x4);   // setne / sete
        return true;
    }

    // unwrap / unwrap_err: panic on the other variant.
    const bool unwrapErr = op == "resUnwrapErr";
    if (op == "optUnwrap" || op == "resUnwrap" || unwrapErr) {
        const int bad = newLabel();
        const int done = newLabel();
        loadRaxLocal(recvSlot);
        loadRegMem64(RAX, RAX, 0);
        testRegReg(RAX, RAX);
        jumpCc(unwrapErr ? 0x5 : 0x4, bad);   // unwrap_err fails on Ok
        loadRaxLocal(recvSlot);
        loadRegMem64(RAX, RAX, unwrapErr ? 16 : 8);
        origin_ = StrOrigin::Unknown;
        cloneValue(unwrapErr ? errType : payload);
        // MKOD 1.0.6 stage 1b: the copy is a temporary of this expression until a
        // binding or a field takes it over.
        if (typeIsOwning(unwrapErr ? errType : payload)) emitTrackRax();
        jumpTo(done);
        bindLabel(bad);
        const std::string site = siteKey(call.loc);
        const char* helper = unwrapErr
                                 ? "mk_rt_panic_unwrap_ok"
                                 : (result ? "mk_rt_panic_unwrap_err" : "mk_rt_panic_unwrap_none");
        runtimeCall(helper, 1, [&]() { emitSiteArg(site, 0); });
        bindLabel(done);
        return true;
    }

    // unwrap_or(value): the payload when present, the argument otherwise.
    if (op == "optUnwrapOr" || op == "resUnwrapOr") {
        if (call.args.empty()) return fail("native backend: unwrap_or without an argument");
        const int fallback = newLabel();
        const int done = newLabel();
        loadRaxLocal(recvSlot);
        loadRegMem64(RAX, RAX, 0);
        testRegReg(RAX, RAX);
        jumpIfZero(fallback);
        loadRaxLocal(recvSlot);
        loadRegMem64(RAX, RAX, 8);
        origin_ = StrOrigin::Unknown;
        cloneValue(payload);
        if (typeIsOwning(payload)) emitTrackRax();
        jumpTo(done);
        bindLabel(fallback);
        if (!compileExprCoerced(call.args[0], payload)) return false;
        cloneValue(payload);
        if (typeIsOwning(payload)) emitTrackRax();
        bindLabel(done);
        return true;
    }
    return fail("native backend: unknown Option/Result method '" + op + "'");
}

// MKOD 1.0.6 stage 3: `Box<T>` / `Rc<T>` / `Weak<T>` methods.
//
// A `Box<T>` is a one-slot block `{value}`; an `Rc<T>` is the runtime's control
// block `{weak count, value}` whose header counts the strong handles; a
// `Weak<T>` handle is a one-slot block pointing at that control block. `get()`
// hands out a copy of the value (the block keeps owning the one it holds), so
// the result joins the statement temp list until a binding takes it over.
bool NativeCompiler::compileHeapBuiltin(const CallExpr& call, const BuiltinCall& builtin) {
    const std::string& op = builtin.op;
    const TypePtr recvType = builtin.receiverType;
    if (!recvType) return fail("native backend: Box/Rc/Weak method without a receiver type");
    ExprPtr recv;
    if (call.callee && call.callee->kind == ExprKind::Member) {
        recv = std::static_pointer_cast<MemberExpr>(call.callee)->base;
    }
    if (!recv) return fail("native backend: Box/Rc/Weak method without a receiver");
    if (!compileExpr(recv)) return false;
    const int recvSlot = allocTemp();
    storeRaxLocal(recvSlot);
    const TypePtr valueType = recvType->elem;

    auto valueFromSlot = [&](int offset) {
        loadRaxLocal(recvSlot);
        loadRegMem64(RAX, RAX, offset);
        origin_ = StrOrigin::Unknown;
        cloneValue(valueType);
        if (typeIsOwning(valueType)) emitTrackRax();
    };
    auto storeValue = [&](const char* helper, int descSlot) -> bool {
        if (call.args.empty()) return fail("native backend: " + op + " without an argument");
        if (!compileExprCoerced(call.args[0], valueType)) return false;
        cloneValue(valueType);
        // The slot owns the copy the compiler just made.
        if (typeIsOwning(valueType) && exprAllocates(call.args[0])) emitKeepRax();
        const int valueSlot = allocTemp();
        storeRaxLocal(valueSlot);
        runtimeCall(helper, 3, [&]() {
            loadRaxLocal(recvSlot); putArg(0);
            loadRaxLocal(valueSlot); putArg(1);
            emitDescArg(recvType, 2);
        });
        (void)descSlot;
        return true;
    };

    if (op == "boxGet") {
        valueFromSlot(0);
        return true;
    }
    if (op == "boxSet") return storeValue("mk_nat_box_set_value", 0);
    if (op == "rcGet") {
        valueFromSlot(8);
        return true;
    }
    if (op == "rcSet") return storeValue("mk_nat_rc_set_value", 0);
    if (op == "rcClone") {
        runtimeCall("mk_nat_rc_clone", 1, [&]() { loadRaxLocal(recvSlot); putArg(0); });
        // The clone is one more strong handle; nothing was allocated, so the
        // statement's temp list has to be told about it explicitly.
        emitTrackRax();
        origin_ = StrOrigin::Fresh;
        return true;
    }
    if (op == "rcDowngrade") {
        runtimeCall("mk_nat_rc_downgrade", 1, [&]() { loadRaxLocal(recvSlot); putArg(0); });
        origin_ = StrOrigin::Fresh;
        return true;
    }
    if (op == "rcStrongCount") {
        runtimeCall("mk_nat_rc_strong_count", 1, [&]() { loadRaxLocal(recvSlot); putArg(0); });
        return true;
    }
    if (op == "rcWeakCount") {
        runtimeCall("mk_nat_rc_weak_count", 1, [&]() { loadRaxLocal(recvSlot); putArg(0); });
        return true;
    }
    if (op == "weakStrongCount") {
        runtimeCall("mk_nat_weak_strong_count", 1, [&]() { loadRaxLocal(recvSlot); putArg(0); });
        return true;
    }
    if (op == "weakWeakCount") {
        runtimeCall("mk_nat_weak_weak_count", 1, [&]() { loadRaxLocal(recvSlot); putArg(0); });
        return true;
    }
    if (op == "weakUpgrade") {
        // `upgrade()` is `Some(rc)` while a strong handle exists and `None` once
        // the value is gone. The block is a two-slot Option the statement owns
        // until a binding or a field takes it over.
        const TypePtr optionType = sema_.typeOf(&call);
        if (!optionType) return fail("native backend: untyped upgrade()");
        runtimeCall("mk_nat_weak_upgrade", 1, [&]() { loadRaxLocal(recvSlot); putArg(0); });
        const int handleSlot = allocTemp();
        storeRaxLocal(handleSlot);
        runtimeCall("mk_nat_block_alloc", 2, [&]() {
            movRegImm64(RAX, 16);
            putArg(0);
            emitDescArg(optionType, 1);
        });
        const int blockSlot = allocTemp();
        storeRaxLocal(blockSlot);
        const int skip = newLabel();
        loadRaxLocal(handleSlot);
        testRaxRax();
        jumpIfZero(skip);
        loadRegMem64(RCX, RBP, -blockSlot);
        movRegImm64(RAX, 1);
        storeRegMem64(RCX, 0, RAX);
        loadRegMem64(RCX, RBP, -blockSlot);
        loadRaxLocal(handleSlot);
        storeRegMem64(RCX, 8, RAX);
        bindLabel(skip);
        loadRaxLocal(blockSlot);
        origin_ = StrOrigin::Fresh;
        return true;
    }
    return fail("native backend: unknown Box/Rc/Weak method '" + op + "'");
}

// `expr?`: unwrap the payload, or return the function's own None / Err.
bool NativeCompiler::compileTry(const std::shared_ptr<TryExpr>& t) {
    if (!t->expr) return fail("native backend: empty '?' operand");
    const TypePtr inner = sema_.typeOf(t->expr.get());
    if (!inner) return fail("native backend: untyped '?' operand");
    const TypePtr fnRet = currentFunction_ ? currentFunction_->ret : nullptr;
    if (!fnRet) return fail("native backend: '?' outside a function");
    if (!compileExpr(t->expr)) return false;
    const int srcSlot = allocTemp();
    storeRaxLocal(srcSlot);
    const int failLabel = newLabel();
    const int doneLabel = newLabel();
    loadRaxLocal(srcSlot);
    loadRegMem64(RAX, RAX, 0);
    testRegReg(RAX, RAX);
    jumpIfZero(failLabel);
    loadRaxLocal(srcSlot);
    loadRegMem64(RAX, RAX, 8);
    origin_ = StrOrigin::Unknown;
    cloneValue(inner->elem);
    // MKOD 1.0.6 stage 1b: the payload copy is a temporary of this expression
    // until a binding or a field takes it over.
    if (typeIsOwning(inner->elem)) emitTrackRax();
    jumpTo(doneLabel);
    bindLabel(failLabel);
    {
        const bool resultRet = isResultType(fnRet);
        const int size = resultRet ? 24 : 16;
        runtimeCall("mk_nat_block_alloc", 2, [&]() {
            movRegImm64(RAX, static_cast<uint64_t>(size));
            putArg(0);
            emitDescArg(fnRet, 1);
        });
        const int blockSlot = allocTemp();
        storeRaxLocal(blockSlot);
        if (resultRet) {
            // The error travels with the value: copy it into the new block.
            loadRaxLocal(srcSlot);
            loadRegMem64(RAX, RAX, 16);
            origin_ = StrOrigin::Unknown;
            cloneValue(fnRet->elem2);
            const int errSlot = allocTemp();
            storeRaxLocal(errSlot);
            loadRegMem64(RCX, RBP, -blockSlot);
            loadRaxLocal(errSlot);
            storeRegMem64(RCX, 16, RAX);
        }
        loadRaxLocal(blockSlot);
    }
    if (!deferStack_.empty()) {
        const int valueSlot = allocTemp();
        storeRaxLocal(valueSlot);
        if (!emitDefersFrom(0)) return false;
        loadRaxLocal(valueSlot);
    }
    // MKOD 1.0.6: `?` returns from the function here, so the live bindings and
    // the temporaries are released before the jump. The None / Err block the
    // caller receives is taken off the temp list first.
    if (currentFunction_ != nullptr && inlineDepth_ == 0) {
        const int valueSlot = allocTemp();
        storeRaxLocal(valueSlot);
        loadRaxLocal(valueSlot);
        emitKeepRax();
        emitReleaseLocalsFrom(0);
        emitReleaseTempsForExit();
        loadRaxLocal(valueSlot);
    }
    jumpTo(returnLabel_);
    bindLabel(doneLabel);
    return true;
}

bool NativeCompiler::compileBuiltinCall(const CallExpr& call, const BuiltinCall& builtin) {
    // MKOD 1.0.5 stage 4: Option<T> / Result<T, E> methods.
    if (builtin.op.rfind("opt", 0) == 0 || builtin.op.rfind("res", 0) == 0) {
        return compileOptionBuiltin(call, builtin);
    }
    // MKOD 1.0.6 stage 3: Box<T> / Rc<T> / Weak<T> methods.
    if (builtin.op.rfind("box", 0) == 0 || builtin.op.rfind("rc", 0) == 0 ||
        builtin.op.rfind("weak", 0) == 0) {
        return compileHeapBuiltin(call, builtin);
    }
    ExprPtr recv;
    if (call.callee && call.callee->kind == ExprKind::Member) {
        recv = std::static_pointer_cast<MemberExpr>(call.callee)->base;
    } else if (!call.args.empty()) {
        recv = call.args[0];
    }
    const bool recvArr = isArrayTypeOf(builtin.receiverType);
    const bool recvStr = isStringTypeOf(builtin.receiverType);
    const int kind = recvArr ? elementKind(builtin.receiverType->elem) : 0;
    auto evalSlot = [&](const ExprPtr& e, const TypePtr& want, int& slot) -> bool {
        if (!compileExprCoerced(e, want)) return false;
        slot = allocTemp();
        storeRaxLocal(slot);
        return true;
    };
    int recvSlot = -1;
    if (recv) {
        if (!evalSlot(recv, recvArr ? builtin.receiverType : makeStringType(), recvSlot)) return false;
    }
    auto loadArg = [&](int slot, int argIndex) {
        loadRaxLocal(slot); putArg(argIndex);
    };
    const std::string& op = builtin.op;

    // ---- length -----------------------------------------------------------
    if (op == "rtLen") {
        if (recvArr) {
            runtimeCall("mk_nat_arr_len", 2, [&]() {
                loadArg(recvSlot, 0);
                movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            });
        } else {
            runtimeCall("mk_nat_str_len", 1, [&]() { loadArg(recvSlot, 0); });
            coerce(makeIntType(32, true), makeIntType(32, true));
        }
        return true;
    }

    // ---- array mutators / queries ---------------------------------------
    auto arrayCall = [&](const char* name, const std::vector<int>& argSlots, bool withValue) -> bool {
        const int n = 2 + static_cast<int>(argSlots.size()) + (withValue ? 0 : 0);
        (void)n;
        runtimeCall(name, 2 + static_cast<int>(argSlots.size()), [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            for (size_t i = 0; i < argSlots.size(); ++i) loadArg(argSlots[i], static_cast<int>(i) + 2);
        });
        return true;
    };

    if (op == "arrayPush") {
        TypePtr elemT = builtin.receiverType->elem;
        int valSlot = -1;
        if (!evalSlot(call.args[0], elemT, valSlot)) return false;
        const bool owningElem = typeIsOwning(elemT) && !isStringTypeOf(elemT);
        if (owningElem) {
            // MKOD 1.0.6 stage 1b: the copy is owned by the array element. A
            // value the statement tracked (`Rc(v)`, `Box(v)`, `clone()`) is
            // taken off the temp list, and a `Weak<T>` copy is a new handle on
            // that list even when the source is a plain binding, so both are
            // kept; a copy the compiler made is owned from the start.
            loadRaxLocal(valSlot); cloneValue(elemT);
            const bool weakCopy = elemT != nullptr && elemT->kind == TypeKind::Weak;
            if (weakCopy || exprAllocates(call.args[0])) emitKeepRax();
            storeRaxLocal(valSlot);
        }
        runtimeCall("mk_nat_arr_push", 3, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            loadArg(valSlot, 2);
        });
        xorEaxEax();
        return true;
    }
    if (op == "arrayPop") {
        const std::string site = siteKey(call.loc);
        runtimeCall("mk_nat_arr_pop_at", 3, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            emitSiteArg(site, 2);
        });
        return true;
    }
    if (op == "arrayFirst" || op == "arrayLast") {
        const std::string site = siteKey(call.loc);
        runtimeCall(op == "arrayFirst" ? "mk_nat_arr_first_at" : "mk_nat_arr_last_at", 3, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            emitSiteArg(site, 2);
        });
        return true;
    }
    if (op == "arrayClear") {
        runtimeCall("mk_nat_arr_clear", 2, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
        });
        return true;
    }
    if (op == "arrayInsert") {
        TypePtr elemT = builtin.receiverType->elem;
        int idxSlot = -1, valSlot = -1;
        if (!evalSlot(call.args[0], makeIntType(32, true), idxSlot)) return false;
        if (!evalSlot(call.args[1], elemT, valSlot)) return false;
        const bool owningElem = typeIsOwning(elemT) && !isStringTypeOf(elemT);
        if (owningElem) {
            // MKOD 1.0.6 stage 3: same rule as `push` - the inserted element owns
            // the value, so a tracked handle and a `Weak<T>` copy are kept.
            loadRaxLocal(valSlot); cloneValue(elemT);
            const bool weakCopy = elemT != nullptr && elemT->kind == TypeKind::Weak;
            if (weakCopy || exprAllocates(call.args[1])) emitKeepRax();
            storeRaxLocal(valSlot);
        }
        const std::string site = siteKey(call.loc);
        runtimeCall("mk_nat_arr_insert_at", 5, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            loadArg(idxSlot, 2);
            loadArg(valSlot, 3);
            emitSiteArg(site, 4);
        });
        return true;
    }
    if (op == "arrayRemoveAt") {
        int idxSlot = -1;
        if (!evalSlot(call.args[0], makeIntType(32, true), idxSlot)) return false;
        const std::string site = siteKey(call.loc);
        runtimeCall("mk_nat_arr_remove_at_at", 4, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            loadArg(idxSlot, 2);
            emitSiteArg(site, 3);
        });
        return true;
    }
    if (op == "arrayContains" || op == "arrayIndexOf") {
        TypePtr elemT = builtin.receiverType->elem;
        int valSlot = -1;
        if (!evalSlot(call.args[0], elemT, valSlot)) return false;
        runtimeCall(op == "arrayContains" ? "mk_nat_arr_contains" : "mk_nat_arr_index_of", 3, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            loadArg(valSlot, 2);
        });
        return true;
    }

    if (op == "arrayReverse" || op == "arraySort") {
        runtimeCall(op == "arrayReverse" ? "mk_nat_arr_reverse" : "mk_nat_arr_sort", 2, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
        });
        return true;
    }
    if (op == "arraySlice") {
        int fromSlot = -1, toSlot = -1;
        if (!evalSlot(call.args[0], makeIntType(32, true), fromSlot)) return false;
        if (!evalSlot(call.args[1], makeIntType(32, true), toSlot)) return false;
        runtimeCall("mk_nat_arr_slice", 4, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            loadArg(fromSlot, 2);
            loadArg(toSlot, 3);
        });
        return true;
    }
    if (op == "arrayCopy") {
        runtimeCall("mk_nat_arr_clone", 2, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
        });
        return true;
    }
    if (op == "arrayResize") {
        TypePtr elemT = builtin.receiverType->elem;
        int countSlot = -1, valSlot = -1;
        if (!evalSlot(call.args[0], makeIntType(32, true), countSlot)) return false;
        if (!evalSlot(call.args[1], elemT, valSlot)) return false;
        const bool owningElem = typeIsOwning(elemT) && !isStringTypeOf(elemT);
        if (owningElem) {
            // MKOD 1.0.6 stage 3: the first new element takes the value, so the
            // same rule as `push` applies - a tracked handle and a `Weak<T>` copy
            // are kept by the array.
            loadRaxLocal(valSlot); cloneValue(elemT);
            const bool weakCopy = elemT != nullptr && elemT->kind == TypeKind::Weak;
            if (weakCopy || exprAllocates(call.args[1])) emitKeepRax();
            storeRaxLocal(valSlot);
        }
        const std::string site = siteKey(call.loc);
        runtimeCall("mk_nat_arr_resize_at", 5, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            loadArg(countSlot, 2);
            loadArg(valSlot, 3);
            emitSiteArg(site, 4);
        });
        return true;
    }
    if (op == "arrayJoin") {
        int sepSlot = -1;
        if (!evalSlot(call.args[0], makeStringType(), sepSlot)) return false;
        runtimeCall("mk_nat_arr_join", 2, [&]() {
            loadArg(recvSlot, 0);
            loadArg(sepSlot, 1);
        });
        return true;
    }

    // ---- string methods ---------------------------------------------------
    auto strCall1 = [&](const char* name) {
        runtimeCall(name, 1, [&]() { loadArg(recvSlot, 0); });
    };
    if (op == "strLen") { strCall1("mk_nat_str_len"); return true; }
    if (op == "strTrim") { strCall1("mk_nat_str_trim"); return true; }
    if (op == "strUpper") { strCall1("mk_nat_str_upper"); return true; }
    if (op == "strLower") { strCall1("mk_nat_str_lower"); return true; }
    if (op == "strLines") { strCall1("mk_nat_str_lines"); return true; }
    auto evalStr = [&](size_t index, int& slot) -> bool {
        return evalSlot(call.args[index], makeStringType(), slot);
    };
    auto evalInt = [&](size_t index, int& slot) -> bool {
        return evalSlot(call.args[index], makeIntType(32, true), slot);
    };
    if (op == "strSub") {
        int fromSlot = -1, countSlot = -1;
        if (!evalInt(0, fromSlot) || !evalInt(1, countSlot)) return false;
        runtimeCall("mk_nat_str_sub", 3, [&]() {
            loadArg(recvSlot, 0); loadArg(fromSlot, 1); loadArg(countSlot, 2);
        });
        return true;
    }
    if (op == "strFind" || op == "strContains" || op == "strStartsWith" || op == "strEndsWith") {
        int needleSlot = -1;
        if (!evalStr(0, needleSlot)) return false;
        const char* name = op == "strFind" ? "mk_nat_str_find" :
                           op == "strContains" ? "mk_nat_str_contains" :
                           op == "strStartsWith" ? "mk_nat_str_starts" : "mk_nat_str_ends";
        runtimeCall(name, 2, [&]() { loadArg(recvSlot, 0); loadArg(needleSlot, 1); });
        return true;
    }
    if (op == "strFindFrom") {
        int needleSlot = -1, fromSlot = -1;
        if (!evalStr(0, needleSlot) || !evalInt(1, fromSlot)) return false;
        runtimeCall("mk_nat_str_find_from", 3, [&]() {
            loadArg(recvSlot, 0); loadArg(needleSlot, 1); loadArg(fromSlot, 2);
        });
        return true;
    }
    if (op == "strReplace") {
        int fromSlot = -1, toSlot = -1;
        if (!evalStr(0, fromSlot) || !evalStr(1, toSlot)) return false;
        runtimeCall("mk_nat_str_replace", 3, [&]() {
            loadArg(recvSlot, 0); loadArg(fromSlot, 1); loadArg(toSlot, 2);
        });
        return true;
    }
    if (op == "strRepeat" || op == "strCharAt") {
        int countSlot = -1;
        if (!evalInt(0, countSlot)) return false;
        if (op == "strCharAt") {
            const std::string site = siteKey(call.loc);
            runtimeCall("mk_nat_str_char_at_at", 3, [&]() {
                loadArg(recvSlot, 0); loadArg(countSlot, 1);
                emitSiteArg(site, 2);
            });
            canonicalize(makeCharType());
            return true;
        }
        runtimeCall("mk_nat_str_repeat", 2, [&]() {
            loadArg(recvSlot, 0); loadArg(countSlot, 1);
        });
        return true;
    }
    if (op == "strSplit") {
        int sepSlot = -1;
        if (!evalStr(0, sepSlot)) return false;
        runtimeCall("mk_nat_str_split", 2, [&]() { loadArg(recvSlot, 0); loadArg(sepSlot, 1); });
        return true;
    }

    if (op == "strIsInt" || op == "strIsFloat") {
        runtimeCall(op == "strIsInt" ? "mk_nat_str_is_int" : "mk_nat_str_is_float", 1, [&]() {
            loadArg(recvSlot, 0);
        });
        return true;
    }
    if (op == "strToI32") {
        runtimeCall("mk_nat_str_to_i32", 1, [&]() { loadArg(recvSlot, 0); });
        canonicalize(makeIntType(32, true));
        return true;
    }
    if (op == "strToI64") {
        runtimeCall("mk_nat_str_to_i64", 1, [&]() { loadArg(recvSlot, 0); });
        return true;
    }
    if (op == "strToF32") {
        runtimeCall("mk_nat_str_to_f32_bits", 1, [&]() { loadArg(recvSlot, 0); });
        return true;
    }
    if (op == "strToF64") {
        runtimeCall("mk_nat_str_to_f64_bits", 1, [&]() { loadArg(recvSlot, 0); });
        return true;
    }
    (void)recvStr;
    return fail("native backend: unsupported built-in method '" + op + "'");
}

// MKOD 1.0.4 - inline a tiny function: a body that is exactly one
// `return <expr>`, parameters that are scalars (or `str` parameters the body
// only reads), no float/array/struct return. The parameters become locals of
// the caller's frame and the return expression is compiled in place, so the
// call, the frame and the argument registers disappear. A function that is
// being compiled right now (directly or through another inline) is never
// inlined, which rules out recursive expansion; the depth is capped as well.
bool NativeCompiler::canInlineTiny(const FuncInfo* fn) {
    if (fn == nullptr || fn->decl == nullptr || fn->decl->body == nullptr) return false;
    if (fn->isExtern || fn->variadic || fn->isMethod || fn->hasSelfParam()) return false;
    // MKOD 1.0.5 stage 5: a lambda body may read its environment, which an
    // inlined expansion does not have.
    if (fn->isLambda) return false;
    if (fn->decl->isExtern || fn->decl->variadic || fn->decl->isMethod) return false;
    if (inlineDepth_ >= 2) return false;
    if (currentFunction_ == fn) return false;
    for (const FuncInfo* active : inlineStack_) {
        if (active == fn) return false;
    }
    if (fn->decl->body->stmts.size() != 1) return false;
    const StmtPtr& only = fn->decl->body->stmts[0];
    if (!only || only->kind != StmtKind::Return) return false;
    auto ret = std::static_pointer_cast<ReturnStmt>(only);
    if (!ret->value || !fn->ret) return false;
    if (isFloatTypeOf(fn->ret) || isArrayTypeOf(fn->ret) || isStructTypeOf(fn->ret)) return false;
    for (const ParamInfo& p : fn->params) {
        if (isArrayTypeOf(p.type) || isStructTypeOf(p.type)) return false;
        if (isStringTypeOf(p.type) && !paramIsReadOnly(*fn, p.name, &sema_)) return false;
    }
    return true;
}

bool NativeCompiler::inlineTiny(const FuncInfo* fn, const std::vector<int>& slots) {
    const size_t mark = locals_.size();
    const size_t savedLoops = loopStack_.size();
    const int savedReturn = returnLabel_;
    const FuncInfo* savedFunction = currentFunction_;
    for (size_t i = 0; i < fn->params.size() && i < slots.size(); ++i) {
        const ParamInfo& p = fn->params[i];
        const int offset = allocLocal(p.name, p.type);
        if (offset < 0) return false;
        loadRaxLocal(slots[i]);
        storeRaxLocal(offset);
    }
    const int endLabel = newLabel();
    returnLabel_ = endLabel;
    currentFunction_ = fn;
    inlineStack_.push_back(fn);
    ++inlineDepth_;
    const bool ok = compileBlock(fn->decl->body);
    --inlineDepth_;
    inlineStack_.pop_back();
    currentFunction_ = savedFunction;
    returnLabel_ = savedReturn;
    if (!ok) return false;
    bindLabel(endLabel);
    loopStack_.resize(savedLoops);
    locals_.resize(mark);
    return true;
}

bool NativeCompiler::compileMove(const std::shared_ptr<CallExpr>& call) {
    if (!call || call->args.size() != 1 || !call->args[0])
        return fail("native backend: move expects one argument");
    bool ok = false;
    LValue lv = compileLValue(call->args[0], ok);
    if (!ok || lv.mode != LMode::Slot64)
        return fail("native backend: move expects a binding or a field");
    const int addrSlot = allocTemp();
    storeRaxLocal(addrSlot);
    loadRaxLocal(addrSlot);
    loadFromAddress(lv.mode, lv.type);
    const int valueSlot = allocTemp();
    storeRaxLocal(valueSlot);
    // The source binding is empty now: its block-exit release is a no-op.
    xorEaxEax();
    storeToAddress(lv.mode, lv.type, addrSlot);
    loadRaxLocal(valueSlot);
    // The value is a fresh result: a binding that takes it over does not copy.
    origin_ = StrOrigin::Fresh;
    return true;
}

bool NativeCompiler::compileCall(const CallExpr& call) {
    // MKOD 1.0.5 stage 3(b): `Shape.Circle(2.0)`.
    auto enumCtor = sema_.enumCtors.find(&call);
    if (enumCtor != sema_.enumCtors.end()) {
        return compileEnumCtor(enumCtor->second, call.args);
    }
    // MKOD 1.0.5 stage 4: `Some(x)` / `Ok(x)` / `Err(e)`.
    auto ctor = sema_.builtinCtors.find(&call);
    if (ctor != sema_.builtinCtors.end()) {
        return compileCtorValue(&call, ctor->second, call.args.empty() ? nullptr : call.args[0]);
    }
    auto builtin = sema_.builtinCalls.find(&call);
    if (builtin != sema_.builtinCalls.end()) return compileBuiltinCall(call, builtin->second);
    auto found = sema_.calls.find(&call);
    if (found == sema_.calls.end()) return fail("native backend: call without a resolved target");
    const CallTarget& target = found->second;
    auto evalToSlots = [&](const std::vector<ExprPtr>& args, const std::vector<TypePtr>& types,
                           std::vector<int>& slots) -> bool {
        slots.clear();
        for (size_t i = 0; i < args.size(); ++i) {
            TypePtr want = i < types.size() ? types[i] : nullptr;
            // MKOD 1.0.6: a `ref T` parameter receives the address of the
            // caller's variable instead of its value.
            if (want && want->kind == TypeKind::Reference) {
                bool lvOk = false;
                LValue lv = compileLValue(args[i], lvOk);
                if (!lvOk || lv.mode != LMode::Slot64) {
                    return fail("native backend: a 'ref' argument must be a variable or a field");
                }
                const int slot = allocTemp();
                storeRaxLocal(slot);
                slots.push_back(slot);
                continue;
            }
            if (want) {
                if (!compileExprCoerced(args[i], want)) return false;
            } else {
                if (!compileExpr(args[i])) return false;
            }
            const int slot = allocTemp();
            storeRaxLocal(slot);
            slots.push_back(slot);
        }
        return true;
    };
    auto fillFromSlots = [&](const std::vector<int>& slots) {
        for (size_t i = 0; i < slots.size(); ++i) {
            loadRaxLocal(slots[i]); putArg(static_cast<int>(i));
        }
    };

    if (target.kind == CallTarget::Kind::Range) {
        const int blockSlot = allocTemp();
        runtimeCall("mk_nat_block_alloc", 2, [&]() {
            movRegImm64(RAX, 16); putArg(0);
            emitDescArgIndex(descForRange(), 1);
        });
        storeRaxLocal(blockSlot);
        for (size_t i = 0; i < call.args.size() && i < 2; ++i) {
            if (!compileExpr(call.args[i])) return false;
            coerce(sema_.typeOf(call.args[i].get()), sema_.typeOf(call.args[i].get()));
            const int valSlot = allocTemp();
            storeRaxLocal(valSlot);
            loadRegMem64(RCX, RBP, -blockSlot);
            loadRaxLocal(valSlot);
            storeRegMem64(RCX, static_cast<int32_t>(i) * 8, RAX);
        }
        loadRaxLocal(blockSlot);
        return true;
    }
    if (target.kind == CallTarget::Kind::Array) {
        TypePtr arrayType = sema_.typeOf(&call);
        TypePtr elemT = arrayType ? arrayType->elem : nullptr;
        const int kind = elementKind(elemT);
        const int vecSlot = allocTemp();
        emitNewArray(arrayType);
        storeRaxLocal(vecSlot);
        for (const ExprPtr& arg : call.args) {
            if (!compileExprCoerced(arg, elemT)) return false;
            // MKOD 1.0.6: an element of a struct, array, closure, Option,
            // Result, payload-enum, interface or range kind is a block pointer:
            // the array owns a copy (a `str` element is stored by value already).
            const bool owningElem = typeIsOwning(elemT) && !isStringTypeOf(elemT);
            if (owningElem) cloneValue(elemT);
            // MKOD 1.0.6 stage 1b: the element owns the value.
            // MKOD 1.0.6 stage 3: a `Weak<T>` copy is a new handle on the temp
            // list even when the source is a plain binding, so it is kept too.
            const bool weakCopy = elemT != nullptr && elemT->kind == TypeKind::Weak;
            if (owningElem && (weakCopy || exprAllocates(arg))) emitKeepRax();
            const int valSlot = allocTemp();
            storeRaxLocal(valSlot);
            runtimeCall("mk_nat_arr_push", 3, [&]() {
                loadRaxLocal(vecSlot); putArg(0);
                movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
                loadRaxLocal(valSlot); putArg(2);
            });
        }
        loadRaxLocal(vecSlot);
        return true;
    }
    if (target.kind == CallTarget::Kind::New) {
        const StructInfo* info = target.structType;
        if (info == nullptr) return fail("native backend: 'new' without a struct type");
        // MKOD 1.0.6 stage 1b: the block of a `new` object belongs to the
        // program until `delete` releases it (and the fields its descriptor
        // names), so it is never a temporary of the statement that created it.
        if (!call.args.empty() && call.args[0] && call.args[0]->kind == ExprKind::StructInit) {
            if (!compileExpr(call.args[0])) return false;
            emitKeepRax();
            return true;
        }
        const int size = static_cast<int>(info->fields.size() * 8);
        std::vector<int64_t> descWords;
        descWords.push_back(static_cast<int64_t>(info->fields.size()));
        for (const FieldInfo& field : info->fields) descWords.push_back(typeIsOwning(field.type) ? 2 : 0);
        const int desc = internDesc(descWords);
        runtimeCall("mk_nat_block_alloc_owned", 2, [&]() {
            movRegImm64(RAX, static_cast<uint64_t>(size)); putArg(0);
            emitDescArgIndex(desc, 1);
        });
        return true;
    }
    if (target.kind == CallTarget::Kind::InterfaceMethod) {
        // MKOD 1.0.5 stage 2: dynamic dispatch on the implementation tag.
        // The box is {data, tag}; the chain compares the tag with every impl
        // of the interface and calls that struct's method with the data
        // pointer as `self`.
        const InterfaceInfo* iface = target.iface;
        if (iface == nullptr || !call.callee || call.callee->kind != ExprKind::Member)
            return fail("native backend: unresolved interface method call");
        if (target.slot < 0 || static_cast<size_t>(target.slot) >= iface->methods.size())
            return fail("native backend: interface method slot out of range");
        auto callee = std::static_pointer_cast<MemberExpr>(call.callee);
        const InterfaceMethodInfo& method = iface->methods[static_cast<size_t>(target.slot)];
        const int boxSlot = allocTemp();
        if (!compileExpr(callee->base)) return false;
        storeRaxLocal(boxSlot);
        std::vector<TypePtr> params;
        params.push_back(makeIntType(64, false));   // self = data pointer
        for (const TypePtr& pt : method.params) params.push_back(pt);
        std::vector<int> argSlots;
        if (!evalToSlots(call.args, method.params, argSlots)) return false;
        const std::vector<const ImplInfo*> impls = sema_.implsOf(iface);
        const int done = newLabel();
        std::vector<int> nextLabels;
        for (size_t i = 0; i < impls.size(); ++i) nextLabels.push_back(newLabel());
        win64Call(params, method.ret, [&]() {
            for (size_t i = 0; i < impls.size(); ++i) {
                cmpRegImm(R10, impls[i]->tag);
                jumpCc(0x5, nextLabels[i]);   // jne
                const FuncInfo* implFn = impls[i]->method(method.name);
                if (implFn != nullptr) emitCallFunction(implFn);
                jumpTo(done);
                bindLabel(nextLabels[i]);
            }
            bindLabel(done);
        }, [&]() {
            loadRaxLocal(boxSlot);
            loadRegMem64(R10, RAX, 8);        // r10 = implementation tag
            loadRegMem64(RAX, RAX, 0);        // rax = data pointer
            putArg(0);
            for (size_t i = 0; i < argSlots.size(); ++i) {
                loadRaxLocal(argSlots[i]);
                putArg(static_cast<int>(i) + 1);
            }
        });
        return true;
    }
    if (target.kind == CallTarget::Kind::Method) {
        const FuncInfo* fn = target.func;
        if (fn == nullptr) return fail("native backend: unresolved method");
        std::vector<TypePtr> params;
        for (const ParamInfo& p : fn->params) params.push_back(p.type);
        if (!fn->hasSelfParam()) {
            std::vector<int> slots;
            if (!evalToSlots(call.args, params, slots)) return false;
            win64Call(params, fn->ret, [&]() { emitCallFunction(fn); }, [&]() { fillFromSlots(slots); });
            return true;
        }
        if (!call.callee || call.callee->kind != ExprKind::Member)
            return fail("native backend: instance method call without a receiver");
        auto callee = std::static_pointer_cast<MemberExpr>(call.callee);
        const int recvSlot = allocTemp();
        if (!compileExpr(callee->base)) return false;
        storeRaxLocal(recvSlot);
        std::vector<TypePtr> argTypes;
        for (size_t i = 1; i < params.size(); ++i) argTypes.push_back(params[i]);
        std::vector<int> argSlots;
        if (!evalToSlots(call.args, argTypes, argSlots)) return false;
        win64Call(params, fn->ret, [&]() { emitCallFunction(fn); }, [&]() {
            loadRaxLocal(recvSlot); putArg(0);
            for (size_t i = 0; i < argSlots.size(); ++i) {
                loadRaxLocal(argSlots[i]); putArg(static_cast<int>(i) + 1);
            }
        });
        return true;
    }

    const FuncInfo* fn = target.func;
    if (target.kind == CallTarget::Kind::Indirect) {
        auto typeIt = sema_.indirectCalls.find(&call);
        TypePtr fnType = typeIt == sema_.indirectCalls.end() ? nullptr : typeIt->second;
        if (!fnType) return fail("native backend: unresolved indirect call");
        std::vector<TypePtr> params = fnType->fnParams;
        const int fnSlot = allocTemp();
        if (!compileExpr(call.callee)) return false;
        storeRaxLocal(fnSlot);
        // MKOD 1.0.5 stage 5: calling a null closure panics instead of jumping
        // to address 0 (the MSVC backend does the same in mkod::Fn::operator()).
        // A closure is a {code, env} block, so both the block and its code
        // pointer have to be checked: an uninitialised `fn` variable is a
        // zeroed block.
        {
            const int ok = newLabel();
            const int panicLabel = newLabel();
            loadRaxLocal(fnSlot);
            testRaxRax();
            jumpIfZero(panicLabel);
            loadRegMem64(RAX, RAX, 0);
            testRaxRax();
            jumpIfNotZero(ok);
            bindLabel(panicLabel);
            const std::string site = siteKey(call.loc);
            runtimeCall("mk_rt_panic_null_fn", 1, [&]() { emitSiteArg(site, 0); });
            bindLabel(ok);
        }
        std::vector<int> slots;
        if (!evalToSlots(call.args, params, slots)) return false;
        win64Call(params, fnType->fnRet, [&]() {
            // MKOD 1.0.5 stage 5: the value is a {code, env} fat pointer; the
            // environment travels in R10 (a volatile scratch register), so the
            // ordinary argument registers are untouched.
            loadRaxLocal(fnSlot);
            loadRegMem64(R11, RAX, 0);
            loadRegMem64(R10, RAX, 8);
            callReg(R11);
        }, [&]() { fillFromSlots(slots); });
        return true;
    }
    if (fn == nullptr) return fail("native backend: unresolved call target");
    std::vector<TypePtr> params;
    for (size_t i = 0; i < call.args.size(); ++i) {
        if (i < fn->params.size()) params.push_back(fn->params[i].type);
        else params.push_back(sema_.typeOf(call.args[i].get()));
    }
    std::vector<int> slots;
    if (!evalToSlots(call.args, params, slots)) return false;
    // MKOD 1.0.4: a tiny one-expression function is expanded in place.
    if (target.kind == CallTarget::Kind::Function && !fn->isExtern && canInlineTiny(fn)) {
        return inlineTiny(fn, slots);
    }
    if (target.kind == CallTarget::Kind::Extern || fn->isExtern) {
        // MKOD 1.0.5 stage 5: an extern "C" parameter of function type takes a
        // bare code address, so a closure value is unwrapped before the call.
        for (size_t i = 0; i < params.size() && i < slots.size(); ++i) {
            if (!isFunctionType(params[i])) continue;
            if (!emitRawFnFromSlot(slots[i], call.loc)) return false;
        }
        std::string dllName = "mkod_rt.dll";
        std::string symbol = fn->decl && !fn->decl->externName.empty() ? fn->decl->externName : fn->name;
        if (fn->decl) {
            const std::string& abi = fn->decl->externAbi;
            if (!abi.empty() && abi != "C" && abi != "C++" && abi != "c" && abi != "c++") {
                dllName = abi;
                if (lowerText(dllName).size() < 4 ||
                    lowerText(dllName).substr(lowerText(dllName).size() - 4) != ".dll")
                    dllName += ".dll";
            } else if (symbol.rfind("mk_", 0) != 0) {
                std::string library;
                if (fn->module) {
                    for (const auto& block : fn->module->externs) {
                        for (const FuncDeclPtr& fd : block->funcs) {
                            if (fd.get() == fn->decl) {
                                if (!block->libraries.empty()) library = block->libraries.front();
                                break;
                            }
                        }
                        if (!library.empty()) break;
                    }
                }
                dllName = library.empty() ? "msvcrt.dll" : (library + ".dll");
            }
        }
        const int slot = internImport(dllName, symbol);
        win64Call(params, fn->ret, [&]() { emitCallImport(slot); }, [&]() { fillFromSlots(slots); });
        return true;
    }
    win64Call(params, fn->ret, [&]() { emitCallFunction(fn); }, [&]() { fillFromSlots(slots); });
    return true;
}

// MKOD 1.0.5 stage 4: runs the deferred statements of the blocks from `depth`
// (0 = outermost) to the innermost one, each block in reverse order.
bool NativeCompiler::emitDefersFrom(size_t depth) {
    for (size_t i = deferStack_.size(); i > depth; --i) {
        // Copy the list: compiling a deferred statement must not invalidate the
        // vector we are iterating.
        const std::vector<StmtPtr> list = deferStack_[i - 1];
        for (size_t j = list.size(); j > 0; --j) {
            if (!compileStatementInScope(list[j - 1])) return false;
        }
    }
    return true;
}

// MKOD 1.0.6: a statement that can allocate runs between a temp mark and a temp
// release, so the objects it created but did not hand to a binding are freed
// before the next statement starts. A statement without a call, a concatenation
// or a literal allocates nothing and pays no runtime call at all.
bool NativeCompiler::compileStatementInScope(const StmtPtr& stmt) {
    if (!stmt) return true;
    if (currentFunction_ == nullptr || inlineDepth_ > 0) return compileStmt(stmt);
    if (!stmtAllocates(stmt)) return compileStmt(stmt);
    const int markSlot = allocTemp();
    const int savedMark = stmtTempMarkSlot_;
    emitTempMarkToSlot(markSlot);
    stmtTempMarkSlot_ = markSlot;
    if (!compileStmt(stmt)) return false;
    stmtTempMarkSlot_ = savedMark;
    emitTempReleaseToSlot(markSlot);
    return true;
}

bool NativeCompiler::compileBlock(const BlockPtr& block) {
    if (!block) return true;
    const size_t mark = locals_.size();
    // MKOD 1.0.5 stage 4: every block owns the `defer` statements written in it.
    deferStack_.emplace_back();
    scopes_.push_back(BlockScope{mark});
    for (const StmtPtr& stmt : block->stmts) {
        if (!compileStatementInScope(stmt)) return false;
    }
    // The deferred statements run when the block is left, in reverse order.
    const size_t depth = deferStack_.size() - 1;
    if (!emitDefersFrom(depth)) return false;
    deferStack_.pop_back();
    scopes_.pop_back();
    // MKOD 1.0.6: release the bindings of this block. Every early exit
    // (`return`, `break`, `continue`, `?`) emits the same release before it
    // leaves, so the objects of a block end with the block on every path.
    emitReleaseLocalsFrom(mark);
    locals_.resize(mark);
    return true;
}

bool NativeCompiler::compileStmt(const StmtPtr& stmt) {
    if (!stmt) return true;
    switch (stmt->kind) {
        case StmtKind::Let: {
            auto let = std::static_pointer_cast<LetStmt>(stmt);
            TypePtr type;
            auto found = sema_.letTypes.find(let.get());
            if (found != sema_.letTypes.end()) type = found->second;
            if (!type && let->init) type = sema_.typeOf(let->init.get());
            // MKOD 1.0.6 stage 1b: a binding that only ever reads a string
            // literal keeps the pinned literal itself - no copy is made and
            // there is nothing to release.
            bool pinnedBinding = false;
            if (let->init) {
                if (!compileExprCoerced(let->init, type)) return false;
                pinnedBinding = isStringTypeOf(type) && origin_ == StrOrigin::Immutable &&
                                let->init->kind == ExprKind::String &&
                                currentFunction_ != nullptr && inlineDepth_ == 0 &&
                                letIsReadOnly(*currentFunction_, let->name, &sema_);
                if (!pinnedBinding) cloneValue(type);
            } else {
                defaultInit(type);
            }
            // MKOD 1.0.6: the binding owns the object now, so a value the
            // statement tracked is taken off its temp list (a copy the compiler
            // made is owned from the start) and released when the block ends.
            // A `Weak<T>` copy is the exception: `mk_nat_weak_clone` allocates a
            // new handle on the temp list even when the source is a plain binding.
            const bool owning = typeIsOwning(type);
            const bool weakCopy = type != nullptr && type->kind == TypeKind::Weak;
            if (owning && !pinnedBinding && (weakCopy || !let->init || exprAllocates(let->init)))
                emitKeepRax();
            const int offset = allocLocal(let->name, type);
            if (offset < 0) return false;
            storeRaxLocal(offset);
            if (owning && !pinnedBinding && currentFunction_ != nullptr && inlineDepth_ == 0)
                locals_.back().release = localCanRelease(*currentFunction_, let->name, type);
            return true;
        }
        case StmtKind::ExprStmt:
            return compileExpr(std::static_pointer_cast<ExprStmt>(stmt)->expr);
        case StmtKind::Assign:
            return compileAssign(std::static_pointer_cast<AssignStmt>(stmt));
        case StmtKind::If: return compileIf(*std::static_pointer_cast<IfStmt>(stmt));
        case StmtKind::While: return compileWhile(*std::static_pointer_cast<WhileStmt>(stmt));
        case StmtKind::For: return compileFor(*std::static_pointer_cast<ForStmt>(stmt));
        case StmtKind::ForIn: return compileForIn(*std::static_pointer_cast<ForInStmt>(stmt));
        case StmtKind::Match: return compileMatch(std::static_pointer_cast<MatchStmt>(stmt));
        case StmtKind::Return: {
            auto ret = std::static_pointer_cast<ReturnStmt>(stmt);
            TypePtr retT = currentFunction_ ? currentFunction_->ret : nullptr;
            const bool hasDefers = !deferStack_.empty();
            // MKOD 1.0.6: `return s` moves the object of `s` to the caller, so
            // the binding is not released on this path; every other live
            // binding and all temporaries are released before the jump.
            int movedIndex = -1;
            if (ret->value && ret->value->kind == ExprKind::Ident) {
                const std::string& name = std::static_pointer_cast<IdentExpr>(ret->value)->name;
                for (size_t i = locals_.size(); i > 0; --i) {
                    if (locals_[i - 1].name == name && locals_[i - 1].release) {
                        movedIndex = static_cast<int>(i - 1);
                        break;
                    }
                }
            }
            // A returned parameter is handed to the caller as well, so the
            // function exit (which shares one label for every path) must stop
            // treating it as a binding of its own.
            if (movedIndex >= 0 && static_cast<size_t>(movedIndex) < paramLocalCount_)
                locals_[movedIndex].release = false;
            bool anyRelease = false;
            for (size_t i = locals_.size(); i > 0; --i) {
                if (locals_[i - 1].release) {
                    anyRelease = true;
                    break;
                }
            }
            const bool release = currentFunction_ != nullptr && inlineDepth_ == 0 &&
                                 (hasDefers || funcTempMarkSlot_ >= 0 || anyRelease);
            int returnSlot = -1;
            if (ret->value) {
                if (!compileExprCoerced(ret->value, retT)) return false;
                // MKOD 1.0.7: `return xs[i]` / `return s.field` reads an element
                // or a field of a binding that is released below, so the value is
                // copied first; the caller owns the copy (`returnsBorrowed`
                // reports the function as handing out a fresh object).
                bool copiedView = false;
                if (typeIsOwning(retT) && currentFunction_ != nullptr &&
                    returnViewOfLocal(*currentFunction_, ret->value)) {
                    if (!cloneValue(retT)) return false;
                    copiedView = true;
                }
                if (typeIsOwning(retT) && !copiedView && exprAllocates(ret->value)) {
                    // MKOD 1.0.6: the returned object leaves the function, so the
                    // temp release of this statement must not free it. A private
                    // binding is moved (`movedIndex`), a value created here is
                    // handed over as it is, and a borrowed object (a shared
                    // parameter, a global, a field or an array element) keeps its
                    // owner: the caller sees `returnsBorrowed` and does not take
                    // ownership of the result. A value that allocates nothing (a
                    // pinned literal, a moved binding, a copy the compiler made)
                    // is not on the temp list, so it costs no keep call.
                    emitKeepRax();
                }
                if (hasDefers || release) {
                    // The deferred statements and the release calls clobber RAX.
                    returnSlot = allocTemp();
                    storeRaxLocal(returnSlot);
                }
            } else {
                xorEaxEax();
            }
            if (hasDefers) {
                if (!emitDefersFrom(0)) return false;
            }
            if (release) {
                emitReleaseLocalsFrom(0, movedIndex);
                emitReleaseTempsForExit();
            }
            if (returnSlot >= 0) {
                loadRaxLocal(returnSlot);
                if (isFloatTypeOf(retT)) loadXmmGpr(0, RAX, retT->bits != 32);
            } else if (!ret->value) {
                xorEaxEax();
            }
            jumpTo(returnLabel_);
            return true;
        }
        case StmtKind::Break:
            if (loopStack_.empty()) return fail("native backend: break outside loop");
            if (!loopDeferDepth_.empty() && !emitDefersFrom(loopDeferDepth_.back()))
                return false;
            // MKOD 1.0.6: release the bindings of the loop body and the loop
            // variable, plus the temporaries of the loop statement.
            if (!loopVarLocalMark_.empty()) emitReleaseLocalsFrom(loopVarLocalMark_.back());
            if (!loopTempMarkSlot_.empty() && loopTempMarkSlot_.back() >= 0)
                emitTempReleaseToSlot(loopTempMarkSlot_.back());
            jumpTo(loopStack_.back().first);
            return true;
        case StmtKind::Continue:
            if (loopStack_.empty()) return fail("native backend: continue outside loop");
            if (!loopDeferDepth_.empty() && !emitDefersFrom(loopDeferDepth_.back()))
                return false;
            // The loop variable stays alive for the next iteration: it is
            // released by the loop epilogue, after the continue label.
            if (!loopBodyLocalMark_.empty()) emitReleaseLocalsFrom(loopBodyLocalMark_.back());
            jumpTo(loopStack_.back().second);
            return true;
        case StmtKind::Defer: {
            auto d = std::static_pointer_cast<DeferStmt>(stmt);
            if (d->stmt && !deferStack_.empty()) deferStack_.back().push_back(d->stmt);
            return true;
        }
        case StmtKind::Block:
            return fail("native backend: unexpected block statement");
        default:
            return fail("native backend: unsupported statement");
    }
}

bool NativeCompiler::compileIf(const IfStmt& stmt) {
    const int endLabel = newLabel();
    int nextLabel = newLabel();
    if (!compileCondition(stmt.cond, nextLabel)) return false;
    if (!compileBlock(stmt.thenBlock)) return false;
    jumpTo(endLabel);
    bindLabel(nextLabel);
    for (const auto& branch : stmt.elifs) {
        nextLabel = newLabel();
        if (!compileCondition(branch.first, nextLabel)) return false;
        if (!compileBlock(branch.second)) return false;
        jumpTo(endLabel);
        bindLabel(nextLabel);
    }
    if (stmt.elseBlock) {
        if (!compileBlock(stmt.elseBlock)) return false;
    }
    bindLabel(endLabel);
    return true;
}

bool NativeCompiler::compileWhile(const WhileStmt& stmt) {
    const int startLabel = newLabel();
    const int endLabel = newLabel();
    const size_t loopVarMark = locals_.size();
    bindLabel(startLabel);
    if (!compileCondition(stmt.cond, endLabel)) return false;
    loopDeferDepth_.push_back(deferStack_.size());
    loopStack_.push_back({endLabel, startLabel});
    loopTempMarkSlot_.push_back(stmtTempMarkSlot_);
    loopVarLocalMark_.push_back(loopVarMark);
    loopBodyLocalMark_.push_back(locals_.size());
    const bool ok = compileBlock(stmt.body);
    loopStack_.pop_back();
    loopDeferDepth_.pop_back();
    loopTempMarkSlot_.pop_back();
    loopVarLocalMark_.pop_back();
    loopBodyLocalMark_.pop_back();
    if (!ok) return false;
    jumpTo(startLabel);
    bindLabel(endLabel);
    return true;
}

bool NativeCompiler::compileFor(const ForStmt& stmt) {
    const size_t mark = locals_.size();
    if (stmt.init && !compileStatementInScope(stmt.init)) return false;
    const int startLabel = newLabel();
    const int endLabel = newLabel();
    const int continueLabel = newLabel();
    bindLabel(startLabel);
    if (stmt.cond) {
        if (!compileCondition(stmt.cond, endLabel)) return false;
    }
    loopDeferDepth_.push_back(deferStack_.size());
    loopStack_.push_back({endLabel, continueLabel});
    loopTempMarkSlot_.push_back(stmtTempMarkSlot_);
    loopVarLocalMark_.push_back(mark);
    loopBodyLocalMark_.push_back(locals_.size());
    const bool ok = compileBlock(stmt.body);
    loopStack_.pop_back();
    loopDeferDepth_.pop_back();
    loopTempMarkSlot_.pop_back();
    loopVarLocalMark_.pop_back();
    loopBodyLocalMark_.pop_back();
    if (!ok) return false;
    bindLabel(continueLabel);
    if (stmt.step && !compileStatementInScope(stmt.step)) return false;
    jumpTo(startLabel);
    bindLabel(endLabel);
    // A `for` statement whose init declared a binding releases it here too.
    emitReleaseLocalsFrom(mark);
    locals_.resize(mark);
    return true;
}

bool NativeCompiler::compileForIn(const ForInStmt& stmt) {
    if (!stmt.iterable) return fail("native backend: missing for-in iterable");
    TypePtr iterableType = sema_.typeOf(stmt.iterable.get());
    TypePtr elemT;
    auto typeFound = sema_.forInTypes.find(&stmt);
    if (typeFound != sema_.forInTypes.end()) elemT = typeFound->second;
    const size_t mark = locals_.size();

    if (iterableType && iterableType->kind == TypeKind::Range) {
        auto rangeCall = std::dynamic_pointer_cast<CallExpr>(stmt.iterable);
        if (!rangeCall || rangeCall->args.size() < 2) return fail("native backend: malformed range");
        if (!elemT) elemT = iterableType->elem;
        const int loSlot = allocTemp();
        const int hiSlot = allocTemp();
        if (!compileExprCoerced(rangeCall->args[0], elemT)) return false;
        storeRaxLocal(loSlot);
        if (!compileExprCoerced(rangeCall->args[1], elemT)) return false;
        storeRaxLocal(hiSlot);
        const int varOffset = allocLocal(stmt.varName, elemT);
        if (varOffset < 0) return false;
        loadRaxLocal(loSlot);
        storeRaxLocal(varOffset);
        const int startLabel = newLabel();
        const int continueLabel = newLabel();
        const int endLabel = newLabel();
        bindLabel(startLabel);
        loadRegMem64(RCX, RBP, -varOffset);
        loadRaxLocal(hiSlot);
        emitCompareRegsCore(Tok::Le, elemT);
        testRaxRax();
        jumpIfZero(endLabel);
        loopDeferDepth_.push_back(deferStack_.size());
        loopStack_.push_back({endLabel, continueLabel});
        loopTempMarkSlot_.push_back(stmtTempMarkSlot_);
        loopVarLocalMark_.push_back(mark);
        loopBodyLocalMark_.push_back(locals_.size());
        const bool ok = compileBlock(stmt.body);
        loopStack_.pop_back();
        loopDeferDepth_.pop_back();
        loopTempMarkSlot_.pop_back();
        loopVarLocalMark_.pop_back();
        loopBodyLocalMark_.pop_back();
        if (!ok) return false;
        bindLabel(continueLabel);
        loadRaxLocal(varOffset);
        addRegImm(RAX, 1);
        canonicalize(elemT);
        storeRaxLocal(varOffset);
        jumpTo(startLabel);
        bindLabel(endLabel);
        locals_.resize(mark);
        return true;
    }

    if (iterableType && isArrayTypeOf(iterableType)) {
        if (!elemT) elemT = iterableType->elem;
        const int kind = elementKind(elemT);
        const int arrSlot = allocTemp();
        if (!compileExpr(stmt.iterable)) return false;
        storeRaxLocal(arrSlot);
        const int lenSlot = allocTemp();
        const int idxSlot = allocTemp();
        runtimeCall("mk_nat_arr_len", 2, [&]() {
            loadRaxLocal(arrSlot); putArg(0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
        });
        canonicalize(makeIntType(32, true));
        storeRaxLocal(lenSlot);
        xorEaxEax();
        storeRaxLocal(idxSlot);
        const int varOffset = allocLocal(stmt.varName, elemT);
        if (varOffset < 0) return false;
        const size_t varIndex = locals_.size() - 1;
        const int startLabel = newLabel();
        const int continueLabel = newLabel();
        const int endLabel = newLabel();
        bindLabel(startLabel);
        loadRegMem64(RCX, RBP, -idxSlot);
        loadRaxLocal(lenSlot);
        emitCompareRegsCore(Tok::Lt, makeIntType(32, true));
        testRaxRax();
        jumpIfZero(endLabel);
        runtimeCall("mk_nat_arr_get", 3, [&]() {
            loadRaxLocal(arrSlot); putArg(0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            loadRaxLocal(idxSlot); putArg(2);
        });
        origin_ = StrOrigin::Unknown;
        cloneValue(elemT);
        // MKOD 1.0.6: the loop variable owns its copy of the element: the copy is
        // owned from the start and released at the end of every iteration.
        const bool owningElem = typeIsOwning(elemT);
        storeRaxLocal(varOffset);
        if (owningElem && currentFunction_ != nullptr && inlineDepth_ == 0)
            locals_[varIndex].release = localCanRelease(*currentFunction_, stmt.varName, elemT);
        loopDeferDepth_.push_back(deferStack_.size());
        loopStack_.push_back({endLabel, continueLabel});
        loopTempMarkSlot_.push_back(stmtTempMarkSlot_);
        loopVarLocalMark_.push_back(mark);
        loopBodyLocalMark_.push_back(locals_.size());
        const bool ok = compileBlock(stmt.body);
        loopStack_.pop_back();
        loopDeferDepth_.pop_back();
        loopTempMarkSlot_.pop_back();
        loopVarLocalMark_.pop_back();
        loopBodyLocalMark_.pop_back();
        if (!ok) return false;
        bindLabel(continueLabel);
        // The iteration ends here: release the loop variable (a `break` above
        // already released it, which the header makes a no-op).
        emitReleaseLocalsFrom(mark);
        loadRaxLocal(idxSlot);
        addRegImm(RAX, 1);
        canonicalize(makeIntType(32, true));
        storeRaxLocal(idxSlot);
        jumpTo(startLabel);
        bindLabel(endLabel);
        locals_.resize(mark);
        return true;
    }

    if (iterableType && isStringTypeOf(iterableType)) {
        elemT = makeCharType();
        const int strSlot = allocTemp();
        if (!compileExpr(stmt.iterable)) return false;
        storeRaxLocal(strSlot);
        const int lenSlot = allocTemp();
        const int idxSlot = allocTemp();
        runtimeCall("mk_nat_str_len", 1, [&]() { loadRaxLocal(strSlot); putArg(0); });
        canonicalize(makeIntType(32, true));
        storeRaxLocal(lenSlot);
        xorEaxEax();
        storeRaxLocal(idxSlot);
        const int varOffset = allocLocal(stmt.varName, elemT);
        if (varOffset < 0) return false;
        const int startLabel = newLabel();
        const int continueLabel = newLabel();
        const int endLabel = newLabel();
        bindLabel(startLabel);
        loadRegMem64(RCX, RBP, -idxSlot);
        loadRaxLocal(lenSlot);
        emitCompareRegsCore(Tok::Lt, makeIntType(32, true));
        testRaxRax();
        jumpIfZero(endLabel);
        runtimeCall("mk_nat_str_char_at", 2, [&]() {
            loadRaxLocal(strSlot); putArg(0);
            loadRaxLocal(idxSlot); putArg(1);
        });
        canonicalize(makeCharType());
        storeRaxLocal(varOffset);
        loopDeferDepth_.push_back(deferStack_.size());
        loopStack_.push_back({endLabel, continueLabel});
        loopTempMarkSlot_.push_back(stmtTempMarkSlot_);
        loopVarLocalMark_.push_back(mark);
        loopBodyLocalMark_.push_back(locals_.size());
        const bool ok = compileBlock(stmt.body);
        loopStack_.pop_back();
        loopDeferDepth_.pop_back();
        loopTempMarkSlot_.pop_back();
        loopVarLocalMark_.pop_back();
        loopBodyLocalMark_.pop_back();
        if (!ok) return false;
        bindLabel(continueLabel);
        loadRaxLocal(idxSlot);
        addRegImm(RAX, 1);
        canonicalize(makeIntType(32, true));
        storeRaxLocal(idxSlot);
        jumpTo(startLabel);
        bindLabel(endLabel);
        locals_.resize(mark);
        return true;
    }
    return fail("native backend: unsupported for-in iterable");
}

// MKOD 1.0.5 stage 3: emits the test for one case pattern. When the pattern
// does not match, control jumps to `nextLabel`; the subject is read from
// `subjectSlot`. Shared by `match` statements and `match` expressions.
bool NativeCompiler::compileCaseCondition(const CasePattern& pattern, int subjectSlot,
                                          const TypePtr& subjectT, int nextLabel) {
    if (pattern.kind == PatternKind::Literal && pattern.literal) {
        if (isStringTypeOf(subjectT) || isStringTypeOf(sema_.typeOf(pattern.literal.get()))) {
            if (!compileExprCoerced(pattern.literal, makeStringType())) return false;
            const int litSlot = allocTemp();
            storeRaxLocal(litSlot);
            runtimeCall("mk_nat_str_cmp", 2, [&]() {
                loadRaxLocal(subjectSlot); putArg(0);
                loadRaxLocal(litSlot); putArg(1);
            });
            cmpRegImm(RAX, 0);
            jumpIfNotZero(nextLabel);
        } else {
            TypePtr litT = sema_.typeOf(pattern.literal.get());
            TypePtr common = arithmeticCommon(subjectT, litT);
            loadRaxLocal(subjectSlot);
            coerce(subjectT, common);
            pushRax();
            if (!compileExpr(pattern.literal)) return false;
            coerce(litT, common);
            emitCompareCore(Tok::EqEq, common);
            testRaxRax();
            jumpIfZero(nextLabel);
        }
    } else if (pattern.kind == PatternKind::Range && pattern.literal && pattern.rangeHigh) {
        TypePtr litT = sema_.typeOf(pattern.literal.get());
        TypePtr highT = sema_.typeOf(pattern.rangeHigh.get());
        TypePtr common = arithmeticCommon(subjectT, litT);
        common = arithmeticCommon(common, highT);
        loadRaxLocal(subjectSlot);
        coerce(subjectT, common);
        pushRax();
        if (!compileExpr(pattern.literal)) return false;
        coerce(litT, common);
        emitCompareCore(Tok::Ge, common);
        testRaxRax();
        jumpIfZero(nextLabel);
        loadRaxLocal(subjectSlot);
        coerce(subjectT, common);
        pushRax();
        if (!compileExpr(pattern.rangeHigh)) return false;
        coerce(highT, common);
        emitCompareCore(Tok::Le, common);
        testRaxRax();
        jumpIfZero(nextLabel);
    } else if (pattern.kind == PatternKind::EnumVariant) {
        const auto* info = subjectT ? static_cast<const EnumInfo*>(subjectT->decl) : nullptr;
        const VariantInfo* variant = info ? info->findVariant(pattern.variant) : nullptr;
        if (variant == nullptr) return fail("native backend: unresolved enum case variant");
        loadRaxLocal(subjectSlot);
        // MKOD 1.0.5 stage 3(b): a payload enum stores its variant in the tag
        // word of the block; a plain enum is the value itself.
        if (info->hasPayload) loadRegMem64(RAX, RAX, 0);
        movRegImm64(RCX, static_cast<uint64_t>(variant->value));
        cmpRegReg(RAX, RCX);
        jumpIfNotZero(nextLabel);
    }
    return true;
}

// MKOD 1.0.5 stage 3: `match` as an expression: the first matching arm is
// evaluated into a result slot and the value of the expression is that slot.
bool NativeCompiler::compileMatchExpr(const std::shared_ptr<MatchExpr>& expr) {
    if (!expr || !expr->value) return fail("native backend: malformed match expression");
    const size_t mark = locals_.size();
    TypePtr subjectT = sema_.typeOf(expr->value.get());
    const int subjectSlot = allocTemp();
    if (!compileExpr(expr->value)) return false;
    storeRaxLocal(subjectSlot);
    const TypePtr resultT = sema_.typeOf(expr.get());
    const int resultSlot = allocTemp();
    const int endLabel = newLabel();
    for (const auto& arm : expr->cases) {
        const int nextLabel = newLabel();
        const size_t caseMark = locals_.size();
        if (!compileCaseCondition(arm.first, subjectSlot, subjectT, nextLabel)) return false;
        if (arm.first.kind == PatternKind::Binding) {
            loadRaxLocal(subjectSlot);
            origin_ = StrOrigin::Unknown;
            cloneValue(subjectT);
            const int bindingOffset = allocLocal(arm.first.bindingName, subjectT);
            if (bindingOffset < 0) return false;
            storeRaxLocal(bindingOffset);
        }
        if (!bindCasePayload(arm.first, subjectSlot, subjectT)) return false;
        if (!compileExprCoerced(arm.second, resultT)) return false;
        storeRaxLocal(resultSlot);
        jumpTo(endLabel);
        bindLabel(nextLabel);
        locals_.resize(caseMark);
    }
    if (expr->defaultExpr) {
        if (!compileExprCoerced(expr->defaultExpr, resultT)) return false;
        storeRaxLocal(resultSlot);
    }
    bindLabel(endLabel);
    loadRaxLocal(resultSlot);
    locals_.resize(mark);
    return true;
}

bool NativeCompiler::compileMatch(const std::shared_ptr<MatchStmt>& stmt) {
    if (!stmt || !stmt->value) return fail("native backend: malformed match");
    const size_t mark = locals_.size();
    TypePtr subjectT = sema_.typeOf(stmt->value.get());
    const int subjectSlot = allocTemp();
    if (!compileExpr(stmt->value)) return false;
    storeRaxLocal(subjectSlot);
    const int endLabel = newLabel();
    for (const CaseClause& clause : stmt->cases) {
        const int nextLabel = newLabel();
        const size_t caseMark = locals_.size();
        const CasePattern& pattern = clause.pattern;
        if (!compileCaseCondition(pattern, subjectSlot, subjectT, nextLabel)) return false;
        if (pattern.kind == PatternKind::Binding) {
            loadRaxLocal(subjectSlot);
            origin_ = StrOrigin::Unknown;
            cloneValue(subjectT);
            const int bindingOffset = allocLocal(pattern.bindingName, subjectT);
            if (bindingOffset < 0) return false;
            storeRaxLocal(bindingOffset);
        }
        if (!bindCasePayload(pattern, subjectSlot, subjectT)) return false;
        if (!compileBlock(clause.body)) return false;
        jumpTo(endLabel);
        bindLabel(nextLabel);
        locals_.resize(caseMark);
    }
    if (stmt->defaultBlock) {
        if (!compileBlock(stmt->defaultBlock)) return false;
    }
    bindLabel(endLabel);
    locals_.resize(mark);
    return true;
}

bool NativeCompiler::compileFunction(const FuncInfo& fn) {
    if (traceCalls_ != nullptr) traceCalls_->push_back("== fn " + fn.name);
    locals_.clear();
    loopStack_.clear();
    deferStack_.clear();
    loopDeferDepth_.clear();
    scopes_.clear();
    loopTempMarkSlot_.clear();
    loopBodyLocalMark_.clear();
    loopVarLocalMark_.clear();
    funcTempMarkSlot_ = -1;
    stmtTempMarkSlot_ = -1;
    stackWords_ = 0;
    maxLocalOffset_ = 0;
    currentFunction_ = &fn;
    returnLabel_ = newLabel();
    tempCounter_ = 0;

    u8(0x55);
    movRegReg(RBP, RSP);                                    // mov rbp, rsp
    rex(true, 0, 0, RSP); u8(0x81); modrm(3, 5, RSP);       // sub rsp, imm32
    framePatch_ = here();
    u32(0x40);

    for (size_t i = 0; i < fn.params.size(); ++i) {
        const ParamInfo& p = fn.params[i];
        std::string name = p.name.empty() ? ("__param_" + std::to_string(i)) : p.name;
        const int offset = allocLocal(name, p.type);
        if (offset < 0) return false;
        TypePtr pt = p.type;
        if (i < 4) {
            if (isFloatTypeOf(pt)) {
                if (pt->bits == 32) movdGprXmm(RAX, static_cast<int>(i));
                else movqGprXmm(RAX, static_cast<int>(i));
            } else {
                static const int regs[4] = {RCX, RDX, R8, R9};
                movRegReg(RAX, regs[i]);
                canonicalize(pt);
            }
        } else {
            loadRegMem64(RAX, RBP, 48 + static_cast<int32_t>(i - 4) * 8);
            canonicalize(pt);
        }
        storeRaxLocal(offset);
    }
    // MKOD 1.0.5 stage 5: a lambda receives its environment pointer in R10. It
    // is saved after the parameters so their fixed local offsets do not move.
    envLocal_ = -1;
    currentLambda_ = nullptr;
    if (fn.isLambda) {
        const int envOffset = allocLocal("__mkod_env", nullptr);
        if (envOffset < 0) return false;
        movRegReg(RAX, R10);
        storeRaxLocal(envOffset);
        envLocal_ = envOffset;
        currentLambda_ = &fn;
    }
    // Value semantics for str/struct parameters: clone only after every incoming
    // argument register has been saved (runtime helper calls clobber caller-saved
    // registers such as RDX/R8/R9 and XMM0-3).
    for (size_t i = 0; i < fn.params.size(); ++i) {
        const ParamInfo& p = fn.params[i];
        if (p.isSelf) continue;
        const int offset = 8 + static_cast<int>(i) * 8;
        TypePtr pt = p.type;
        if (isStringTypeOf(pt)) {
            // MKOD 1.0.4: a str parameter the body only reads is shared with
            // the caller instead of being cloned (see ParamWriteScan above).
            if (paramIsReadOnly(fn, p.name, &sema_)) continue;
            loadRaxLocal(offset);
            runtimeCall("mk_nat_str_clone", 1, [&]() { putArg(0); });
            // MKOD 1.0.6 stage 1b: the clone is owned by the callee (it is
            // released at the function exit when nothing escapes).
            storeRaxLocal(offset);
        } else if (isStructTypeOf(pt)) {
            loadRaxLocal(offset);
            runtimeCall("mk_nat_block_clone", 2, [&]() {
                putArg(0);
                emitDescArg(pt, 1);
            });
            storeRaxLocal(offset);
        }
    }
    // MKOD 1.0.6: the function's own temp scope. Parameter clones are taken
    // before the mark so statement releases never touch them; the exit path
    // releases the cloned parameters and everything above the mark.
    if (inlineDepth_ == 0) {
        paramLocalCount_ = locals_.size();
        funcTempMarkSlot_ = allocTemp();
        emitTempMarkToSlot(funcTempMarkSlot_);
        for (const ParamInfo& p : fn.params) {
            if (p.isSelf) continue;
            const bool cloned = isStringTypeOf(p.type) ? !paramIsReadOnly(fn, p.name, &sema_)
                                                       : isStructTypeOf(p.type);
            if (!cloned) continue;
            for (Local& local : locals_) {
                if (local.name == p.name) {
                    local.release = localCanRelease(fn, p.name, p.type);
                    break;
                }
            }
        }
    }
    if (options_.debug) {
        // MKOD 1.0.2 -g: record the active MKOD frame for panic stack traces.
        // Emitted after all parameter registers have been saved to their
        // locals so the runtime call cannot clobber incoming arguments.
        runtimeCall("mk_nat_frame_push", 1, [&]() {
            emitSiteArg(fn.name.empty() ? std::string("<entry>") : fn.name, 0);
        });
    }
    if (fn.decl && fn.decl->body) {
        if (!compileBlock(fn.decl->body)) return false;
    }
    xorEaxEax();
    if (isFloatTypeOf(fn.ret)) loadXmmGpr(0, RAX, fn.ret->bits != 32);
    bindLabel(returnLabel_);
    if (options_.debug) {
        // MKOD 1.0.2 -g: pop the frame while preserving the return value.
        pushRax();
        runtimeCall("mk_nat_frame_pop", 1, [&]() {
            xorEaxEax();
            putArg(0);
        });
        popRax();
        if (isFloatTypeOf(fn.ret)) loadXmmGpr(0, RAX, fn.ret->bits != 32);
    }
    // MKOD 1.0.6: the exit path releases the cloned parameters and everything
    // still on the temp list (a statement that returned early already released
    // its own bindings; the header makes the second release a no-op).
    if (funcTempMarkSlot_ >= 0) {
        pushRax();
        emitReleaseLocalsFrom(0);
        emitReleaseTempsForExit();
        popRax();
        if (isFloatTypeOf(fn.ret)) loadXmmGpr(0, RAX, fn.ret->bits != 32);
    }
    const uint32_t frameSize = alignUp(static_cast<uint32_t>(maxLocalOffset_ + 16), 16);
    putU32(code_, framePatch_, frameSize);
    u8(0xC9);
    u8(0xC3);
    return true;
}

bool NativeCompiler::compileEntry() {
    locals_.clear();
    loopStack_.clear();
    stackWords_ = 0;
    maxLocalOffset_ = 0;
    currentFunction_ = nullptr;
    envLocal_ = -1;
    currentLambda_ = nullptr;
    returnLabel_ = -1;
    funcTempMarkSlot_ = -1;
    stmtTempMarkSlot_ = -1;
    paramLocalCount_ = 0;
    scopes_.clear();
    loopTempMarkSlot_.clear();
    loopBodyLocalMark_.clear();
    loopVarLocalMark_.clear();
    tempCounter_ = 0;
    u8(0x55);
    movRegReg(RBP, RSP);
    rex(true, 0, 0, RSP); u8(0x83); modrm(3, 4, RSP); u8(0xF0);  // and rsp, -16
    rex(true, 0, 0, RSP); u8(0x81); modrm(3, 5, RSP);
    framePatch_ = here();
    u32(0x40);
    runtimeCall("mk_nat_init", 0, []() {});
    if (options_.debug) runtimeCall("mk_nat_debug_enable", 0, []() {});
    for (const GlobalInfo* g : globals_) {
        if (!g) continue;
        TypePtr gt = g->type;
        if (g->decl && g->decl->init) {
            if (!compileExprCoerced(g->decl->init, gt)) return false;
            cloneValue(gt);
        } else {
            defaultInit(gt);
        }
        // MKOD 1.0.6: a global lives for the whole run - take a tracked value
        // off the temp list so no statement release can free it.
        if (typeIsOwning(gt) && (!g->decl || !g->decl->init || exprAllocates(g->decl->init))) emitKeepRax();
        size_t at = 0;
        storeRaxRip(at);
        globalFixes_.push_back({at, globalIndex_[g]});
    }
    const FuncInfo* mainFn = sema_.mainFunc;
    if (mainFn == nullptr) return fail("native backend: no main function");
    {
        const int area = beginCall(0);
        emitCallFunction(mainFn);
        endCall(area);
        if (!mainFn->ret || mainFn->ret->kind == TypeKind::Void) xorEaxEax();
    }
    const int exitOffset = allocLocal("__exit_code", makeIntType(32, true));
    storeRaxLocal(exitOffset);
    // `markk run --memory-report` sets MKOD_MEMORY_REPORT=1 for the program; the
    // helper prints nothing unless the variable is set.
    runtimeCall("mk_nat_mem_report", 1, [&]() { xorEaxEax(); putArg(0); });
    runtimeCall("mk_rt_stdout_flush", 0, []() {});
    const int exitSlot = internImport("kernel32.dll", "ExitProcess");
    {
        const int area = beginCall(1);
        loadRaxLocal(exitOffset);
        putArg(0);
        loadIntArgs(1);
        emitCallImport(exitSlot);
        endCall(area);
    }
    u8(0xCC);
    const uint32_t frameSize = alignUp(static_cast<uint32_t>(maxLocalOffset_ + 16), 16);
    putU32(code_, framePatch_, frameSize);
    return true;
}

// MKOD 1.0.2 -g: writes `<exe>.mkodmap` next to the executable.
//
// Format (UTF-8 text, one record per line):
//   MKODMAP 1.0.3
//   image <image size> text-rva 0x1000
//   fn <name> <rva> <size> <file>:<line>
//   str <data-rva> <text>
//   end
// The RVA of a function is 0x1000 + its offset inside .text; the runtime prints
// the call stack itself (mk_nat_debug_stack_print), the map is the lookup table
// for the names and source lines.
bool NativeCompiler::writeDebugMap() {
    std::filesystem::path exePath(outputPath_);
    std::filesystem::path mapPath = exePath;
    mapPath.replace_extension(".mkodmap");
    std::ostringstream out;
    out << "MKODMAP " << MKOD_VERSION << "\n";
    out << "text-rva 0x1000\n";
    out << "fn <entry> 0x" << std::hex << (0x1000u + entryOffset_) << " "
        << std::dec << (entryEnd_ - entryOffset_) << " <entry>\n";
    for (const FuncInfo* fn : functions_) {
        if (fn == nullptr) continue;
        auto start = funcOffsets_.find(fn);
        auto end = funcEnds_.find(fn);
        if (start == funcOffsets_.end() || end == funcEnds_.end()) continue;
        std::string where = fn->loc.file.empty()
                                ? std::string("<unknown>")
                                : fn->loc.file + ":" + std::to_string(fn->loc.line);
        out << "fn " << (fn->name.empty() ? "<anonymous>" : fn->name) << " 0x" << std::hex
            << (0x1000u + start->second) << std::dec << " " << (end->second - start->second)
            << " " << where << "\n";
    }
    // String table: data RVA + escaped text (newlines/tabs escaped).
    for (size_t s = 0; s < strings_.size() && s < stringRvas_.size(); ++s) {
        std::string escaped;
        escaped.reserve(strings_[s].size() + 8);
        for (char c : strings_[s]) {
            if (c == '\n') escaped += "\\n";
            else if (c == '\r') escaped += "\\r";
            else if (c == '\t') escaped += "\\t";
            else if (static_cast<unsigned char>(c) < 0x20) escaped += '?';
            else escaped += c;
        }
        out << "str 0x" << std::hex << stringRvas_[s] << std::dec << " " << escaped << "\n";
    }
    out << "end\n";
    std::error_code ec;
    if (mapPath.has_parent_path()) std::filesystem::create_directories(mapPath.parent_path(), ec);
    std::ofstream file(mapPath, std::ios::binary | std::ios::trunc);
    if (!file) return fail("native backend: cannot create '" + mapPath.string() + "'");
    file << out.str();
    if (!file) return fail("native backend: failed while writing '" + mapPath.string() + "'");
    return true;
}

NativeResult NativeCompiler::run() {
    NativeResult result;
    std::vector<std::string> trace;
    if (std::getenv("MKOD_TRACE_CALLS") != nullptr) traceCalls_ = &trace;
    std::unordered_set<const FuncInfo*> seenFunctions;
    for (const ModuleInfo* mod : sema_.modules) {
        if (!mod || !mod->mod) continue;
        for (const auto& gd : mod->mod->globals) {
            auto it = mod->globals.find(gd->name);
            if (it == mod->globals.end() || it->second == nullptr || it->second->isExtern) continue;
            const GlobalInfo* g = it->second;
            if (globalsByEmit_.count(g->emitName) != 0) continue;
            globalIndex_[g] = static_cast<int>(globals_.size());
            globals_.push_back(g);
            globalsByEmit_[g->emitName] = g;
        }
        for (const FuncDeclPtr& fd : mod->mod->funcs) {
            if (!fd || !fd->body || fd->isExtern) continue;
            auto byDecl = sema_.funcByDecl.find(fd.get());
            if (byDecl == sema_.funcByDecl.end() || byDecl->second == nullptr) continue;
            if (byDecl->second->isExtern) continue;
            // MKOD 1.0.5 stage 1: a generic declaration is a template; only its
            // monomorphized instances are emitted.
            if (byDecl->second->isGeneric) continue;
            const FuncInfo* info = byDecl->second;
            if (seenFunctions.insert(info).second) functions_.push_back(info);
        }
        for (const StructDeclPtr& sd : mod->mod->structs) {
            if (!sd) continue;
            for (const FuncDeclPtr& md : sd->methods) {
                if (!md || !md->body || md->isExtern) continue;
                auto it = mod->funcs.find(sd->name + "." + md->name);
                if (it == mod->funcs.end() || it->second == nullptr || it->second->isExtern) continue;
                const FuncInfo* info = it->second;
                if (seenFunctions.insert(info).second) functions_.push_back(info);
            }
        }
    }
    // MKOD 1.0.5 stage 5: a lambda is not declared in a module, so it is taken
    // from the analyzer's creation order instead.
    for (const FuncInfo* lam : sema_.lambdaOrder) {
        if (lam == nullptr || lam->decl == nullptr || lam->decl->body == nullptr) continue;
        if (seenFunctions.insert(lam).second) functions_.push_back(lam);
    }
    if (sema_.mainFunc != nullptr && seenFunctions.insert(sema_.mainFunc).second)
        functions_.push_back(sema_.mainFunc);
    if (sema_.mainFunc == nullptr) {
        result.message = "native backend: program has no entry point";
        return result;
    }
    const size_t entryOffset = code_.size();
    entryOffset_ = entryOffset;
    if (!compileEntry()) {
        result.message = message_.empty() ? "native backend: entry codegen failed" : message_;
        return result;
    }
    const size_t entryEnd = code_.size();
    entryEnd_ = entryEnd;
    for (const FuncInfo* fn : functions_) {
        funcOffsets_[fn] = code_.size();
        if (!compileFunction(*fn)) {
            result.message = message_.empty() ? "native backend: codegen failed" : message_;
            return result;
        }
        funcEnds_[fn] = code_.size();
    }
    if (traceCalls_ != nullptr) {
        for (const std::string& name : trace) std::fprintf(stderr, "call %s\n", name.c_str());
        traceCalls_ = nullptr;
    }
    for (const JumpFix& jump : jumps_) {
        if (jump.label < 0 || static_cast<size_t>(jump.label) >= labels_.size() ||
            labels_[static_cast<size_t>(jump.label)] < 0) {
            result.message = "native backend internal error: unresolved label";
            return result;
        }
        const int32_t disp = static_cast<int32_t>(labels_[static_cast<size_t>(jump.label)]) -
                             static_cast<int32_t>(jump.dispOffset + 4);
        putU32(code_, jump.dispOffset, static_cast<uint32_t>(disp));
    }
    for (const CallFix& fix : callFixes_) {
        auto it = funcOffsets_.find(fix.target);
        if (it == funcOffsets_.end()) {
            result.message = "native backend internal error: call to an uncompiled function";
            return result;
        }
        const int32_t disp = static_cast<int32_t>(it->second) -
                             static_cast<int32_t>(fix.dispOffset + 4);
        putU32(code_, fix.dispOffset, static_cast<uint32_t>(disp));
    }
    for (const AddrFix& fix : addrFixes_) {
        auto it = funcOffsets_.find(fix.target);
        if (it == funcOffsets_.end()) {
            result.message = "native backend internal error: address of an uncompiled function";
            return result;
        }
        const int32_t disp = static_cast<int32_t>(it->second) -
                             static_cast<int32_t>(fix.dispOffset + 4);
        putU32(code_, fix.dispOffset, static_cast<uint32_t>(disp));
    }
    if (!writePe()) {
        result.message = message_.empty() ? "native backend: cannot write executable" : message_;
        return result;
    }
    if (options_.debug && !writeDebugMap()) {
        result.message = message_.empty() ? "native backend: cannot write debug map" : message_;
        return result;
    }
    result.ok = true;
    return result;
}

}  // namespace

NativeResult compileNative(const Program& program, const SemaResult& sema,
                           const std::string& outputExe, const NativeOptions& options) {
    (void)program;
    NativeCompiler compiler(sema, outputExe, options);
    return compiler.run();
}

}  // namespace mkod













