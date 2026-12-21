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
