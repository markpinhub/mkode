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

struct ModuleInfo;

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
    // MKOD 1.0.5 stage 3(b): payload of a variant with data (`Circle(f64)`).
    std::vector<TypePtr> payloadTypes;
    std::vector<std::string> payloadNames;
    bool hasPayload() const { return !payloadTypes.empty(); }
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
    // MKOD 1.0.5 stage 3(b): true when at least one variant carries data. Such
    // an enum is a tagged block `{tag, slot...}` instead of a plain integer.
    bool hasPayload = false;
    // Number of payload slots of the widest variant (0 for a plain enum).
    int payloadSlots = 0;

    const VariantInfo* findVariant(const std::string& n) const;
};

// MKOD 1.0.5 stage 2: `interface Shape: fn area() -> f64`.
struct FuncInfo;

struct InterfaceMethodInfo {
    std::string name;
    std::vector<TypePtr> params;   // without `self`
    TypePtr ret;
    SourceLoc loc;
};

struct InterfaceInfo {
    std::string name;
    std::string emitName;
    bool isPub = false;
    const Module* module = nullptr;
    const InterfaceDecl* decl = nullptr;
    SourceLoc loc;
    std::vector<InterfaceMethodInfo> methods;
    TypePtr selfType;

    int findMethod(const std::string& n) const;
};

// `impl Shape for Circle`: binds one struct to one interface. The tag is the
// runtime identity of the implementation (dynamic dispatch compares it).
struct ImplInfo {
    const InterfaceInfo* iface = nullptr;
    const StructInfo* type = nullptr;
    const ImplDecl* decl = nullptr;
    int tag = 0;
    std::vector<const FuncInfo*> methods;   // parallel to iface->methods

    const FuncInfo* method(const std::string& n) const;
};

struct ParamInfo {
    std::string name;
    TypePtr type;
    bool isSelf = false;
    SourceLoc loc;
};

// MKOD 1.0.5 stage 5: one value captured by a lambda. Captures are stored in
// the closure environment in declaration order; `name` is the identifier the
// enclosing function knows the variable by (the native backend and the MSVC
// backend both resolve it in the enclosing scope when the closure is built).
struct CaptureInfo {
    std::string name;
    TypePtr type;
};

struct FuncInfo {
    std::string name;
    std::string emitName;      // mangled C++ function name
    bool isExtern = false;
    bool variadic = false;
    bool isPub = false;
    bool isMethod = false;
    // MKOD 1.0.5 stage 1: a generic declaration is a template - it is never
    // emitted itself; every call site gets a monomorphized instance (a cloned
    // FuncDecl with `isGeneric == false` and concrete types).
    bool isGeneric = false;
    // For an instance: type parameter name -> concrete type.
    std::unordered_map<std::string, TypePtr> typeSubst;
    // MKOD 1.0.5 stage 5: a lambda is an anonymous function with an environment.
    // Its captures are captured by value into a heap block, so the closure keeps
    // working after the enclosing function returned.
    bool isLambda = false;
    const StructInfo* owner = nullptr;
    const Module* module = nullptr;
    const ModuleInfo* ownerModule = nullptr;   // MKOD 1.0.5: overload lookup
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
    // MKOD 1.0.5: overloads - functions declared more than once in a module
    // with different parameter types. `funcs` keeps the first declaration so
    // that plain name lookups (candidates, LSP) keep working; a call resolves
    // the best match from this group.
    std::unordered_map<std::string, std::vector<const FuncInfo*>> overloads;
    std::unordered_map<std::string, const StructInfo*> structs;
    std::unordered_map<std::string, const EnumInfo*> enums;
    std::unordered_map<std::string, const InterfaceInfo*> interfaces;   // MKOD 1.0.5 stage 2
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
    enum class Kind { Error, Function, Method, Extern, Range, Array, New, Indirect,
                      InterfaceMethod } kind = Kind::Error;
    const FuncInfo* func = nullptr;
    const StructInfo* structType = nullptr;   // `new T`, method owner
    bool onPointer = false;                   // receiver is `ptr T`
    const InterfaceInfo* iface = nullptr;     // MKOD 1.0.5 stage 2: interface method call
    int slot = 0;                             // method index in the interface
};

struct MemberRef {
    enum class Kind { Field, Method, EnumVariant, Qualified } kind = Kind::Field;
    int fieldIndex = 0;
    std::string emitName;                     // mangled name for enum variants / module members
    const FuncInfo* method = nullptr;
};

