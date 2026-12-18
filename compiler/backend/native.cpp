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
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mkod {
namespace {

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

struct ImportFunc { std::string name; int slot = 0; };
struct ImportDll { std::string name; std::vector<ImportFunc> funcs; };
struct ImportSlot { int dll = 0; std::string name; uint32_t iatRva = 0; };

// x64 register ids
constexpr int RAX = 0, RCX = 1, RDX = 2, RBX = 3, RSP = 4, RBP = 5, RSI = 6, RDI = 7;
constexpr int R8 = 8, R9 = 9, R10 = 10, R11 = 11;

class NativeCompiler {
public:
    NativeCompiler(const SemaResult& sema, const std::string& output)
        : sema_(sema), outputPath_(output) {}

    NativeResult run();

private:
    struct Local { std::string name; int offset = 0; TypePtr type; };
    struct JumpFix { size_t dispOffset = 0; int label = 0; };
    struct CallFix { size_t dispOffset = 0; const FuncInfo* target = nullptr; };
    struct AddrFix { size_t dispOffset = 0; const FuncInfo* target = nullptr; };
    struct IatFix { size_t dispOffset = 0; int slot = 0; };
    struct StringFix { size_t dispOffset = 0; int index = 0; };
    struct GlobalFix { size_t dispOffset = 0; int index = 0; };

    enum class LMode { Slot64, Raw, StringObj, StructBlock };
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
    void emitCallImport(int slot);
    void emitCallFunction(const FuncInfo* target);
    void emitLoadFuncAddress(const FuncInfo* target);
    void emitCallAlignment(bool& padded);
    void emitCallAlignmentEnd(bool padded);
    int allocLocal(const std::string& name, const TypePtr& type);
    int allocTemp();
    int findLocal(const std::string& name) const;
    const GlobalInfo* lookupGlobal(const std::string& emitName) const;

    int beginCall(int nArgs);
    void endCall(int areaWords);
    void putArg(int slot);
    void loadIntArgs(int count);
    void loadWin64Args(const std::vector<TypePtr>& params);
    template <class Fill>
    void runtimeCall(const char* name, int nArgs, Fill&& fill) {
        const int area = beginCall(nArgs);
        fill();
        loadIntArgs(nArgs);
        emitCallImport(internImport("mkod_rt.dll", name));
        endCall(area);
    }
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
    bool compileIf(const IfStmt& stmt);
    bool compileWhile(const WhileStmt& stmt);
    bool compileFor(const ForStmt& stmt);
    bool compileForIn(const ForInStmt& stmt);
    bool compileMatch(const std::shared_ptr<MatchStmt>& stmt);
    bool compileExpr(const ExprPtr& expr);
    bool compileExprCoerced(const ExprPtr& expr, const TypePtr& to);
    bool compileBinary(const BinaryExpr& bin);
    bool compileUnary(const UnaryExpr& unary);
    bool compileCall(const CallExpr& call);
    bool compileBuiltinCall(const CallExpr& call, const BuiltinCall& builtin);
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
    void emitBinaryCore(Tok op, const TypePtr& commonType);
    void emitCompareCore(Tok op, const TypePtr& commonType);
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

    const SemaResult& sema_;
    std::string outputPath_;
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
    std::vector<Local> locals_;
    std::vector<std::pair<int, int>> loopStack_;
    int returnLabel_ = -1;
    int stackWords_ = 0;
    int maxLocalOffset_ = 0;
    size_t framePatch_ = 0;
    const FuncInfo* currentFunction_ = nullptr;
    int tempCounter_ = 0;
    bool writePe();
};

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

void NativeCompiler::emitCallImport(int slot) {
    u8(0xFF); u8(0x15);
    const size_t at = here();
    u32(0);
    iatFixes_.push_back({at, slot});
}

void NativeCompiler::emitCallFunction(const FuncInfo* target) {
    u8(0xE8);
    const size_t at = here();
    u32(0);
    callFixes_.push_back({at, target});
}

void NativeCompiler::emitLoadFuncAddress(const FuncInfo* target) {
    const size_t at = leaRegRip(RAX);
    addrFixes_.push_back({at, target});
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
        case TypeKind::Enum: {
            TypePtr base = enumBase(elem);
            return base ? elementKind(base) : 5;
        }
        default: return 11;
    }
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

const uint32_t sizeOfImage = alignUp(dataRva + dataVirtualSize, kSectionAlign);
    const uint32_t dataRawOffset = kHeadersSize + textRawSize;
    const uint32_t fileSize = dataRawOffset + dataRawSize;
    std::vector<uint8_t> image(fileSize, 0);
    image[0] = 'M'; image[1] = 'Z';
    putU32(image, 0x3C, 0x40);
    image[0x40] = 'P'; image[0x41] = 'E';
    putU16(image, 0x44, 0x8664);
    putU16(image, 0x46, 2);
    putU16(image, 0x54, 0xF0);
    putU16(image, 0x56, 0x0023);
    const size_t opt = 0x58;
    putU16(image, opt + 0, 0x20B);
    image[opt + 2] = 1;
    putU32(image, opt + 4, textRawSize);
    putU32(image, opt + 8, dataRawSize);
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
    putU16(image, opt + 68, 3);
    putU16(image, opt + 70, 0x0100);
    putU32(image, opt + 72, 0x00100000u);
    putU32(image, opt + 80, 0x00001000u);
    putU32(image, opt + 88, 0x00100000u);
    putU32(image, opt + 96, 0x00001000u);
    putU32(image, opt + 108, 16);
    const size_t dataDirs = opt + 112;
    putU32(image, dataDirs + 8, dataRva);
    putU32(image, dataDirs + 12, descriptorsSize);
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
    std::memcpy(image.data() + kHeadersSize, code_.data(), code_.size());
    std::memcpy(image.data() + dataRawOffset, data.data(), data.size());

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
        rex(true, RAX, 0, RAX); u8(0x0F); u8(t->kind == TypeKind::Char ? 0xBE : 0xB6);
        modrm(3, RAX, RAX); return;
    }
    if (!isIntegerType(t)) { loadRegMem64(RAX, RAX, 0); return; }
    const bool signedTy = t->kind == TypeKind::Int;
    if (t->bits > 32) { loadRegMem64(RAX, RAX, 0); return; }
    if (t->bits > 16) {
        if (signedTy) { rex(true, RAX, 0, RAX); u8(0x63); modrm(3, RAX, RAX); }
        else loadRegMem32(RAX, RAX, 0);
        return;
    }
    if (t->bits > 8) {
        rex(true, RAX, 0, RAX); u8(0x0F); u8(signedTy ? 0xBF : 0xB7); modrm(3, RAX, RAX); return;
    }
    rex(true, RAX, 0, RAX); u8(0x0F); u8(signedTy ? 0xBE : 0xB6); modrm(3, RAX, RAX);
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
        const int kind = elementKind(type->elem);
        runtimeCall("mk_nat_arr_new", 1, [&]() { movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(0); });
        return true;
    }
    if (isStructTypeOf(type)) {
        const int size = structSize(type);
        runtimeCall("mk_nat_alloc", 1, [&]() { movRegImm64(RAX, static_cast<uint64_t>(size)); putArg(0); });
        return true;
    }
    xorEaxEax();
    return true;
}

