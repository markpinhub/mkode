// sema.hpp - MKOD semantic analysis and type checking (MarkK 1.0)
//
// The analyzer is a three phase walk over a loaded Program:
//
//   phase 1  collect every top level name of every module (symbol tables)
//   phase 2  resolve declarations (field types, function signatures, enums)
//   phase 3  check initialisers and function bodies, infer expression types
//
// The result carries the inferred type of every expression, the resolved target
// of every call and the struct behind every aggregate initialiser. The C++
// backend consumes that information instead of re-deriving it.
#pragma once

#include "types.hpp"
#include "../ast/ast.hpp"
#include "../modules/program.hpp"
#include "../diagnostics/diagnostics.hpp"

#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mkod {

// ---------------------------------------------------------------------------
// Declaration metadata
// ---------------------------------------------------------------------------
struct FieldInfo {
    std::string name;
    TypePtr type;
    bool isPub = false;
    int index = 0;
    const FieldDecl* decl = nullptr;
    SourceLoc loc;
};

struct MethodInfo {
    std::string name;
    const FuncDecl* decl = nullptr;
    bool isPub = false;
    SourceLoc loc;
};

struct StructInfo {
    std::string name;
    std::string emitName;      // mangled C++ type name
    bool isClass = false;
    bool isPub = false;
    const Module* module = nullptr;
    const StructDecl* decl = nullptr;
    SourceLoc loc;
    std::vector<FieldInfo> fields;
    std::vector<MethodInfo> methods;
    TypePtr selfType;

    const FieldInfo* findField(const std::string& n) const;
    const MethodInfo* findMethod(const std::string& n) const;
};

struct VariantInfo {
    std::string name;
    long long value = 0;
    SourceLoc loc;
};

struct EnumInfo {
    std::string name;
    std::string emitName;
    bool isPub = false;
    const Module* module = nullptr;
    const EnumDecl* decl = nullptr;
    SourceLoc loc;
    TypePtr base;
    std::vector<VariantInfo> variants;
    TypePtr selfType;

    const VariantInfo* findVariant(const std::string& n) const;
};

struct ParamInfo {
    std::string name;
    TypePtr type;
    bool isSelf = false;
    SourceLoc loc;
};

struct FuncInfo {
    std::string name;
    std::string emitName;      // mangled C++ function name
    bool isExtern = false;
    bool variadic = false;
    bool isPub = false;
    bool isMethod = false;
    const StructInfo* owner = nullptr;
    const Module* module = nullptr;
    const FuncDecl* decl = nullptr;
    SourceLoc loc;
    TypePtr ret;               // never null; void for procedures
    std::vector<ParamInfo> params;

    bool hasSelfParam() const { return !params.empty() && params.front().isSelf; }
};

struct GlobalInfo {
    std::string name;
    std::string emitName;
    TypePtr type;
    bool isConst = false;
    bool isVar = false;
    bool isExtern = false;
    bool isPub = false;
    bool typeResolved = false;
    bool hasConstValue = false;
    long long constValue = 0;
    const Module* module = nullptr;
    const GlobalDecl* decl = nullptr;
    SourceLoc loc;
};

struct ModuleInfo {
    const Module* mod = nullptr;
    std::string name;               // "std.io"
    std::string prefix;             // "mkod_std_io"
    std::unordered_map<std::string, const FuncInfo*> funcs;
    std::unordered_map<std::string, const StructInfo*> structs;
    std::unordered_map<std::string, const EnumInfo*> enums;
    std::unordered_map<std::string, const GlobalInfo*> globals;
    std::vector<const ModuleInfo*> imports;
    std::vector<SourceLoc> importLocs;   // parallel to imports (MK7003)
    std::vector<bool> importQuiet;       // parallel to imports: alias starts with '_'
    std::unordered_map<std::string, const ModuleInfo*> importAliases;  // alias / short name
    // MKOD 1.0.3: modules reached through this module's import declarations.
    // Used by the unused-import warning (MK7003).
    mutable std::unordered_set<const ModuleInfo*> usedImports;