// Implicit conversions the backend must materialise.
enum class ConvKind { None = 0, CStr = 1, Data = 2, Str = 3, VoidPtr = 4, BytePtr = 5,
                      Interface = 6 };   // MKOD 1.0.5 stage 2: struct -> interface boxing

// A call of one of the built-in `[T]` / `str` methods (MKOD 1.0 has no
// generics, so collections and strings expose their API as language builtins).
struct BuiltinCall {
    std::string op;          // e.g. "arrayPush", "strSplit"
    TypePtr receiverType;    // type the method was invoked on
};

struct SemaOptions {
    bool requireMain = false;   // build/run need an entry point, `check` does not
    // MKOD 1.0.5 stage 6: `--strict` adds the ownership / borrow checks
    // (MK3060-MK3062, see sema_ownership.cpp). The language stays the same.
    bool strict = false;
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
    std::deque<InterfaceInfo> interfaces;   // MKOD 1.0.5 stage 2
    std::deque<ImplInfo> impls;
};

// MKOD 1.0.5 stage 3(b): a payload-enum constructor, `Shape.Circle(2.0)`.
struct EnumCtorInfo {
    const EnumInfo* info = nullptr;
    int variant = 0;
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
    // MKOD 1.0.5: every function declaration maps to its FuncInfo, so an
    // overloaded name (several declarations of one name in a module) still
    // resolves to the right overload in the backends.
    std::unordered_map<const FuncDecl*, const FuncInfo*> funcByDecl;
    std::unordered_map<const Expr*, const FuncInfo*> funcValues;   // function used as a value
    std::unordered_map<const CallExpr*, BuiltinCall> builtinCalls; // xs.push(v), s.split(",")
    // MKOD 1.0.5 stage 4: `Some(x)` / `None` / `Ok(x)` / `Err(e)` built-in
    // constructors (a `None` is an identifier, the others are calls).
    std::unordered_map<const Expr*, std::string> builtinCtors;
    // MKOD 1.0.5 stage 3(b): `Shape.Circle(2.0)` / `Shape.Point` - the key is
    // the call expression or, for a variant without data, the member expression.
    std::unordered_map<const Expr*, EnumCtorInfo> enumCtors;
    std::unordered_map<const CallExpr*, TypePtr> indirectCalls;    // cb(1, 2)
    // MKOD 1.0.6: `include_text("path")` - the compile-time contents of a text
    // file, emitted by both backends as a pinned string literal.
    std::unordered_map<const Expr*, std::string> includedTexts;
    // MKOD 1.0.6: `move(x)` - the object leaves the binding, so the binding is
    // empty afterwards and the value is not copied.
    std::unordered_set<const CallExpr*> moveCalls;

    // MKOD 1.0.5 stage 5: lambdas. Every lambda expression owns one FuncInfo
    // (compiled like a function with a hidden environment parameter), its
    // capture list, and the index each captured identifier reads.
    std::unordered_map<const LambdaExpr*, const FuncInfo*> lambdaFuncs;
    std::unordered_map<const FuncInfo*, std::vector<CaptureInfo>> lambdaCaptures;
    std::unordered_map<const Expr*, int> captureIndex;   // ident / self -> env slot
    std::vector<const FuncInfo*> lambdaOrder;            // lambdas in creation order
    std::vector<FuncDeclPtr> lambdaDecls;                // keeps FuncInfo::decl alive

    std::vector<std::string> includes;
    std::vector<std::string> libraries;

    // MKOD 1.0.5 stage 2: interfaces and their implementations.
    std::vector<const InterfaceInfo*> interfaces;
    std::vector<const ImplInfo*> impls;

    // Implementation tag for (interface, struct), or 0 when the struct does
    // not implement the interface.
    int implTagOf(const InterfaceInfo* iface, const StructInfo* type) const {
        if (!iface || !type) return 0;
        for (const ImplInfo* impl : impls) {
            if (impl->iface == iface && impl->type == type) return impl->tag;
        }
        return 0;
    }
    // The runtime tag of a struct type (0 when it implements nothing).
    int tagOf(const StructInfo* type) const {
        if (!type) return 0;
        for (const ImplInfo* impl : impls) {
            if (impl->type == type) return impl->tag;
        }
        return 0;
    }
    // Implementations of one interface in declaration order.
    std::vector<const ImplInfo*> implsOf(const InterfaceInfo* iface) const {
        std::vector<const ImplInfo*> out;
        for (const ImplInfo* impl : impls) {
            if (impl->iface == iface) out.push_back(impl);
        }
        return out;
    }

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