bool NativeCompiler::cloneValue(const TypePtr& type) {
    if (!type) return true;
    if (isStringTypeOf(type)) {
        runtimeCall("mk_nat_str_clone", 1, [&]() { putArg(0); });
        return true;
    }
    if (isArrayTypeOf(type)) {
        const int kind = elementKind(type->elem);
        runtimeCall("mk_nat_arr_clone", 2, [&]() {
            putArg(0);
            movRegImm64(RAX, static_cast<uint64_t>(kind));
            putArg(1);
        });
        return true;
    }
    if (isStructTypeOf(type)) {
        const int size = structSize(type);
        runtimeCall("mk_nat_memdup", 2, [&]() {
            putArg(0);
            movRegImm64(RAX, static_cast<uint64_t>(size));
            putArg(1);
        });
        return true;
    }
    return true;
}

void NativeCompiler::loadFromAddress(LMode mode, const TypePtr& type) {
    switch (mode) {
        case LMode::Slot64: loadRegMem64(RAX, RAX, 0); break;
        case LMode::Raw: loadRawFromRax(type); break;
        case LMode::StringObj:
        case LMode::StructBlock: break;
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
    if (mode == LMode::StructBlock) {
        const int valueSlot = allocTemp();
        storeRaxLocal(valueSlot);
        const int size = structSize(type);
        runtimeCall("mk_nat_memcpy", 3, [&]() {
            loadRaxLocal(addrSlot); putArg(0);
            loadRaxLocal(valueSlot); putArg(1);
            movRegImm64(RAX, static_cast<uint64_t>(size)); putArg(2);
        });
    }
}

void NativeCompiler::loadLValue(const LValue& lv) { loadFromAddress(lv.mode, lv.type); }

bool NativeCompiler::compileStringLiteral(const std::string& text) {
    const int index = internString(text);
    const size_t at = leaRegRip(RAX);
    stringFixes_.push_back({at, index});
    runtimeCall("mk_nat_str_lit", 1, [&]() { putArg(0); });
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
        const int offset = findLocal(id->name);
        if (offset >= 0) {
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
        lv.type = type; lv.mode = LMode::StructBlock; ok = true; return lv;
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
        if (isArrayTypeOf(baseType)) {
            const int kind = elementKind(baseType->elem);
            runtimeCall("mk_nat_arr_elem_addr", 3, [&]() {
                compileExpr(ix->base); putArg(0);
                movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
                compileExpr(ix->index); putArg(2);
            });
            TypePtr elem = baseType->elem;
            lv.type = elem;
            if (isStringTypeOf(elem)) lv.mode = LMode::StringObj;
            else if (isStructTypeOf(elem) || isArrayTypeOf(elem) || isPointerType(elem) || isFunctionType(elem))
                lv.mode = LMode::Slot64;
            else lv.mode = LMode::Raw;
            ok = true; return lv;
        }
        if (isStringTypeOf(baseType)) {
            runtimeCall("mk_nat_str_char_addr", 2, [&]() {
                compileExpr(ix->base); putArg(0);
                compileExpr(ix->index); putArg(1);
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
                movRegImm64(RDX, static_cast<uint64_t>(stride));
                imulRegReg(RAX, RDX);
                addRegReg(RAX, RCX);
            } else {
                addRegReg(RAX, RCX);
            }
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
            if (isStructTypeOf(lv.type) || isArrayTypeOf(lv.type)) loadRegMem64(RAX, RAX, 0);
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
    } else if (conv == ConvKind::Str || (isStringTypeOf(to) && !isStringTypeOf(from))) {
        emitValueToStr(from);
        effectiveFrom = makeStringType();
    }
    coerce(effectiveFrom, to);
    return true;
}

bool NativeCompiler::compileExpr(const ExprPtr& expr) {
    if (!expr) return fail("native backend: missing expression");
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
            for (size_t i = 0; i < is->text.size(); ++i) {
                if (!is->text[i].empty()) {
                    compileStringLiteral(is->text[i]);
                    const int partSlot = allocTemp();
                    storeRaxLocal(partSlot);
                    runtimeCall("mk_nat_str_concat", 2, [&]() {
                        loadRaxLocal(resultSlot); putArg(0);
                        loadRaxLocal(partSlot); putArg(1);
                    });
                    storeRaxLocal(resultSlot);
                }
                if (i < is->exprs.size() && is->exprs[i]) {
                    TypePtr partType = sema_.typeOf(is->exprs[i].get());
                    if (!compileExpr(is->exprs[i])) return false;
                    emitValueToStr(partType);
                    const int partSlot = allocTemp();
                    storeRaxLocal(partSlot);
                    runtimeCall("mk_nat_str_concat", 2, [&]() {
                        loadRaxLocal(resultSlot); putArg(0);
                        loadRaxLocal(partSlot); putArg(1);
                    });
                    storeRaxLocal(resultSlot);
                }
            }
            loadRaxLocal(resultSlot);
            return true;
        }

        case ExprKind::Ident: {
            if (const FuncInfo* fn = sema_.funcValueOf(expr.get())) {
                emitLoadFuncAddress(fn);
                return true;
            }
            auto id = std::static_pointer_cast<IdentExpr>(expr);
            const int offset = findLocal(id->name);
            if (offset >= 0) { loadRaxLocal(offset); return true; }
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
            const int offset = findLocal("self");
            if (offset < 0) return fail("native backend: 'self' outside a method");
            loadRaxLocal(offset);
            return true;
        }
        case ExprKind::Unary: return compileUnary(*std::static_pointer_cast<UnaryExpr>(expr));
        case ExprKind::Binary: return compileBinary(*std::static_pointer_cast<BinaryExpr>(expr));
        case ExprKind::Call: return compileCall(*std::static_pointer_cast<CallExpr>(expr));
        case ExprKind::Cast: {
            auto cast = std::static_pointer_cast<CastExpr>(expr);
            TypePtr to = sema_.typeOf(expr.get());
            return compileExprCoerced(cast->expr, to);
        }
        case ExprKind::Index: {
            auto ix = std::static_pointer_cast<IndexExpr>(expr);
            TypePtr baseType = sema_.typeOf(ix->base.get());
            if (isArrayTypeOf(baseType)) {
                const int kind = elementKind(baseType->elem);
                runtimeCall("mk_nat_arr_get", 3, [&]() {
                    compileExpr(ix->base); putArg(0);
                    movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
                    compileExpr(ix->index); putArg(2);
                });
                return true;
            }
            if (isStringTypeOf(baseType)) {
                runtimeCall("mk_nat_str_char_at", 2, [&]() {
                    compileExpr(ix->base); putArg(0);
                    compileExpr(ix->index); putArg(1);
                });
                canonicalize(makeCharType());
                return true;
            }
            bool ok = false;
            LValue lv = compileLValue(expr, ok);
            if (!ok) return fail("native backend: invalid index expression");
            loadLValue(lv);
            return true;
        }
        case ExprKind::Member: {
            auto m = std::static_pointer_cast<MemberExpr>(expr);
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
                return true;
            }
            return fail("native backend: unsupported member value '" + m->name + "'");
        }
        case ExprKind::StructInit: {
            auto si = std::static_pointer_cast<StructInitExpr>(expr);
            auto found = sema_.structInits.find(si.get());
            if (found == sema_.structInits.end() || found->second == nullptr)
                return fail("native backend: unresolved struct initialiser");
            const StructInfo* info = found->second;
            const int size = static_cast<int>(info->fields.size() * 8);
            const int blockSlot = allocTemp();
            runtimeCall("mk_nat_alloc", 1, [&]() {
                movRegImm64(RAX, static_cast<uint64_t>(size)); putArg(0);
            });
            storeRaxLocal(blockSlot);
            for (const FieldInit& fi : si->fields) {
                const FieldInfo* field = info->findField(fi.name);
                if (field == nullptr || !fi.value) continue;
                if (!compileExprCoerced(fi.value, field->type)) return false;
                cloneValue(field->type);
                const int valueSlot = allocTemp();
                storeRaxLocal(valueSlot);
                loadRegMem64(RCX, RBP, -blockSlot);
                loadRaxLocal(valueSlot);
                storeRegMem64(RCX, field->index * 8, RAX);
            }
            loadRaxLocal(blockSlot);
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

bool NativeCompiler::compileBinary(const BinaryExpr& bin) {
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
    emitBinaryCore(bin.op, common);
    return true;
}

void NativeCompiler::emitBinaryCore(Tok op, const TypePtr& commonType) {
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
        runtimeCall(op == Tok::Slash ? "mk_rt_panic_div_zero" : "mk_rt_panic_mod_zero", 0, []() {});
        bindLabel(ok);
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
        const bool dbl = commonType->bits != 32;
        popRcx();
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
    popRcx();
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

bool NativeCompiler::compileAssign(const std::shared_ptr<AssignStmt>& assign) {
    if (!assign || !assign->target) return fail("native backend: missing assignment target");
    bool ok = false;
    LValue lv = compileLValue(assign->target, ok);
    if (!ok) return fail("native backend: invalid assignment target");
    const int addrSlot = allocTemp();
    storeRaxLocal(addrSlot);
    const TypePtr targetT = lv.type;
    if (assign->op == Tok::Assign) {
        if (!compileExprCoerced(assign->value, targetT)) return false;
        if (targetT && (isStringTypeOf(targetT) || isArrayTypeOf(targetT) || isStructTypeOf(targetT))) {
            if (lv.mode != LMode::StringObj && lv.mode != LMode::StructBlock) cloneValue(targetT);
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
    emitBinaryCore(binOp, common);
    coerce(common, targetT);
    storeToAddress(lv.mode, targetT, addrSlot);
    return true;
}

bool NativeCompiler::compileBuiltinCall(const CallExpr& call, const BuiltinCall& builtin) {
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
        if (isStructTypeOf(elemT) || isArrayTypeOf(elemT)) {
            loadRaxLocal(valSlot); cloneValue(elemT); storeRaxLocal(valSlot);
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
        runtimeCall("mk_nat_arr_pop", 2, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
        });
        return true;
    }
    if (op == "arrayFirst" || op == "arrayLast") {
        runtimeCall(op == "arrayFirst" ? "mk_nat_arr_first" : "mk_nat_arr_last", 2, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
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
        if (isStructTypeOf(elemT) || isArrayTypeOf(elemT)) {
            loadRaxLocal(valSlot); cloneValue(elemT); storeRaxLocal(valSlot);
        }
        runtimeCall("mk_nat_arr_insert", 4, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            loadArg(idxSlot, 2);
            loadArg(valSlot, 3);
        });
        return true;
    }
    if (op == "arrayRemoveAt") {
        int idxSlot = -1;
        if (!evalSlot(call.args[0], makeIntType(32, true), idxSlot)) return false;
        runtimeCall("mk_nat_arr_remove_at", 3, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            loadArg(idxSlot, 2);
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
        runtimeCall("mk_nat_arr_resize", 4, [&]() {
            loadArg(recvSlot, 0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            loadArg(countSlot, 2);
            loadArg(valSlot, 3);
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
        runtimeCall(op == "strRepeat" ? "mk_nat_str_repeat" : "mk_nat_str_char_at", 2, [&]() {
            loadArg(recvSlot, 0); loadArg(countSlot, 1);
        });
        if (op == "strCharAt") canonicalize(makeCharType());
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

bool NativeCompiler::compileCall(const CallExpr& call) {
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
        runtimeCall("mk_nat_alloc", 1, [&]() { movRegImm64(RAX, 16); putArg(0); });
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
        runtimeCall("mk_nat_arr_new", 1, [&]() {
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(0);
        });
        storeRaxLocal(vecSlot);
        for (const ExprPtr& arg : call.args) {
            if (!compileExprCoerced(arg, elemT)) return false;
            if (isStructTypeOf(elemT) || isArrayTypeOf(elemT)) cloneValue(elemT);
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
        if (!call.args.empty() && call.args[0] && call.args[0]->kind == ExprKind::StructInit)
            return compileExpr(call.args[0]);
        const int size = static_cast<int>(info->fields.size() * 8);
        runtimeCall("mk_nat_alloc", 1, [&]() {
            movRegImm64(RAX, static_cast<uint64_t>(size)); putArg(0);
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
        std::vector<int> slots;
        if (!evalToSlots(call.args, params, slots)) return false;
        win64Call(params, fnType->fnRet, [&]() {
            loadRaxLocal(fnSlot);
            movRegReg(R11, RAX);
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
    if (target.kind == CallTarget::Kind::Extern || fn->isExtern) {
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

bool NativeCompiler::compileBlock(const BlockPtr& block) {
    if (!block) return true;
    const size_t mark = locals_.size();
    for (const StmtPtr& stmt : block->stmts) {
        if (!compileStmt(stmt)) return false;
    }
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
            if (let->init) {
                if (!compileExprCoerced(let->init, type)) return false;
                cloneValue(type);
            } else {
                defaultInit(type);
            }
            const int offset = allocLocal(let->name, type);
            if (offset < 0) return false;
            storeRaxLocal(offset);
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
            if (ret->value) {
                if (!compileExprCoerced(ret->value, retT)) return false;
                if (isFloatTypeOf(retT)) loadXmmGpr(0, RAX, retT->bits != 32);
            } else {
                xorEaxEax();
            }
            jumpTo(returnLabel_);
            return true;
        }
        case StmtKind::Break:
            if (loopStack_.empty()) return fail("native backend: break outside loop");
            jumpTo(loopStack_.back().first);
            return true;
        case StmtKind::Continue:
            if (loopStack_.empty()) return fail("native backend: continue outside loop");
            jumpTo(loopStack_.back().second);
            return true;
        case StmtKind::Block:
            return fail("native backend: unexpected block statement");
        default:
            return fail("native backend: unsupported statement");
    }
}

bool NativeCompiler::compileIf(const IfStmt& stmt) {
    const int endLabel = newLabel();
    int nextLabel = newLabel();
    if (!compileExpr(stmt.cond)) return false;
    testRaxRax();
    jumpIfZero(nextLabel);
    if (!compileBlock(stmt.thenBlock)) return false;
    jumpTo(endLabel);
    bindLabel(nextLabel);
    for (const auto& branch : stmt.elifs) {
        nextLabel = newLabel();
        if (!compileExpr(branch.first)) return false;
        testRaxRax();
        jumpIfZero(nextLabel);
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
    bindLabel(startLabel);
    if (!compileExpr(stmt.cond)) return false;
    testRaxRax();
    jumpIfZero(endLabel);
    loopStack_.push_back({endLabel, startLabel});
    const bool ok = compileBlock(stmt.body);
    loopStack_.pop_back();
    if (!ok) return false;
    jumpTo(startLabel);
    bindLabel(endLabel);
    return true;
}

bool NativeCompiler::compileFor(const ForStmt& stmt) {
    const size_t mark = locals_.size();
    if (stmt.init && !compileStmt(stmt.init)) return false;
    const int startLabel = newLabel();
    const int endLabel = newLabel();
    const int continueLabel = newLabel();
    bindLabel(startLabel);
    if (stmt.cond) {
        if (!compileExpr(stmt.cond)) return false;
        testRaxRax();
        jumpIfZero(endLabel);
    }
    loopStack_.push_back({endLabel, continueLabel});
    const bool ok = compileBlock(stmt.body);
    loopStack_.pop_back();
    if (!ok) return false;
    bindLabel(continueLabel);
    if (stmt.step && !compileStmt(stmt.step)) return false;
    jumpTo(startLabel);
    bindLabel(endLabel);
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
        loadRaxLocal(varOffset);
        pushRax();
        loadRaxLocal(hiSlot);
        emitCompareCore(Tok::Le, elemT);
        testRaxRax();
        jumpIfZero(endLabel);
        loopStack_.push_back({endLabel, continueLabel});
        const bool ok = compileBlock(stmt.body);
        loopStack_.pop_back();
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
        const int startLabel = newLabel();
        const int continueLabel = newLabel();
        const int endLabel = newLabel();
        bindLabel(startLabel);
        loadRaxLocal(idxSlot);
        pushRax();
        loadRaxLocal(lenSlot);
        emitCompareCore(Tok::Lt, makeIntType(32, true));
        testRaxRax();
        jumpIfZero(endLabel);
        runtimeCall("mk_nat_arr_get", 3, [&]() {
            loadRaxLocal(arrSlot); putArg(0);
            movRegImm64(RAX, static_cast<uint64_t>(kind)); putArg(1);
            loadRaxLocal(idxSlot); putArg(2);
        });
        cloneValue(elemT);
        storeRaxLocal(varOffset);
        loopStack_.push_back({endLabel, continueLabel});
        const bool ok = compileBlock(stmt.body);
        loopStack_.pop_back();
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
        loadRaxLocal(idxSlot);
        pushRax();
        loadRaxLocal(lenSlot);
        emitCompareCore(Tok::Lt, makeIntType(32, true));
        testRaxRax();
        jumpIfZero(endLabel);
        runtimeCall("mk_nat_str_char_at", 2, [&]() {
            loadRaxLocal(strSlot); putArg(0);
            loadRaxLocal(idxSlot); putArg(1);
        });
        canonicalize(makeCharType());
        storeRaxLocal(varOffset);
        loopStack_.push_back({endLabel, continueLabel});
        const bool ok = compileBlock(stmt.body);
        loopStack_.pop_back();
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
        bool conditionChecked = false;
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
            conditionChecked = true;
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
            conditionChecked = true;
        } else if (pattern.kind == PatternKind::EnumVariant) {
            const auto* info = subjectT ? static_cast<const EnumInfo*>(subjectT->decl) : nullptr;
            const VariantInfo* variant = info ? info->findVariant(pattern.variant) : nullptr;
            if (variant == nullptr) return fail("native backend: unresolved enum case variant");
            loadRaxLocal(subjectSlot);
            movRegImm64(RCX, static_cast<uint64_t>(variant->value));
            cmpRegReg(RAX, RCX);
            jumpIfNotZero(nextLabel);
            conditionChecked = true;
        }
        (void)conditionChecked;
        if (pattern.kind == PatternKind::Binding) {
            loadRaxLocal(subjectSlot);
            cloneValue(subjectT);
            const int bindingOffset = allocLocal(pattern.bindingName, subjectT);
            if (bindingOffset < 0) return false;
            storeRaxLocal(bindingOffset);
        }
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
    locals_.clear();
    loopStack_.clear();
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
    // Value semantics for str/struct parameters: clone only after every incoming
    // argument register has been saved (runtime helper calls clobber caller-saved
    // registers such as RDX/R8/R9 and XMM0-3).
    for (size_t i = 0; i < fn.params.size(); ++i) {
        const ParamInfo& p = fn.params[i];
        if (p.isSelf) continue;
        const int offset = 8 + static_cast<int>(i) * 8;
        TypePtr pt = p.type;
        if (isStringTypeOf(pt)) {
            loadRaxLocal(offset);
            runtimeCall("mk_nat_str_clone", 1, [&]() { putArg(0); });
            storeRaxLocal(offset);
        } else if (isStructTypeOf(pt)) {
            const int size = structSize(pt);
            loadRaxLocal(offset);
            runtimeCall("mk_nat_memdup", 2, [&]() {
                putArg(0);
                movRegImm64(RAX, static_cast<uint64_t>(size)); putArg(1);
            });
            storeRaxLocal(offset);
        }
    }
    if (fn.decl && fn.decl->body) {
        if (!compileBlock(fn.decl->body)) return false;
    }
    xorEaxEax();
    if (isFloatTypeOf(fn.ret)) loadXmmGpr(0, RAX, fn.ret->bits != 32);
    bindLabel(returnLabel_);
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
    returnLabel_ = -1;
    tempCounter_ = 0;
    u8(0x55);
    movRegReg(RBP, RSP);
    rex(true, 0, 0, RSP); u8(0x83); modrm(3, 4, RSP); u8(0xF0);  // and rsp, -16
    rex(true, 0, 0, RSP); u8(0x81); modrm(3, 5, RSP);
    framePatch_ = here();
    u32(0x40);
    runtimeCall("mk_nat_init", 0, []() {});
    for (const GlobalInfo* g : globals_) {
        if (!g) continue;
        TypePtr gt = g->type;
        if (g->decl && g->decl->init) {
            if (!compileExprCoerced(g->decl->init, gt)) return false;
            cloneValue(gt);
        } else {
            defaultInit(gt);
        }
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

NativeResult NativeCompiler::run() {
    NativeResult result;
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
            auto it = mod->funcs.find(fd->name);
            if (it == mod->funcs.end() || it->second == nullptr || it->second->isExtern) continue;
            const FuncInfo* info = it->second;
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
    if (sema_.mainFunc != nullptr && seenFunctions.insert(sema_.mainFunc).second)
        functions_.push_back(sema_.mainFunc);
    if (sema_.mainFunc == nullptr) {
        result.message = "native backend: program has no entry point";
        return result;
    }
    if (!compileEntry()) {
        result.message = message_.empty() ? "native backend: entry codegen failed" : message_;
        return result;
    }
    for (const FuncInfo* fn : functions_) {
        funcOffsets_[fn] = code_.size();
        if (!compileFunction(*fn)) {
            result.message = message_.empty() ? "native backend: codegen failed" : message_;
            return result;
        }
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
    result.ok = true;
    return result;
}

}  // namespace

NativeResult compileNative(const Program& program, const SemaResult& sema,
                           const std::string& outputExe) {
    (void)program;
    NativeCompiler compiler(sema, outputExe);
    return compiler.run();
}

}  // namespace mkod













