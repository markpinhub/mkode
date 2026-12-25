// sema_builtins.cpp - built-in methods of `[T]` and `str` (MarkK 1.0)
//
// MKOD 1.0 has no generics, so the container and string APIs are part of the
// language instead of the standard library: `xs.push(v)`, `s.split(",")`,
// `len(xs)`, ... . The analyzer types those calls here and the C++ backend
// lowers them onto the helpers in <mkod/runtime.hpp>.
#include "analyzer.hpp"

namespace mkod {

namespace {

std::string arrayHint() {
    return "Arrays support: len, push, pop, first, last, clear, insert, remove_at, "
           "contains, index_of, reverse, sort, slice, copy, resize, join (on [str]).";
}

std::string stringHint() {
    return "str supports: len, substr, find, find_from, contains, starts_with, ends_with, "
           "replace, trim, upper, lower, repeat, char_at, split, lines, is_int, is_float, "
           "to_i32, to_i64, to_f32, to_f64.";
}

// MKOD 1.0.3: "did you mean ..." for built-in method names.
std::vector<std::string> arrayMethodNames() {
    return {"len", "push", "pop", "first", "last", "clear", "insert", "remove_at",
            "contains", "index_of", "reverse", "sort", "slice", "copy", "resize", "join"};
}

std::vector<std::string> stringMethodNames() {
    return {"len", "substr", "find", "find_from", "contains", "starts_with", "ends_with",
            "replace", "trim", "upper", "lower", "repeat", "char_at", "split", "lines",
            "is_int", "is_float", "to_i32", "to_i64", "to_f32", "to_f64"};
}

std::string builtinMethodHint(const std::string& name, const std::vector<std::string>& names,
                              const std::string& fallback) {
    const std::string suggestion = suggestionHint(name, names);
    return suggestion.empty() ? fallback : suggestion + " " + fallback;
}

}  // namespace

// Mutating array methods need a `var` binding: `let xs = [1]` compiles to a
// `const std::vector`, so `xs.push(2)` would not be expressible in C++.
bool Analyzer::requireMutableArray(const ExprPtr& receiver, const std::string& method) {
    if (!receiver || receiver->kind != ExprKind::Ident) return true;
    const std::string& name = std::static_pointer_cast<IdentExpr>(receiver)->name;
    Symbol sym;
    if (lookup(name, sym) && sym.kind == Symbol::Kind::Variable && !sym.mutableBinding) {
        error(receiver->loc, "MK3005",
              "'" + name + "' is immutable, but '" + method + "()' modifies the array.",
              "Declare it with 'var " + name + " = ...' to allow mutation.");
        return false;
    }
    return true;
}

TypePtr Analyzer::checkBuiltinMethod(const std::shared_ptr<CallExpr>& c,
                                     const std::shared_ptr<MemberExpr>& callee,
                                     const TypePtr& baseType) {
    const std::string& name = callee->name;
    const size_t given = c->args.size();
    const TypePtr i32Type = makeIntType(32, true);

    auto fail = [&](const std::string& message, const std::string& hint) -> TypePtr {
        error(callee->loc, "MK3018", message, hint);
        for (const ExprPtr& a : c->args) checkExpr(a);
        return makeErrorType();
    };
    auto arity = [&](size_t want) { return given == want; };
    auto convert = [&](size_t index, const TypePtr& to) {
        requireConvertible(c->args[index], to,
                           "argument " + std::to_string(index + 1) + " of '" + name + "()'",
                           "MK3012");
    };
    auto finish = [&](const char* op, const TypePtr& ret) -> TypePtr {
        BuiltinCall call;
        call.op = op;
        call.receiverType = baseType;
        result_.builtinCalls[c.get()] = call;
        return ret;
    };

    // -----------------------------------------------------------------------
    // [T]
    // -----------------------------------------------------------------------
    if (isArrayType(baseType)) {
        const TypePtr elem = baseType->elem;
        const std::string where = "[" + typeToString(elem) + "]";
        if (name == "len") {
            if (!arity(0)) return fail("'" + where + ".len()' takes no arguments.", arrayHint());
            return finish("rtLen", i32Type);
        }
        if (name == "push") {
            if (!arity(1)) return fail("'" + where + ".push(value)' takes one argument.", arrayHint());
            requireMutableArray(callee->base, name);
            convert(0, elem);
            return finish("arrayPush", makeVoidType());
        }
        if (name == "pop") {
            if (!arity(0)) return fail("'" + where + ".pop()' takes no arguments.", arrayHint());
            requireMutableArray(callee->base, name);
            return finish("arrayPop", elem);
        }
        if (name == "first" || name == "last") {
            if (!arity(0))
                return fail("'" + where + "." + name + "()' takes no arguments.", arrayHint());
            return finish(name == "first" ? "arrayFirst" : "arrayLast", elem);
        }
        if (name == "clear") {
            if (!arity(0)) return fail("'" + where + ".clear()' takes no arguments.", arrayHint());
            requireMutableArray(callee->base, name);
            return finish("arrayClear", makeVoidType());
        }
        if (name == "insert") {
            if (!arity(2))
                return fail("'" + where + ".insert(index, value)' takes two arguments.", arrayHint());
            requireMutableArray(callee->base, name);
            convert(0, i32Type);
            convert(1, elem);
            return finish("arrayInsert", makeVoidType());
        }
        if (name == "remove_at") {
            if (!arity(1))
                return fail("'" + where + ".remove_at(index)' takes one argument.", arrayHint());
            requireMutableArray(callee->base, name);
            convert(0, i32Type);
            return finish("arrayRemoveAt", elem);
        }
        if (name == "contains") {
            if (!arity(1))
                return fail("'" + where + ".contains(value)' takes one argument.", arrayHint());
            convert(0, elem);
            return finish("arrayContains", makeBoolType());
        }
        if (name == "index_of") {
            if (!arity(1))
                return fail("'" + where + ".index_of(value)' takes one argument.", arrayHint());
            convert(0, elem);
            return finish("arrayIndexOf", i32Type);
        }
        if (name == "reverse") {
            if (!arity(0)) return fail("'" + where + ".reverse()' takes no arguments.", arrayHint());
            requireMutableArray(callee->base, name);
            return finish("arrayReverse", makeVoidType());
        }
        if (name == "sort") {
            if (!arity(0)) return fail("'" + where + ".sort()' takes no arguments.", arrayHint());
            if (!isNumericType(elem) && !isStringType(elem) &&
                !(elem && elem->kind == TypeKind::Char)) {
                return fail(
                    "'" + where + ".sort()' requires a numeric, char or str element type.",
                    arrayHint());
            }
            requireMutableArray(callee->base, name);
            return finish("arraySort", makeVoidType());
        }
        if (name == "slice") {
            if (!arity(2))
                return fail("'" + where + ".slice(from, to)' takes two arguments.", arrayHint());
            convert(0, i32Type);
            convert(1, i32Type);
            return finish("arraySlice", makeArrayType(elem, -1));
        }
        if (name == "copy") {
            if (!arity(0)) return fail("'" + where + ".copy()' takes no arguments.", arrayHint());
            return finish("arrayCopy", makeArrayType(elem, -1));
        }
        if (name == "resize") {
            if (!arity(2))
                return fail("'" + where + ".resize(count, value)' takes two arguments.", arrayHint());
            requireMutableArray(callee->base, name);
            convert(0, i32Type);
            convert(1, elem);
            return finish("arrayResize", makeVoidType());
        }
        if (name == "join") {
            if (!arity(1))
                return fail("'" + where + ".join(separator)' takes one argument.", arrayHint());
            if (!isStringType(elem)) {
                return fail("'" + where + ".join()' is only available for '[str]'.", arrayHint());
            }
            convert(0, makeStringType());
            return finish("arrayJoin", makeStringType());
        }
        return fail("Type '" + where + "' has no method '" + name + "'.",
                    builtinMethodHint(name, arrayMethodNames(), arrayHint()));
    }

// -----------------------------------------------------------------------
    // str
    // -----------------------------------------------------------------------
    if (isStringType(baseType)) {
        const TypePtr strType = makeStringType();
        auto text = [&](size_t index) { convert(index, strType); };
        if (name == "len") {
            if (!arity(0)) return fail("'str.len()' takes no arguments.", stringHint());
            return finish("strLen", i32Type);
        }
        if (name == "substr") {
            if (!arity(2)) return fail("'str.substr(start, count)' takes two arguments.", stringHint());
            convert(0, i32Type);
            convert(1, i32Type);
            return finish("strSub", strType);
        }
        if (name == "find") {
            if (!arity(1)) return fail("'str.find(needle)' takes one argument.", stringHint());
            text(0);
            return finish("strFind", i32Type);
        }
        if (name == "find_from") {
            if (!arity(2))
                return fail("'str.find_from(needle, start)' takes two arguments.", stringHint());
            text(0);
            convert(1, i32Type);
            return finish("strFindFrom", i32Type);
        }
        if (name == "contains") {
            if (!arity(1)) return fail("'str.contains(needle)' takes one argument.", stringHint());
            text(0);
            return finish("strContains", makeBoolType());
        }
        if (name == "starts_with") {
            if (!arity(1)) return fail("'str.starts_with(prefix)' takes one argument.", stringHint());
            text(0);
            return finish("strStartsWith", makeBoolType());
        }
        if (name == "ends_with") {
            if (!arity(1)) return fail("'str.ends_with(suffix)' takes one argument.", stringHint());
            text(0);
            return finish("strEndsWith", makeBoolType());
        }
        if (name == "replace") {
            if (!arity(2)) return fail("'str.replace(from, to)' takes two arguments.", stringHint());
            text(0);
            text(1);
            return finish("strReplace", strType);
        }
        if (name == "trim") {
            if (!arity(0)) return fail("'str.trim()' takes no arguments.", stringHint());
            return finish("strTrim", strType);
        }
        if (name == "upper" || name == "lower") {
            if (!arity(0)) return fail("'str." + name + "()' takes no arguments.", stringHint());
            return finish(name == "upper" ? "strUpper" : "strLower", strType);
        }
        if (name == "repeat") {
            if (!arity(1)) return fail("'str.repeat(count)' takes one argument.", stringHint());
            convert(0, i32Type);
            return finish("strRepeat", strType);
        }
        if (name == "char_at") {
            if (!arity(1)) return fail("'str.char_at(index)' takes one argument.", stringHint());
            convert(0, i32Type);
            return finish("strCharAt", makeCharType());
        }
        if (name == "split") {
            if (!arity(1)) return fail("'str.split(separator)' takes one argument.", stringHint());
            text(0);
            return finish("strSplit", makeArrayType(strType, -1));
        }
        if (name == "lines") {
            if (!arity(0)) return fail("'str.lines()' takes no arguments.", stringHint());
            return finish("strLines", makeArrayType(strType, -1));
        }
        if (name == "is_int") {
            if (!arity(0)) return fail("'str.is_int()' takes no arguments.", stringHint());
            return finish("strIsInt", makeBoolType());
        }
        if (name == "is_float") {
            if (!arity(0)) return fail("'str.is_float()' takes no arguments.", stringHint());
            return finish("strIsFloat", makeBoolType());
        }
        if (name == "to_i32") {
            if (!arity(0)) return fail("'str.to_i32()' takes no arguments.", stringHint());
            return finish("strToI32", i32Type);
        }
        if (name == "to_i64") {
            if (!arity(0)) return fail("'str.to_i64()' takes no arguments.", stringHint());
            return finish("strToI64", makeIntType(64, true));
        }
        if (name == "to_f32") {
            if (!arity(0)) return fail("'str.to_f32()' takes no arguments.", stringHint());
            return finish("strToF32", makeFloatType(32));
        }
        if (name == "to_f64") {
            if (!arity(0)) return fail("'str.to_f64()' takes no arguments.", stringHint());
            return finish("strToF64", makeFloatType(64));
        }
        return fail("Type 'str' has no method '" + name + "'.",
                    builtinMethodHint(name, stringMethodNames(), stringHint()));
    }

    error(callee->loc, "MK3018",
          "Type '" + typeToString(baseType) + "' has no method '" + name + "'.");
    for (const ExprPtr& a : c->args) checkExpr(a);
    return makeErrorType();
}

}  // namespace mkod