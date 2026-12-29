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
    // MKOD 1.0.5 stage 4: Option<T> / Result<T, E>
    // -----------------------------------------------------------------------
    if (isOptionType(baseType)) {
        const TypePtr inner = baseType->elem;
        const std::string where = "Option<" + typeToString(inner) + ">";
        const std::string hint =
            "Option supports: is_some, is_none, unwrap, unwrap_or (plus 'expr?').";
        if (name == "is_some" || name == "is_none") {
            if (!arity(0))
                return fail("'" + where + "." + name + "()' takes no arguments.", hint);
            return finish(name == "is_some" ? "optIsSome" : "optIsNone", makeBoolType());
        }
        if (name == "unwrap") {
            if (!arity(0)) return fail("'" + where + ".unwrap()' takes no arguments.", hint);
            return finish("optUnwrap", inner);
        }
        if (name == "unwrap_or") {
            if (!arity(1))
                return fail("'" + where + ".unwrap_or(value)' takes one argument.", hint);
            convert(0, inner);
            return finish("optUnwrapOr", inner);
        }
        return fail("'" + where + "' has no method '" + name + "'.", hint);
    }
    if (isResultType(baseType)) {
        const TypePtr inner = baseType->elem;
        const TypePtr errType = baseType->elem2;
        const std::string where =
            "Result<" + typeToString(inner) + ", " + typeToString(errType) + ">";
        const std::string hint =
            "Result supports: is_ok, is_err, unwrap, unwrap_err, unwrap_or (plus 'expr?').";
        if (name == "is_ok" || name == "is_err") {
            if (!arity(0))
                return fail("'" + where + "." + name + "()' takes no arguments.", hint);
            return finish(name == "is_ok" ? "resIsOk" : "resIsErr", makeBoolType());
        }
        if (name == "unwrap") {
            if (!arity(0)) return fail("'" + where + ".unwrap()' takes no arguments.", hint);
            return finish("resUnwrap", inner);
        }
        if (name == "unwrap_err") {
            if (!arity(0)) return fail("'" + where + ".unwrap_err()' takes no arguments.", hint);
            return finish("resUnwrapErr", errType);
        }
        if (name == "unwrap_or") {
            if (!arity(1))
                return fail("'" + where + ".unwrap_or(value)' takes one argument.", hint);
            convert(0, inner);
            return finish("resUnwrapOr", inner);
        }
        return fail("'" + where + "' has no method '" + name + "'.", hint);
    }

    // -----------------------------------------------------------------------
    // MKOD 1.0.6 stage 3: Box<T> / Rc<T> / Weak<T>
    // -----------------------------------------------------------------------
    if (isBoxType(baseType)) {
        const TypePtr inner = baseType->elem;
        const std::string where = "Box<" + typeToString(inner) + ">";
        const std::string hint = "Box supports: get, set.";
        if (name == "get") {
            if (!arity(0)) return fail("'" + where + ".get()' takes no arguments.", hint);
            return finish("boxGet", inner);
        }
        if (name == "set") {
            if (!arity(1))
                return fail("'" + where + ".set(value)' takes one argument.", hint);
            convert(0, inner);
            return finish("boxSet", makeVoidType());
        }
        return fail("'" + where + "' has no method '" + name + "'.", hint);
    }
    if (isRcType(baseType)) {
        const TypePtr inner = baseType->elem;
        const std::string where = "Rc<" + typeToString(inner) + ">";
        const std::string hint =
            "Rc supports: get, set, clone, downgrade, strong_count, weak_count.";
        if (name == "get") {
            if (!arity(0)) return fail("'" + where + ".get()' takes no arguments.", hint);
            return finish("rcGet", inner);
        }
        if (name == "set") {
            if (!arity(1))
                return fail("'" + where + ".set(value)' takes one argument.", hint);
            convert(0, inner);
            return finish("rcSet", makeVoidType());
        }
        if (name == "clone") {
            if (!arity(0)) return fail("'" + where + ".clone()' takes no arguments.", hint);
            return finish("rcClone", makeRcType(inner));
        }
        if (name == "downgrade") {
            if (!arity(0))
                return fail("'" + where + ".downgrade()' takes no arguments.", hint);
            return finish("rcDowngrade", makeWeakType(inner));
        }
        if (name == "strong_count") {
            if (!arity(0))
                return fail("'" + where + ".strong_count()' takes no arguments.", hint);
            return finish("rcStrongCount", i32Type);
        }
        if (name == "weak_count") {
            if (!arity(0))
                return fail("'" + where + ".weak_count()' takes no arguments.", hint);
            return finish("rcWeakCount", i32Type);
        }
        return fail("'" + where + "' has no method '" + name + "'.", hint);
    }
    if (isWeakType(baseType)) {
        const TypePtr inner = baseType->elem;
        const std::string where = "Weak<" + typeToString(inner) + ">";
        const std::string hint = "Weak supports: upgrade, strong_count, weak_count.";
        if (name == "upgrade") {
            if (!arity(0)) return fail("'" + where + ".upgrade()' takes no arguments.", hint);
            return finish("weakUpgrade", makeOptionType(makeRcType(inner)));
        }
        if (name == "strong_count") {
            if (!arity(0))
                return fail("'" + where + ".strong_count()' takes no arguments.", hint);
            return finish("weakStrongCount", i32Type);
        }
        if (name == "weak_count") {
            if (!arity(0))
                return fail("'" + where + ".weak_count()' takes no arguments.", hint);
            return finish("weakWeakCount", i32Type);
        }
        return fail("'" + where + "' has no method '" + name + "'.", hint);
    }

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

