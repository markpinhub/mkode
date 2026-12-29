// types.hpp - MKOD type representation (MarkK 1.0)
//
// Semantic analysis lowers the syntactic TypeExpr nodes of the parser into
// canonical Type objects. The code generator and the type checker both work on
// these objects; `emitName` carries the mangled C++ spelling for user types so
// the backend can print them verbatim.
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace mkod {

enum class TypeKind {
    Error,      // produced after a diagnostic; suppresses cascades
    Unknown,    // not yet inferred
    Void,
    Bool,
    Char,
    Int,
    Uint,
    Float,
    String,
    Pointer,
    Reference,
    Array,
    Struct,
    Enum,
    Null,
    Range,
    Function,   // `fn(a: i32) -> i32` - a first class function value
    TypeParam,  // MKOD 1.0.5 stage 1: generic type parameter (`T` inside a generic declaration)
    Interface,  // MKOD 1.0.5 stage 2: `interface Shape` - a fat {data, tag} value
    Option,     // MKOD 1.0.5 stage 4: `Option<T>` - {has, value}
    Result,     // MKOD 1.0.5 stage 4: `Result<T, E>` - {ok, value, error}
    // MKOD 1.0.6 stage 3: the heap containers.
    Box,        // `Box<T>`  - one owned value on the heap
    Rc,         // `Rc<T>`   - a reference counted, shared value
    Weak,       // `Weak<T>` - a non-owning handle to an `Rc<T>`
};

struct Type;
using TypePtr = std::shared_ptr<Type>;

struct Type {
    TypeKind kind = TypeKind::Unknown;
    int bits = 0;                 // width of Int / Uint / Float
    bool isSigned = true;         // for Int / Uint
    std::string name;             // source-level name (struct / enum)
    std::string emitName;         // mangled C++ name (struct / enum)
    const void* decl = nullptr;   // identity of StructInfo / EnumInfo
    TypePtr elem;                 // element of Pointer / Reference / Array / Range
    TypePtr elem2;                // MKOD 1.0.5 stage 4: the error type of `Result<T, E>`
    long long arraySize = -1;     // -1 => dynamic array
    // Function types: `fn(a: i32, b: str) -> bool`.
    TypePtr fnRet;                // null => void
    std::vector<TypePtr> fnParams;
};

const char* typeKindName(TypeKind k);

TypePtr makeErrorType();
TypePtr makeUnknownType();
TypePtr makeVoidType();
TypePtr makeBoolType();
TypePtr makeCharType();
TypePtr makeIntType(int bits, bool isSigned);
TypePtr makeFloatType(int bits);
TypePtr makeStringType();
TypePtr makePointerType(const TypePtr& inner);
TypePtr makeReferenceType(const TypePtr& inner);
TypePtr makeArrayType(const TypePtr& elem, long long size);
TypePtr makeStructType(const std::string& name, const std::string& emitName, const void* decl);
TypePtr makeEnumType(const std::string& name, const std::string& emitName, const void* decl);
TypePtr makeNullType();
TypePtr makeRangeType(const TypePtr& elem);
TypePtr makeFunctionType(const std::vector<TypePtr>& params, const TypePtr& ret);
// MKOD 1.0.5 stage 1: a generic type parameter used as a type (`T`).
TypePtr makeTypeParamType(const std::string& name);
// MKOD 1.0.5 stage 2: an interface type (`Shape`).
TypePtr makeInterfaceType(const std::string& name, const std::string& emitName, const void* decl);
// MKOD 1.0.5 stage 4: `Option<T>` and `Result<T, E>`. Both are built-in generic
// value types: an Option is a {has, value} pair, a Result a {ok, value, error}
// triple, in both backends.
TypePtr makeOptionType(const TypePtr& inner);
TypePtr makeResultType(const TypePtr& okType, const TypePtr& errType);
// MKOD 1.0.6 stage 3: `Box<T>`, `Rc<T>` and `Weak<T>`. A Box is a one-slot heap
// block, an Rc a reference counted control block and a Weak a non-owning handle
// to the same control block.
TypePtr makeBoxType(const TypePtr& inner);
TypePtr makeRcType(const TypePtr& inner);
TypePtr makeWeakType(const TypePtr& inner);

bool isIntegerType(const TypePtr& t);
bool isFloatType(const TypePtr& t);
bool isNumericType(const TypePtr& t);
bool isBoolType(const TypePtr& t);
bool isStringType(const TypePtr& t);
bool isPointerType(const TypePtr& t);
bool isArrayType(const TypePtr& t);
bool isStructType(const TypePtr& t);
bool isEnumType(const TypePtr& t);
bool isErrorType(const TypePtr& t);
bool isVoidType(const TypePtr& t);
bool isFunctionType(const TypePtr& t);
bool isOptionType(const TypePtr& t);
bool isResultType(const TypePtr& t);
bool isBoxType(const TypePtr& t);
bool isRcType(const TypePtr& t);
bool isWeakType(const TypePtr& t);

// True for the untyped `ptr` (C++ `void*`), which is how MKOD spells opaque
// handles coming from the Windows API, Vulkan, Direct3D, ... .
bool isUntypedPointer(const TypePtr& t);

// Structural equality (ignores emitName and source names).
bool sameType(const TypePtr& a, const TypePtr& b);

// Human readable spelling, used in diagnostics ("expected i32, found f64").
std::string typeToString(const TypePtr& t);

// Resolves a built-in type name such as i32 / f64 / str / bool. Returns false
// for user-defined names.
bool isBuiltinTypeName(const std::string& name, TypePtr& out);

} // namespace mkod