    const ModuleInfo* findImport(const std::string& moduleName) const;
};

// ---------------------------------------------------------------------------
// Backend annotations
// ---------------------------------------------------------------------------
struct CallTarget {
    enum class Kind { Error, Function, Method, Extern, Range, Array, New, Indirect } kind = Kind::Error;
    const FuncInfo* func = nullptr;
    const StructInfo* structType = nullptr;   // `new T`, method owner
    bool onPointer = false;                   // receiver is `ptr T`
};

struct MemberRef {
    enum class Kind { Field, Method, EnumVariant, Qualified } kind = Kind::Field;
    int fieldIndex = 0;
    std::string emitName;                     // mangled name for enum variants / module members
    const FuncInfo* method = nullptr;
};

// Implicit conversions the backend must materialise.
enum class ConvKind { None = 0, CStr = 1, Data = 2, Str = 3, VoidPtr = 4, BytePtr = 5 };

// A call of one of the built-in `[T]` / `str` methods (MKOD 1.0 has no
// generics, so collections and strings expose their API as language builtins).
struct BuiltinCall {
    std::string op;          // e.g. "arrayPush", "strSplit"
    TypePtr receiverType;    // type the method was invoked on
};

struct SemaOptions {
    bool requireMain = false;   // build/run need an entry point, `check` does not
};

// Owns the declaration metadata referenced by the pointers inside SemaResult.
// The analyzer moves its pools here when it finishes, so the pointers stay
// valid for as long as the result (and the code generator using it) lives.
struct SemaArena {
    std::deque<StructInfo> structs;
    std::deque<EnumInfo> enums;
    std::deque<FuncInfo> funcs;
    std::deque<GlobalInfo> globals;
    std::deque<ModuleInfo> modules;
};

struct SemaResult {
    bool ok = false;
    std::shared_ptr<SemaArena> arena;
    std::vector<const ModuleInfo*> modules;   // program order (dependencies first)
    const ModuleInfo* rootModule = nullptr;
    const FuncInfo* mainFunc = nullptr;

    std::unordered_map<const Expr*, TypePtr> exprTypes;
    std::unordered_map<const Expr*, ConvKind> conversions;
    std::unordered_map<const CallExpr*, CallTarget> calls;
    std::unordered_map<const StructInitExpr*, const StructInfo*> structInits;
    std::unordered_map<const MemberExpr*, MemberRef> members;
    std::unordered_map<const LetStmt*, TypePtr> letTypes;
    std::unordered_map<const GlobalDecl*, TypePtr> globalTypes;
    std::unordered_map<const ForInStmt*, TypePtr> forInTypes;   // element type
    std::unordered_map<const MatchStmt*, TypePtr> matchTypes;
    std::unordered_map<const MatchStmt*, bool> matchExhaustive;
    std::unordered_map<const Param*, TypePtr> paramTypes;
    std::unordered_map<const IdentExpr*, std::string> identNames;  // globals use mangled names
    std::unordered_map<const Expr*, const FuncInfo*> funcValues;   // function used as a value
    std::unordered_map<const CallExpr*, BuiltinCall> builtinCalls; // xs.push(v), s.split(",")
    std::unordered_map<const CallExpr*, TypePtr> indirectCalls;    // cb(1, 2)

    std::vector<std::string> includes;
    std::vector<std::string> libraries;

    TypePtr typeOf(const Expr* e) const {
        auto it = exprTypes.find(e);
        return it == exprTypes.end() ? TypePtr() : it->second;
    }
    ConvKind convOf(const Expr* e) const {
        auto it = conversions.find(e);
        return it == conversions.end() ? ConvKind::None : it->second;
    }
    const FuncInfo* funcValueOf(const Expr* e) const {
        auto it = funcValues.find(e);
        return it == funcValues.end() ? nullptr : it->second;
    }
};

// Runs semantic analysis over a fully loaded program.
SemaResult analyzeProgram(const Program& program, Diagnostics& diags,
                          const SemaOptions& options = {});

} // namespace mkod