// ---------------------------------------------------------------------------
// MKOD 1.0.5 stage 4: `Some(x)` / `None` / `Ok(x)` / `Err(e)`.
//
// `Some` and `Ok` learn their payload type from the argument. `None`, `Ok`
// and `Err` also leave one side open (Option<T> with T unknown, Result<T, E>
// with one of them unknown); the context supplies it (see conversion() in
// sema_check.cpp, which fills the open side from the expected type).
// ---------------------------------------------------------------------------
TypePtr Analyzer::checkBuiltinCtor(const std::shared_ptr<CallExpr>& c, const std::string& name) {
    auto fail = [&](const std::string& message, const std::string& hint) -> TypePtr {
        error(c->loc, "MK3011", message, hint);
        for (const ExprPtr& a : c->args) checkExpr(a);
        return makeErrorType();
    };
    if (name == "None") {
        if (!c->args.empty())
            return fail("'None' takes no arguments.", "Write 'None' without parentheses.");
        result_.builtinCtors[c.get()] = "optNone";
        return makeOptionType(makeUnknownType());
    }
    if (name == "Some") {
        if (c->args.size() != 1)
            return fail("'Some(value)' takes exactly one argument.", "Write 'Some(42)'.");
        TypePtr inner = checkExpr(c->args[0]);
        result_.builtinCtors[c.get()] = "optSome";
        return makeOptionType(inner ? inner : makeErrorType());
    }
    if (name == "Ok") {
        if (c->args.size() != 1)
            return fail("'Ok(value)' takes exactly one argument.", "Write 'Ok(42)'.");
        TypePtr inner = checkExpr(c->args[0]);
        result_.builtinCtors[c.get()] = "resOk";
        return makeResultType(inner ? inner : makeErrorType(), makeUnknownType());
    }
    if (name == "Err") {
        if (c->args.size() != 1)
            return fail("'Err(error)' takes exactly one argument.", "Write 'Err(\"failed\")'.");
        TypePtr inner = checkExpr(c->args[0]);
        result_.builtinCtors[c.get()] = "resErr";
        return makeResultType(makeUnknownType(), inner ? inner : makeErrorType());
    }
    // MKOD 1.0.6 stage 3: `Box(value)` puts a value on the heap, `Rc(value)`
    // puts it behind a reference counted handle.
    if (name == "Box") {
        if (c->args.size() != 1)
            return fail("'Box(value)' takes exactly one argument.", "Write 'Box(42)'.");
        TypePtr inner = checkExpr(c->args[0]);
        result_.builtinCtors[c.get()] = "boxNew";
        return makeBoxType(inner ? inner : makeErrorType());
    }
    if (name == "Rc") {
        if (c->args.size() != 1)
            return fail("'Rc(value)' takes exactly one argument.", "Write 'Rc(42)'.");
        TypePtr inner = checkExpr(c->args[0]);
        result_.builtinCtors[c.get()] = "rcNew";
        return makeRcType(inner ? inner : makeErrorType());
    }
    error(c->callee ? c->callee->loc : c->loc, "MK3011", "This expression is not callable.");
    for (const ExprPtr& a : c->args) checkExpr(a);
    return makeErrorType();
}

