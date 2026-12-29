// types.cpp - MKOD type representation (MarkK 1.0)
#include "types.hpp"

#include <unordered_map>

namespace mkod {

const char* typeKindName(TypeKind k) {
    switch (k) {
        case TypeKind::Error: return "error";
        case TypeKind::Unknown: return "unknown";
        case TypeKind::Void: return "void";
        case TypeKind::Bool: return "bool";
        case TypeKind::Char: return "char";
        case TypeKind::Int: return "int";
        case TypeKind::Uint: return "uint";
        case TypeKind::Float: return "float";
        case TypeKind::String: return "str";
        case TypeKind::Pointer: return "ptr";
        case TypeKind::Reference: return "ref";
        case TypeKind::Array: return "array";
        case TypeKind::Struct: return "struct";
        case TypeKind::Enum: return "enum";
        case TypeKind::Null: return "null";
        case TypeKind::Range: return "range";
        case TypeKind::Function: return "fn";
        case TypeKind::TypeParam: return "type parameter";
        case TypeKind::Interface: return "interface";
        case TypeKind::Option: return "Option";
        case TypeKind::Result: return "Result";
        case TypeKind::Box: return "Box";
        case TypeKind::Rc: return "Rc";
        case TypeKind::Weak: return "Weak";
    }
    return "unknown";
}

namespace {

TypePtr primitive(TypeKind kind) {
    auto t = std::make_shared<Type>();
    t->kind = kind;
    return t;
}

TypePtr sized(TypeKind kind, int bits, bool isSigned) {
    auto t = std::make_shared<Type>();
    t->kind = kind;
    t->bits = bits;
    t->isSigned = isSigned;
    return t;
}

TypePtr wrapper(TypeKind kind, const TypePtr& inner) {
    auto t = std::make_shared<Type>();
    t->kind = kind;
    t->elem = inner;
    return t;
}

}  // namespace

TypePtr makeErrorType() { return primitive(TypeKind::Error); }
TypePtr makeUnknownType() { return primitive(TypeKind::Unknown); }
TypePtr makeVoidType() { return primitive(TypeKind::Void); }
TypePtr makeBoolType() { return primitive(TypeKind::Bool); }
TypePtr makeCharType() { return primitive(TypeKind::Char); }
TypePtr makeIntType(int bits, bool isSigned) {
    return sized(isSigned ? TypeKind::Int : TypeKind::Uint, bits, isSigned);
}
TypePtr makeFloatType(int bits) { return sized(TypeKind::Float, bits, true); }
TypePtr makeStringType() { return primitive(TypeKind::String); }
TypePtr makePointerType(const TypePtr& inner) { return wrapper(TypeKind::Pointer, inner); }
TypePtr makeReferenceType(const TypePtr& inner) { return wrapper(TypeKind::Reference, inner); }
TypePtr makeRangeType(const TypePtr& elem) { return wrapper(TypeKind::Range, elem); }

TypePtr makeArrayType(const TypePtr& elem, long long size) {
    auto t = wrapper(TypeKind::Array, elem);
    t->arraySize = size;
    return t;
}

TypePtr makeStructType(const std::string& name, const std::string& emitName, const void* decl) {
    auto t = primitive(TypeKind::Struct);
    t->name = name;
    t->emitName = emitName;
    t->decl = decl;
    return t;
}

TypePtr makeEnumType(const std::string& name, const std::string& emitName, const void* decl) {
    auto t = primitive(TypeKind::Enum);
    t->name = name;
    t->emitName = emitName;
    t->decl = decl;
    return t;
}

TypePtr makeNullType() { return primitive(TypeKind::Null); }

TypePtr makeFunctionType(const std::vector<TypePtr>& params, const TypePtr& ret) {
    auto t = primitive(TypeKind::Function);
    t->fnParams = params;
    t->fnRet = ret ? ret : makeVoidType();
    return t;
}

// MKOD 1.0.5 stage 1: a generic type parameter (`T`). Only a generic declaration
// sees one; every call site is monomorphized into an ordinary function with
// concrete types, so a TypeParam never reaches a backend.
TypePtr makeTypeParamType(const std::string& name) {
    auto t = primitive(TypeKind::TypeParam);
    t->name = name;
    return t;
}

// MKOD 1.0.5 stage 2: an interface type. A value is a two-word fat value
// {data pointer, implementation tag} in both backends.
TypePtr makeInterfaceType(const std::string& name, const std::string& emitName, const void* decl) {
    auto t = primitive(TypeKind::Interface);
    t->name = name;
    t->emitName = emitName;
    t->decl = decl;
    return t;
}

// MKOD 1.0.5 stage 4: `Option<T>` ({has, value}) and `Result<T, E>`
// ({ok, value, error}). The C++ backend spells them mkod::Option<T> /
// mkod::Result<T, E>; the native backend builds a heap block of 8-byte slots.
TypePtr makeOptionType(const TypePtr& inner) {
    auto t = wrapper(TypeKind::Option, inner);
    return t;
}

TypePtr makeResultType(const TypePtr& okType, const TypePtr& errType) {
    auto t = wrapper(TypeKind::Result, okType);
    t->elem2 = errType;
    return t;
}

// MKOD 1.0.6 stage 3: `Box<T>` (a one-slot heap block), `Rc<T>` (a reference
// counted control block) and `Weak<T>` (a non-owning handle to an `Rc<T>`).
TypePtr makeBoxType(const TypePtr& inner) { return wrapper(TypeKind::Box, inner); }
TypePtr makeRcType(const TypePtr& inner) { return wrapper(TypeKind::Rc, inner); }
TypePtr makeWeakType(const TypePtr& inner) { return wrapper(TypeKind::Weak, inner); }

bool isIntegerType(const TypePtr& t) { return t && (t->kind == TypeKind::Int || t->kind == TypeKind::Uint); }
bool isFloatType(const TypePtr& t) { return t && t->kind == TypeKind::Float; }
bool isNumericType(const TypePtr& t) { return isIntegerType(t) || isFloatType(t); }
bool isBoolType(const TypePtr& t) { return t && t->kind == TypeKind::Bool; }
bool isStringType(const TypePtr& t) { return t && t->kind == TypeKind::String; }
bool isPointerType(const TypePtr& t) { return t && (t->kind == TypeKind::Pointer || t->kind == TypeKind::Reference); }
bool isArrayType(const TypePtr& t) { return t && t->kind == TypeKind::Array; }
bool isStructType(const TypePtr& t) { return t && t->kind == TypeKind::Struct; }
bool isEnumType(const TypePtr& t) { return t && t->kind == TypeKind::Enum; }
bool isErrorType(const TypePtr& t) { return !t || t->kind == TypeKind::Error; }
bool isVoidType(const TypePtr& t) { return t && t->kind == TypeKind::Void; }
bool isFunctionType(const TypePtr& t) { return t && t->kind == TypeKind::Function; }
bool isOptionType(const TypePtr& t) { return t && t->kind == TypeKind::Option; }
bool isResultType(const TypePtr& t) { return t && t->kind == TypeKind::Result; }
bool isBoxType(const TypePtr& t) { return t && t->kind == TypeKind::Box; }
bool isRcType(const TypePtr& t) { return t && t->kind == TypeKind::Rc; }
bool isWeakType(const TypePtr& t) { return t && t->kind == TypeKind::Weak; }
bool isUntypedPointer(const TypePtr& t) {
    return t && t->kind == TypeKind::Pointer && !t->elem;
}

bool sameType(const TypePtr& a, const TypePtr& b) {
    if (!a || !b) return false;
    if (a->kind != b->kind) {
        // `null` unifies with any pointer type and with function values.
        if (a->kind == TypeKind::Null && (isPointerType(b) || isFunctionType(b))) return true;
        if (b->kind == TypeKind::Null && (isPointerType(a) || isFunctionType(a))) return true;
        return false;
    }
    switch (a->kind) {
        case TypeKind::Int:
        case TypeKind::Uint:
        case TypeKind::Float:
            return a->bits == b->bits && a->isSigned == b->isSigned;
        case TypeKind::Pointer:
        case TypeKind::Reference:
        case TypeKind::Range:
            if (!a->elem || !b->elem) return !a->elem && !b->elem;   // `ptr` == `ptr`
            return sameType(a->elem, b->elem);
        case TypeKind::Function: {
            if (a->fnParams.size() != b->fnParams.size()) return false;
            for (size_t i = 0; i < a->fnParams.size(); ++i) {
                if (!sameType(a->fnParams[i], b->fnParams[i])) return false;
            }
            return sameType(a->fnRet, b->fnRet);
        }
        case TypeKind::Array:
            return a->arraySize == b->arraySize && sameType(a->elem, b->elem);
        case TypeKind::Option:
            return sameType(a->elem, b->elem);
        case TypeKind::Result:
            return sameType(a->elem, b->elem) && sameType(a->elem2, b->elem2);
        case TypeKind::Box:
        case TypeKind::Rc:
        case TypeKind::Weak:
            return sameType(a->elem, b->elem);
        case TypeKind::Struct:
        case TypeKind::Enum:
            if (a->decl && b->decl) return a->decl == b->decl;
            return a->name == b->name;
        case TypeKind::Interface:
            if (a->decl && b->decl) return a->decl == b->decl;
            return a->name == b->name;
        case TypeKind::TypeParam:
            return a->name == b->name;
        default:
            return true;
    }
}

std::string typeToString(const TypePtr& t) {
    if (!t) return "void";
    switch (t->kind) {
        case TypeKind::Error: return "<error>";
        case TypeKind::Unknown: return "<unknown>";
        case TypeKind::Void: return "void";
        case TypeKind::Bool: return "bool";
        case TypeKind::Char: return "char";
        case TypeKind::Int:
        case TypeKind::Uint: {
            std::string sign = t->kind == TypeKind::Int ? "i" : "u";
            return sign + std::to_string(t->bits);
        }
        case TypeKind::Float: return "f" + std::to_string(t->bits);
        case TypeKind::String: return "str";
        case TypeKind::Pointer:
            return t->elem ? ("ptr " + typeToString(t->elem)) : std::string("ptr");
        case TypeKind::Reference: return "ref " + typeToString(t->elem);
        case TypeKind::Array:
            if (t->arraySize < 0) return "[" + typeToString(t->elem) + "]";
            return "[" + typeToString(t->elem) + "; " + std::to_string(t->arraySize) + "]";
        case TypeKind::Struct:
        case TypeKind::Enum:
            return t->name.empty() ? std::string(typeKindName(t->kind)) : t->name;
        case TypeKind::Null: return "null";
        case TypeKind::Range: return "range " + typeToString(t->elem);
        case TypeKind::TypeParam: return t->name.empty() ? std::string("T") : t->name;
        case TypeKind::Interface: return t->name.empty() ? std::string("interface") : t->name;
        case TypeKind::Option: return "Option<" + typeToString(t->elem) + ">";
        case TypeKind::Result:
            return "Result<" + typeToString(t->elem) + ", " + typeToString(t->elem2) + ">";
        case TypeKind::Box: return "Box<" + typeToString(t->elem) + ">";
        case TypeKind::Rc: return "Rc<" + typeToString(t->elem) + ">";
        case TypeKind::Weak: return "Weak<" + typeToString(t->elem) + ">";
        case TypeKind::Function: {
            std::string out = "fn(";
            for (size_t i = 0; i < t->fnParams.size(); ++i) {
                if (i) out += ", ";
                out += typeToString(t->fnParams[i]);
            }
            out += ") -> " + typeToString(t->fnRet);
            return out;
        }
    }
    return "?";
}

bool isBuiltinTypeName(const std::string& name, TypePtr& out) {
    static const std::unordered_map<std::string, TypePtr> builtins = [] {
        std::unordered_map<std::string, TypePtr> m;
        m["void"] = makeVoidType();
        m["bool"] = makeBoolType();
        m["char"] = makeCharType();
        m["byte"] = makeIntType(8, false);
        m["i8"] = makeIntType(8, true);
        m["i16"] = makeIntType(16, true);
        m["i32"] = makeIntType(32, true);
        m["i64"] = makeIntType(64, true);
        m["int"] = makeIntType(32, true);
        m["isize"] = makeIntType(64, true);
        m["u8"] = makeIntType(8, false);
        m["u16"] = makeIntType(16, false);
        m["u32"] = makeIntType(32, false);
        m["u64"] = makeIntType(64, false);
        m["uint"] = makeIntType(32, false);
        m["usize"] = makeIntType(64, false);
        m["f32"] = makeFloatType(32);
        m["float"] = makeFloatType(32);
        m["f64"] = makeFloatType(64);
        m["double"] = makeFloatType(64);
        m["str"] = makeStringType();
        m["string"] = makeStringType();
        return m;
    }();
    auto it = builtins.find(name);
    if (it == builtins.end()) return false;
    out = it->second;
    return true;
}

}  // namespace mkod