// ---------------------------------------------------------------------------
// MKOD 1.0.5 stage 4: `expr?`.
//
// The operand must be an Option<T> or a Result<T, E>. The enclosing function
// must return an Option or a Result respectively; a Result error type has to
// match the operand's. The value of `expr?` is the unwrapped T.
// ---------------------------------------------------------------------------
TypePtr Analyzer::checkTry(const std::shared_ptr<TryExpr>& t) {
    if (tryBlockedDepth_ > 0) {
        error(t->loc, "MK3046",
              "'?' cannot be used inside a loop condition or a match expression.",
              "Evaluate the value into a local first, then use '?' on the next line.");
        if (t->expr) checkExpr(t->expr);
        return makeErrorType();
    }
    TypePtr inner = t->expr ? checkExpr(t->expr) : makeErrorType();
    if (isErrorType(inner)) return makeErrorType();
    const TypePtr ret = currentFunc_ ? currentFunc_->ret : nullptr;
    if (isOptionType(inner)) {
        if (!isOptionType(ret)) {
            error(t->loc, "MK3043",
                  "'?' on '" + typeToString(inner) + "' needs the enclosing function to return an "
                  "Option, but it returns '" + typeToString(ret ? ret : makeVoidType()) + "'.",
                  "Return Option<...> from this function, or handle the value with 'is_some()'.");
            return makeErrorType();
        }
        return inner->elem;
    }
    if (isResultType(inner)) {
        if (!isResultType(ret)) {
            error(t->loc, "MK3043",
                  "'?' on '" + typeToString(inner) + "' needs the enclosing function to return a "
                  "Result, but it returns '" + typeToString(ret ? ret : makeVoidType()) + "'.",
                  "Return Result<..., " + typeToString(inner->elem2) +
                      "> from this function, or handle the value with 'is_ok()'.");
            return makeErrorType();
        }
        if (ret->elem2 && inner->elem2 && ret->elem2->kind != TypeKind::Unknown &&
            inner->elem2->kind != TypeKind::Unknown && !sameType(ret->elem2, inner->elem2)) {
            error(t->loc, "MK3044",
                  "'?' cannot propagate error type '" + typeToString(inner->elem2) +
                      "' from a function that returns '" + typeToString(ret) + "'.",
                  "Use the same error type on both sides.");
            return makeErrorType();
        }
        return inner->elem;
    }
    error(t->loc, "MK3042",
          "'?' expects an Option or a Result, found '" + typeToString(inner) + "'.",
          "Use '?' only on Option<T> / Result<T, E> values.");
    return makeErrorType();
}

// ---------------------------------------------------------------------------
// MKOD 1.0.5 stage 8: `await expr`.
//
// Tasks are eager in this stage: calling an `async fn` runs its body and the
// value is taken at the `await`, so the type of `await expr` is the type of the
// operand. `await` is only allowed inside an `async fn`, and it needs a value
// (awaiting a function that returns nothing is a mistake).
// ---------------------------------------------------------------------------
TypePtr Analyzer::checkAwait(const std::shared_ptr<AwaitExpr>& a) {
    TypePtr inner = a->expr ? checkExpr(a->expr) : makeErrorType();
    const bool isMain = currentFunc_ != nullptr && !currentFunc_->isMethod &&
                        currentFunc_->name == "main";
    const bool inAsync = currentFunc_ != nullptr && currentFunc_->decl != nullptr &&
                         currentFunc_->decl->isAsync;
    if (!inAsync && !isMain) {
        error(a->loc, "MK3070", "'await' is only allowed inside an 'async fn' or 'main'.",
              "Declare the enclosing function as 'async fn', or remove the 'await'.");
        return isErrorType(inner) ? makeErrorType() : inner;
    }
    if (isErrorType(inner)) return makeErrorType();
    if (isVoidType(inner)) {
        error(a->loc, "MK3071", "'await' needs a value, but the expression returns nothing.",
              "Give the 'async fn' a return type, or call it without 'await'.");
        return makeErrorType();
    }
    return inner;
}

}  // namespace mkod