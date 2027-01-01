// sema_expr.cpp - expression type inference (MarkK 1.0)
#include "analyzer.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace mkod {

namespace {

std::vector<std::string> splitDots(const std::string& s) {
    std::vector<std::string> out;
    std::string current;
    for (char c : s) {
        if (c == '.') {
            out.push_back(current);
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    out.push_back(current);
    return out;
}

std::string plainName(const std::string& typeName) {
    size_t dot = typeName.find_last_of('.');
    return dot == std::string::npos ? typeName : typeName.substr(dot + 1);
}

bool comparable(const TypePtr& a, const TypePtr& b) {
    if (isErrorType(a) || isErrorType(b)) return true;
    if (isNumericType(a) && isNumericType(b)) return true;
    if (isStringType(a) && isStringType(b)) return true;
    if (isBoolType(a) && isBoolType(b)) return true;
    if (a && b && a->kind == TypeKind::Char && b->kind == TypeKind::Char) return true;
    if (isPointerType(a) && isPointerType(b)) return true;
    if (isFunctionType(a) && isFunctionType(b)) return true;
    if ((a && a->kind == TypeKind::Null && (isPointerType(b) || isFunctionType(b))) ||
        (b && b->kind == TypeKind::Null && (isPointerType(a) || isFunctionType(a)))) {
        return true;
    }
    return sameType(a, b);
}

}  // namespace

// ---------------------------------------------------------------------------
// Expressions
// ---------------------------------------------------------------------------
TypePtr Analyzer::checkExpr(const ExprPtr& e) {
    if (!e) return makeErrorType();
    auto known = result_.exprTypes.find(e.get());
    if (known != result_.exprTypes.end()) return known->second;

    TypePtr type = makeErrorType();
    switch (e->kind) {
        case ExprKind::Int: {
            auto lit = std::static_pointer_cast<IntLitExpr>(e);
            if (lit->isUnsigned) {
                type = makeIntType(lit->uvalue > 0xFFFFFFFFull ? 64 : 32, false);
            } else if (lit->value > 2147483647LL || lit->value < -2147483648LL) {
                type = makeIntType(64, true);
            } else {
                type = makeIntType(32, true);
            }
            break;
        }
        case ExprKind::Float:
            type = makeFloatType(64);
            break;
        case ExprKind::Bool:
            type = makeBoolType();
            break;
        case ExprKind::Char:
            type = makeCharType();
            break;
        case ExprKind::String:
            type = makeStringType();
            break;
        case ExprKind::Null:
            type = makeNullType();
            break;
        case ExprKind::MatchExpr:   // MKOD 1.0.5 stage 3: match as an expression
            type = checkMatchExpr(std::static_pointer_cast<MatchExpr>(e));
            break;
        case ExprKind::Try:   // MKOD 1.0.5 stage 4: `expr?`
            type = checkTry(std::static_pointer_cast<TryExpr>(e));
            break;
        case ExprKind::Await:   // MKOD 1.0.5 stage 8: `await expr`
            type = checkAwait(std::static_pointer_cast<AwaitExpr>(e));
            break;
        case ExprKind::Lambda:   // MKOD 1.0.5 stage 5: `fn(x: i32) -> i32: x * 2`
            type = checkLambda(std::static_pointer_cast<LambdaExpr>(e));
            break;
        case ExprKind::Self:
            if (currentStruct_ == nullptr) {
                error(e->loc, "MK3034", "'self' may only be used inside a method.",
                      "Declare 'self' as the first parameter of the method.");
            } else {
                type = currentStruct_->selfType;
                // MKOD 1.0.5 stage 5: a lambda inside a method captures the
                // receiver by value, exactly like any other outer variable.
                if (!lambdaStack_.empty()) {
                    captureForLambda("self", type, e.get(), -1);
                }
            }
            break;
        case ExprKind::Ident: {
            auto id = std::static_pointer_cast<IdentExpr>(e);
            Symbol sym;
            if (!lookup(id->name, sym)) {
                // MKOD 1.0.5 stage 4: `None` is a built-in constructor of
                // Option<T>; the payload type is filled in by the context.
                if (id->name == "None") {
                    type = makeOptionType(makeUnknownType());
                    result_.builtinCtors[static_cast<const Expr*>(e.get())] = "optNone";
                    break;
                }
                error(e->loc, "MK3003", "Unknown identifier '" + id->name + "'.",
                      suggestionHint(id->name, visibleCandidates()));
            } else if (sym.kind == Symbol::Kind::Variable) {
                if (!sym.type) {
                    error(e->loc, "MK3027", "'" + id->name + "' is used before it is declared.",
                          "Declare the global before this point.");
                } else {
                    type = sym.type;
                    // MKOD 1.0.6: a `ref T` parameter is an alias of the caller's
                    // variable, so reading it yields the `T` it refers to (the
                    // backends dereference the reference).
                    if (type && type->kind == TypeKind::Reference && type->elem) {
                        type = type->elem;
                    }
                    // MKOD 1.0.5 stage 5: a lambda body that reads a variable of
                    // an enclosing function captures it by value.
                    if (sym.type && !lambdaStack_.empty() && lastScopeIndex_ >= 0 &&
                        lastScopeIndex_ < lambdaStack_.back().floor) {
                        // MKOD 1.0.6: a `ref` parameter is captured by value (the
                        // lambda copies what it refers to, never the address of a
                        // caller's variable).
                        captureForLambda(id->name, type, e.get(), lastScopeIndex_);
                    }
                }
                if (sym.global) {
                    result_.identNames[static_cast<const IdentExpr*>(e.get())] = sym.global->emitName;
                }
            } else {
                type = checkFunctionValue(e, sym);
            }
            break;
        }
        case ExprKind::InterpString:
            type = checkInterp(std::static_pointer_cast<InterpStringExpr>(e));
            break;
        case ExprKind::Unary:
            type = checkUnary(std::static_pointer_cast<UnaryExpr>(e));
            break;
        case ExprKind::Binary:
            type = checkBinary(std::static_pointer_cast<BinaryExpr>(e));
            break;
        case ExprKind::Call:
            type = checkCall(std::static_pointer_cast<CallExpr>(e));
            break;
        case ExprKind::Index:
            type = checkIndex(std::static_pointer_cast<IndexExpr>(e));
            break;
        case ExprKind::Member:
            type = checkMember(std::static_pointer_cast<MemberExpr>(e));
            break;
        case ExprKind::Cast:
            type = checkCast(std::static_pointer_cast<CastExpr>(e));
            break;
        case ExprKind::StructInit:
            type = checkStructInit(std::static_pointer_cast<StructInitExpr>(e));
            break;
    }
    record(e, type);
    return type;
}

TypePtr Analyzer::checkFunctionValue(const ExprPtr& e, const Symbol& sym) {
    switch (sym.kind) {
        case Symbol::Kind::Function: {
            const FuncInfo* fn = sym.func;
            if (fn == nullptr) return makeErrorType();
            if (fn->isGeneric) {
                error(e->loc, "MK3020",
                      "'" + fn->name + "' is a generic function; it can only be called.",
                      "Call it with arguments so the type parameters can be inferred.");
                return makeErrorType();
            }
            if (fn->hasSelfParam()) {
                error(e->loc, "MK3029",
                      "'" + fn->name + "' is an instance method; it needs a receiver.",
                      "Wrap it in a free function of your own if you need a callback.");
                return makeErrorType();
            }
            if (const std::vector<const FuncInfo*>* group = overloadGroupOf(fn)) {
                if (group->size() > 1) {
                    error(e->loc, "MK3029",
                          "'" + fn->name +
                              "' is overloaded; it can only be used as a value through a call.",
                          "Call it with arguments, or wrap the wanted overload in a function of your own.");
                    return makeErrorType();
                }
            }
            std::vector<TypePtr> params;
            for (const ParamInfo& p : fn->params) params.push_back(p.type);
            result_.funcValues[e.get()] = fn;
            return makeFunctionType(params, fn->ret);
        }
        case Symbol::Kind::StructType:
            error(e->loc, "MK3029", "'" + sym.structInfo->name + "' is a type, not a value.",
                  "Create a value with '" + sym.structInfo->name + "{field = value}'.");
            break;
        case Symbol::Kind::EnumType:
            error(e->loc, "MK3029", "'" + sym.enumInfo->name + "' is an enum type, not a value.",
                  sym.enumInfo->variants.empty()
                      ? std::string("Reference one of its variants.")
                      : ("Reference a variant: '" + sym.enumInfo->name + "." +
                         sym.enumInfo->variants.front().name + "'."));
            break;
        case Symbol::Kind::Module:
            error(e->loc, "MK3029", "'" + sym.module->name + "' is a module, not a value.",
                  "Refer to one of its declarations, e.g. '" + plainName(sym.module->name) +
                      ".someFunction(...)'.");
            break;
        case Symbol::Kind::Variable:
            break;
    }
    return makeErrorType();
}

TypePtr Analyzer::checkInterp(const std::shared_ptr<InterpStringExpr>& is) {
    for (const ExprPtr& part : is->exprs) {
        TypePtr t = checkExpr(part);
        if (part && part->kind == ExprKind::Ident &&
            std::static_pointer_cast<IdentExpr>(part)->name == "<error>") {
            continue;  // placeholder produced by the parser after a diagnostic
        }
        if (!isFormattable(t)) {
            error(part ? part->loc : is->loc, "MK3024",
                  "A value of type '" + typeToString(t) +
                      "' cannot be formatted inside a string literal.",
                  "Only numbers, booleans, characters and 'str' values can be interpolated.");
        }
    }
    return makeStringType();
}

TypePtr Analyzer::checkUnary(const std::shared_ptr<UnaryExpr>& u) {
    TypePtr operand = checkExpr(u->operand);
    switch (u->op) {
        case Tok::Minus:
        case Tok::Plus:
            if (!isNumericType(operand)) {
                error(u->loc, "MK3017",
                      std::string("Unary '") + tokName(u->op) +
                          "' expects a numeric operand, found '" + typeToString(operand) + "'.");
                return makeErrorType();
            }
            return operand;
        case Tok::Bang:
        case Tok::KwNot:
            if (!isBoolType(operand)) {
                error(u->loc, "MK3007",
                      std::string("'") + tokName(u->op) + "' expects a 'bool' operand, found '" +
                          typeToString(operand) + "'.");
                return makeErrorType();
            }
            return makeBoolType();
        case Tok::Tilde:
            if (!isIntegerType(operand)) {
                error(u->loc, "MK3017",
                      "'~' expects an integer operand, found '" + typeToString(operand) + "'.");
                return makeErrorType();
            }
            return operand;
        case Tok::Star:
            if (operand && operand->kind == TypeKind::Pointer) {
                return operand->elem ? operand->elem : makeErrorType();
            }
            error(u->loc, "MK3017",
                  "Cannot dereference a value of type '" + typeToString(operand) + "'.");
            return makeErrorType();
        case Tok::Amp:
            if (!isLValue(u->operand)) {
                error(u->loc, "MK3017",
                      "'&' requires a variable, field or element to take the address of.");
                return makeErrorType();
            }
            return makePointerType(operand);
        case Tok::KwDelete:
            if (!isPointerType(operand)) {
                error(u->loc, "MK3017",
                      "'delete' requires a pointer, found '" + typeToString(operand) + "'.");
            }
            return makeVoidType();
        default:
            return makeErrorType();
    }
}

TypePtr Analyzer::checkBinary(const std::shared_ptr<BinaryExpr>& b) {
    // MKOD 1.0.5 stage 3(b): `s is Shape.Circle` is a tag test on an enum that
    // carries data - use `match` instead. Checked before the right-hand side so
    // the variant itself is not also reported as a call without parentheses.
    if (b->op == Tok::KwIs && b->rhs && b->rhs->kind == ExprKind::Member) {
        auto mem = std::static_pointer_cast<MemberExpr>(b->rhs);
        Symbol sym;
        if (mem->base && mem->base->kind == ExprKind::Ident &&
            lookup(std::static_pointer_cast<IdentExpr>(mem->base)->name, sym) &&
            sym.kind == Symbol::Kind::EnumType && sym.enumInfo->hasPayload) {
            checkExpr(b->lhs);
            error(b->loc, "MK3049",
                  "Enum '" + sym.enumInfo->name + "' carries data; test its variant with 'match', "
                  "not 'is'.");
            return makeBoolType();
        }
    }
    TypePtr lhs = checkExpr(b->lhs);
    TypePtr rhs = checkExpr(b->rhs);
    switch (b->op) {
        case Tok::KwAnd:
        case Tok::AmpAmp:
        case Tok::KwOr:
        case Tok::PipePipe:
            if (!isBoolType(lhs) || !isBoolType(rhs)) {
                error(b->loc, "MK3007",
                      std::string("'") + tokName(b->op) + "' expects two 'bool' operands, found '" +
                          typeToString(lhs) + "' and '" + typeToString(rhs) + "'.");
            }
            return makeBoolType();
        case Tok::EqEq:
        case Tok::NotEq:
        case Tok::KwIs:
            // MKOD 1.0.5 stage 3(b): an enum with data has no '==' - use match.
            if (isPayloadEnum(lhs) || isPayloadEnum(rhs)) {
                error(b->loc, "MK3049",
                      "Enum '" + typeToString(isPayloadEnum(lhs) ? lhs : rhs) +
                          "' carries data; compare it with 'match', not '" + tokName(b->op) + "'.");
                return makeBoolType();
            }
            if (!comparable(lhs, rhs)) {
                error(b->loc, "MK3017",
                      "Cannot compare '" + typeToString(lhs) + "' with '" + typeToString(rhs) +
                          "'.");
            }
            return makeBoolType();
        case Tok::Lt:
        case Tok::Le:
        case Tok::Gt:
        case Tok::Ge: {
            bool numeric = isNumericType(lhs) && isNumericType(rhs);
            bool text = isStringType(lhs) && isStringType(rhs);
            bool chars = lhs && rhs && lhs->kind == TypeKind::Char && rhs->kind == TypeKind::Char;
            if (!numeric && !text && !chars) {
                error(b->loc, "MK3017",
                      std::string("Operator '") + tokName(b->op) + "' is not defined for '" +
                          typeToString(lhs) + "' and '" + typeToString(rhs) + "'.");
            }
            return makeBoolType();
        }
        case Tok::Plus:
            if (isStringType(lhs) && isStringType(rhs)) return makeStringType();
            [[fallthrough]];
        case Tok::Minus:
        case Tok::Star:
        case Tok::Slash:
        case Tok::Percent: {
            if (!isNumericType(lhs) || !isNumericType(rhs)) {
                error(b->loc, "MK3017",
                      std::string("Operator '") + tokName(b->op) + "' is not defined for '" +
                          typeToString(lhs) + "' and '" + typeToString(rhs) + "'.",
                      "Cast the operands explicitly with 'as'.");
                return makeErrorType();
            }
            if (b->op == Tok::Percent && (isFloatType(lhs) || isFloatType(rhs))) {
                error(b->loc, "MK3017", "'%' is only defined for integer operands.");
                return makeErrorType();
            }
            return usualArithmetic(lhs, rhs);
        }
        case Tok::Amp:
        case Tok::Pipe:
        case Tok::Caret:
            if (!isIntegerType(lhs) || !isIntegerType(rhs)) {
                error(b->loc, "MK3017",
                      std::string("Bitwise operator '") + tokName(b->op) +
                          "' requires integer operands, found '" + typeToString(lhs) + "' and '" +
                          typeToString(rhs) + "'.");
                return makeErrorType();
            }
            return usualArithmetic(lhs, rhs);
        case Tok::Shl:
        case Tok::Shr:
            if (!isIntegerType(lhs) || !isIntegerType(rhs)) {
                error(b->loc, "MK3017",
                      std::string("Operator '") + tokName(b->op) +
                          "' requires integer operands, found '" + typeToString(lhs) + "' and '" +
                          typeToString(rhs) + "'.");
                return makeErrorType();
            }
            return lhs;
        default:
            return makeErrorType();
    }
}

TypePtr Analyzer::checkIndex(const std::shared_ptr<IndexExpr>& ix) {
    TypePtr base = checkExpr(ix->base);
    TypePtr index = checkExpr(ix->index);
    if (!isIntegerType(index) && (!index || index->kind != TypeKind::Char)) {
        error(ix->loc, "MK3010",
              "An index must be an integer, found '" + typeToString(index) + "'.");
    }
    if (base && base->kind == TypeKind::Array) return base->elem;
    if (isStringType(base)) return makeCharType();
    if (base && base->kind == TypeKind::Pointer) return base->elem ? base->elem : makeErrorType();
    error(ix->loc, "MK3010", "Cannot index a value of type '" + typeToString(base) + "'.",
          "Only arrays, 'str' values and pointers can be indexed.");
    return makeErrorType();
}

TypePtr Analyzer::checkCast(const std::shared_ptr<CastExpr>& c) {
    TypePtr from = checkExpr(c->expr);
    TypePtr to = resolveType(c->type, currentModule_);
    if (!to) return makeErrorType();
    const int pointerBits = static_cast<int>(sizeof(void*) * 8);

    bool numericToNumeric =
        (isNumericType(from) || (from && (from->kind == TypeKind::Char || from->kind == TypeKind::Bool))) &&
        (isNumericType(to) || (to->kind == TypeKind::Char));
    bool pointerToPointer = isPointerType(from) && isPointerType(to);
    bool pointerToInt = isPointerType(from) && isIntegerType(to) && to->bits == pointerBits;
    bool intToPointer = isIntegerType(from) && from->bits == pointerBits && isPointerType(to);
    bool toText = isStringType(to);
    // MKOD 1.0.5: enum <-> number. `e as i32` yields the variant value; the
    // other direction `n as Color` is checked at run time (the backends emit a
    // test against every variant value and panic on an invalid number).
    bool enumToInt = from && from->kind == TypeKind::Enum && isIntegerType(to);
    bool intToEnum = to->kind == TypeKind::Enum && isIntegerType(from);
    // MKOD 1.0.5 stage 3(b): an enum with data is a tagged block, not a number.
    if ((enumToInt && isPayloadEnum(from)) || (intToEnum && isPayloadEnum(to))) {
        error(c->loc, "MK3049",
              "Enum '" + typeToString(isPayloadEnum(from) ? from : to) +
                  "' carries data and cannot be converted with 'as'.",
              "Use 'match' to inspect the variant and its values.");
        return makeErrorType();
    }

    if (sameType(from, to) || numericToNumeric || pointerToPointer || pointerToInt ||
        intToPointer || toText || enumToInt || intToEnum) {
        if (toText && !isStringType(from)) mark(c->expr, ConvKind::Str);
        return to;
    }
    error(c->loc, "MK3022",
          "Cannot cast a value of type '" + typeToString(from) + "' to '" + typeToString(to) +
              "'.");
    return makeErrorType();
}

TypePtr Analyzer::checkMember(const std::shared_ptr<MemberExpr>& m) {
    const ExprPtr& base = m->base;
    Symbol baseSym;
    bool baseIsName = false;
    if (base && base->kind == ExprKind::Ident) {
        baseIsName = lookup(std::static_pointer_cast<IdentExpr>(base)->name, baseSym);
    }

    // Color.Red
    if (baseIsName && baseSym.kind == Symbol::Kind::EnumType) {
        const VariantInfo* v = baseSym.enumInfo->findVariant(m->name);
        if (v == nullptr) {
            error(m->loc, "MK3018",
                  "Enum '" + baseSym.enumInfo->name + "' has no variant '" + m->name + "'.");
            return makeErrorType();
        }
        // MKOD 1.0.5 stage 3(b): a variant with data is built by a call,
        // `Shape.Circle(2.0)`; a variant without data is a plain value.
        if (baseSym.enumInfo->hasPayload) {
            if (v->hasPayload()) {
                error(m->loc, "MK3047",
                      "Variant '" + baseSym.enumInfo->name + "." + v->name + "' carries " +
                          std::to_string(v->payloadTypes.size()) + " value(s).",
                      "Construct it with 'Shape." + v->name + "(...)'.");
                return makeErrorType();
            }
            EnumCtorInfo ctor;
            ctor.info = baseSym.enumInfo;
            ctor.variant = static_cast<int>(v - baseSym.enumInfo->variants.data());
            result_.enumCtors[m.get()] = ctor;
            return baseSym.enumInfo->selfType;
        }
        MemberRef ref;
        ref.kind = MemberRef::Kind::EnumVariant;
        ref.emitName = baseSym.enumInfo->emitName + "::" + v->name;
        result_.members[m.get()] = ref;
        return baseSym.enumInfo->selfType;
    }

    // module.member
    if (baseIsName && baseSym.kind == Symbol::Kind::Module) {
        const ModuleInfo* mod = baseSym.module;
        auto g = mod->globals.find(m->name);
        if (g != mod->globals.end()) {
            if (mod != currentModule_ && !g->second->isPub) {
                error(m->loc, "MK4006",
                      "'" + m->name + "' is private to module '" + mod->name + "'.");
            }
            MemberRef ref;
            ref.kind = MemberRef::Kind::Qualified;
            ref.emitName = g->second->emitName;
            result_.members[m.get()] = ref;
            return g->second->type;
        }
        auto structIt = mod->structs.find(m->name);
        if (structIt != mod->structs.end()) {
            if (mod != currentModule_ && !structIt->second->isPub) {
                error(m->loc, "MK4006",
                      "'" + m->name + "' is private to module '" + mod->name + "'.");
            }
            // Qualified type name: `http.HttpServer` / `thread.Atomic`.
            MemberRef ref;
            ref.kind = MemberRef::Kind::Qualified;
            ref.emitName = structIt->second->emitName;
            result_.members[m.get()] = ref;
            return structIt->second->selfType;
        }
        auto enumIt = mod->enums.find(m->name);
        if (enumIt != mod->enums.end()) {
            if (mod != currentModule_ && !enumIt->second->isPub) {
                error(m->loc, "MK4006",
                      "'" + m->name + "' is private to module '" + mod->name + "'.");
            }
            MemberRef ref;
            ref.kind = MemberRef::Kind::Qualified;
            ref.emitName = enumIt->second->emitName;
            result_.members[m.get()] = ref;
            return enumIt->second->selfType;
        }
        auto fnIt = mod->funcs.find(m->name);
        if (fnIt != mod->funcs.end()) {
            const FuncInfo* fn = fnIt->second;
            if (mod != currentModule_ && !fn->isPub) {
                error(m->loc, "MK4006",
                      "'" + m->name + "' is private to module '" + mod->name + "'.");
            }
            if (fn->hasSelfParam()) {
                error(m->loc, "MK3029", "'" + m->name + "' is an instance method; it needs a receiver.");
                return makeErrorType();
            }
            if (fn->isGeneric) {
                error(m->loc, "MK3020",
                      "'" + fn->name + "' is a generic function; it can only be called.",
                      "Call it with arguments so the type parameters can be inferred.");
                return makeErrorType();
            }
            // A module function used as a value: `let f = std.math.abs`.
            MemberRef ref;
            ref.kind = MemberRef::Kind::Qualified;
            ref.emitName = fn->emitName;
            result_.members[m.get()] = ref;
            result_.funcValues[m.get()] = fn;
            std::vector<TypePtr> params;
            for (const ParamInfo& p : fn->params) params.push_back(p.type);
            return makeFunctionType(params, fn->ret);
        }
        error(m->loc, "MK3003", "Module '" + mod->name + "' has no member '" + m->name + "'.",
              suggestionHint(m->name, moduleCandidates(mod)));
        return makeErrorType();
    }

    // TypeName.field is not part of MKOD 1.0.
    if (baseIsName && baseSym.kind == Symbol::Kind::StructType) {
        error(m->loc, "MK3018",
              "'" + baseSym.structInfo->name + "' is a type; access fields through a value.");
        return makeErrorType();
    }

    TypePtr baseType = checkExpr(base);
    const StructInfo* info = structInfoOf(baseType);
    if (info == nullptr) {
        if (isEnumType(baseType)) {
            error(m->loc, "MK3018",
                  "Enum values have no members; compare them or use 'match'.");
            return makeErrorType();
        }
        error(m->loc, "MK3018",
              "Type '" + typeToString(baseType) + "' has no member '" + m->name + "'.");
        return makeErrorType();
    }
    const FieldInfo* field = info->findField(m->name);
    if (field == nullptr) {
        if (info->findMethod(m->name) != nullptr) {
            error(m->loc, "MK3029",
                  "'" + m->name + "' is a method of '" + info->name + "'; call it with '()'.");
        } else {
            error(m->loc, "MK3008",
                  "Type '" + info->name + "' has no field '" + m->name + "'.",
                  suggestionHint(m->name, memberCandidates(info)));
        }
        return makeErrorType();
    }
    MemberRef ref;
    ref.kind = MemberRef::Kind::Field;
    ref.fieldIndex = field->index;
    ref.emitName = field->name;
    result_.members[m.get()] = ref;
    return field->type;
}

TypePtr Analyzer::checkStructInit(const std::shared_ptr<StructInitExpr>& si) {
    TypePtr type = resolveNamedType(splitDots(si->typeName), si->loc, currentModule_);
    const StructInfo* info = structInfoOf(type);
    if (info == nullptr) {
        if (type && !isErrorType(type)) {
            error(si->loc, "MK3018", "'" + si->typeName + "' is not a struct type.",
                  "Only 'struct' and 'class' types can be built with '{field = value}'.");
        }
        return makeErrorType();
    }
    std::vector<const FieldInit*> byIndex(info->fields.size(), nullptr);
    for (const FieldInit& f : si->fields) {
        const FieldInfo* fi = info->findField(f.name);
        if (fi == nullptr) {
            error(si->loc, "MK3008", "Type '" + info->name + "' has no field '" + f.name + "'.",
                  suggestionHint(f.name, memberCandidates(info)));
            continue;
        }
        const size_t index = static_cast<size_t>(fi->index);
        if (byIndex[index] != nullptr) {
            error(si->loc, "MK3035",
                  "Field '" + f.name + "' is initialised more than once.");
            continue;
        }
        byIndex[index] = &f;
        if (f.value) requireConvertible(f.value, fi->type, "field '" + f.name + "'");
    }
    for (size_t i = 0; i < info->fields.size(); ++i) {
        if (byIndex[i] == nullptr) {
            error(si->loc, "MK3009",
                  "Missing field '" + info->fields[i].name + "' in the initialiser of '" +
                      info->name + "'.");
        }
    }
    result_.structInits[si.get()] = info;
    return info->selfType;
}

TypePtr Analyzer::checkCall(const std::shared_ptr<CallExpr>& c) {
    if (c->callee && c->callee->kind == ExprKind::Ident) {
        const std::string name = std::static_pointer_cast<IdentExpr>(c->callee)->name;
        if (name == "__mkod_range" || name == "__mkod_array" || name == "__mkod_new") {
            return checkBuiltinCall(c, name);
        }
        Symbol sym;
        const bool known = lookup(name, sym);
        if (!known && name == "len") {
            // len(value) - built-in length for arrays and strings.
            if (c->args.size() != 1) {
                error(c->loc, "MK3011", "'len' expects exactly one argument.");
                for (const ExprPtr& a : c->args) checkExpr(a);
                return makeErrorType();
            }
            TypePtr argType = checkExpr(c->args[0]);
            if (isArrayType(argType) || isStringType(argType)) {
                BuiltinCall call;
                call.op = "rtLen";
                call.receiverType = argType;
                result_.builtinCalls[c.get()] = call;
                return makeIntType(32, true);
            }
            error(c->loc, "MK3017",
                  "'len' expects an array or a 'str', found '" + typeToString(argType) + "'.");
            return makeErrorType();
        }
        if (!known) {
            // MKOD 1.0.6: `include_text("path")` - the contents of a text file
            // read at compile time.
            if (name == "include_text") {
                return checkIncludeText(c);
            }
            // MKOD 1.0.6: `move(x)` - the object leaves the binding.
            if (name == "move") {
                return checkMove(c);
            }
            // MKOD 1.0.5 stage 4: `Some(x)` / `Ok(x)` / `Err(e)` are built-in
            // constructors of Option<T> / Result<T, E>.
            if (name == "Some" || name == "Ok" || name == "Err" || name == "None" ||
                name == "Box" || name == "Rc") {
                return checkBuiltinCtor(c, name);
            }
            error(c->callee->loc, "MK3003", "Unknown function '" + name + "'.",
                  suggestionHint(name, visibleCandidates()));
            for (const ExprPtr& a : c->args) checkExpr(a);
            return makeErrorType();
        }
        if (sym.kind == Symbol::Kind::Variable && sym.type && isFunctionType(sym.type)) {
            record(c->callee, sym.type);
            return checkIndirectCall(c, sym.type);
        }
        if (sym.kind == Symbol::Kind::Function) {
            if (const std::vector<const FuncInfo*>* group = overloadGroupOf(sym.func)) {
                return checkOverloadCall(c, *group, nullptr, false);
            }
            return checkUserCall(c, sym.func, nullptr, false);
        }
        if (sym.kind == Symbol::Kind::Variable) {
            error(c->callee->loc, "MK3011", "'" + name + "' is not a function.",
                  "It has type '" + typeToString(sym.type) + "'.");
        } else {
            error(c->callee->loc, "MK3011", "'" + name + "' is not a function.");
        }
        for (const ExprPtr& a : c->args) checkExpr(a);
        return makeErrorType();
    }
    if (c->callee && c->callee->kind == ExprKind::Member) {
        return checkMethodCall(c, std::static_pointer_cast<MemberExpr>(c->callee));
    }
    // MKOD 1.0.5 stage 5: any expression of function type can be called - an
    // array element (`fs[i](1)`), the result of another call (`make()(2)`) or a
    // lambda written in place. Both backends already compile the callee
    // generically, so only the type check was missing.
    {
        TypePtr calleeType = c->callee ? checkExpr(c->callee) : nullptr;
        if (isFunctionType(calleeType)) {
            record(c->callee, calleeType);
            return checkIndirectCall(c, calleeType);
        }
    }
    error(c->loc, "MK3011", "This expression is not callable.");
    for (const ExprPtr& a : c->args) checkExpr(a);
    return makeErrorType();
}

// MKOD 1.0.6: `move(x)` hands the object of a binding (or of a field of one)
// over to the result: the value is not copied and the source is empty
// afterwards, so its release does nothing. A moved-out binding must not be used
// again - `--strict` reports that as MK3066.
TypePtr Analyzer::checkMove(const std::shared_ptr<CallExpr>& c) {
    if (c->args.size() != 1) {
        error(c->loc, "MK3011", "'move' expects exactly one argument.",
              "Write move(x) to hand the object of a binding over to the result.");
        for (const ExprPtr& a : c->args) checkExpr(a);
        return makeErrorType();
    }
    const ExprPtr& arg = c->args[0];
    TypePtr type = checkExpr(arg);
    bool lvalue = arg && (arg->kind == ExprKind::Ident || arg->kind == ExprKind::Member);
    if (lvalue && arg->kind == ExprKind::Member) {
        auto member = std::static_pointer_cast<MemberExpr>(arg);
        auto it = result_.members.find(member.get());
        lvalue = it != result_.members.end() && it->second.kind == MemberRef::Kind::Field;
    }
    if (!lvalue) {
        error(arg ? arg->loc : c->loc, "MK3011", "'move' expects a binding or a field.",
              "Write move(x) or move(value.field).");
        return makeErrorType();
    }
    result_.moveCalls.insert(c.get());
    return type;
}

// MKOD 1.0.6: `include_text("path")` reads a text file at compile time and
// produces a pinned `str` literal. The path is relative to the file that
// contains the call; an absolute path is used as it is.
TypePtr Analyzer::checkIncludeText(const std::shared_ptr<CallExpr>& c) {
    if (c->args.size() != 1) {
        error(c->loc, "MK2011", "'include_text' expects exactly one argument.",
              "Pass the path of a text file: include_text(\"page.html\").");
        for (const ExprPtr& a : c->args) checkExpr(a);
        return makeErrorType();
    }
    checkExpr(c->args[0]);
    const ExprPtr& arg = c->args[0];
    if (!arg || arg->kind != ExprKind::String) {
        error(arg ? arg->loc : c->loc, "MK2042",
              "'include_text' needs a string literal path.",
              "The file is read at compile time, so the path cannot be computed.");
        return makeErrorType();
    }
    const std::string written = std::static_pointer_cast<StringLitExpr>(arg)->value;
    std::filesystem::path path(written);
    if (!path.is_absolute()) {
        std::error_code ec;
        std::filesystem::path base = std::filesystem::path(c->loc.file).parent_path();
        path = base / path;
        path = path.lexically_normal();
        (void)ec;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error(c->loc, "MK2043",
              "Cannot read file '" + written + "' included by 'include_text'.",
              "The path is resolved relative to the file that contains the call.");
        return makeErrorType();
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    result_.includedTexts[c.get()] = buffer.str();
    return makeStringType();
}

TypePtr Analyzer::checkBuiltinCall(const std::shared_ptr<CallExpr>& c, const std::string& name) {
    CallTarget target;

    if (name == "__mkod_range") {
        target.kind = CallTarget::Kind::Range;
        result_.calls[c.get()] = target;
        if (c->args.size() != 2) {
            error(c->loc, "MK3011", "A range needs exactly two bounds.");
            return makeErrorType();
        }
        TypePtr lo = checkExpr(c->args[0]);
        TypePtr hi = checkExpr(c->args[1]);
        if (!isNumericType(lo) || !isNumericType(hi)) {
            error(c->loc, "MK3017",
                  "Range bounds must be numbers, found '" + typeToString(lo) + "' and '" +
                      typeToString(hi) + "'.");
            return makeErrorType();
        }
        return makeRangeType(usualArithmetic(lo, hi));
    }

    if (name == "__mkod_array") {
        target.kind = CallTarget::Kind::Array;
        result_.calls[c.get()] = target;
        if (c->args.empty()) {
            error(c->loc, "MK3030", "Cannot infer the element type of an empty array literal.",
                  "Declare the element type explicitly, for example 'var xs: [i32]'.");
            return makeErrorType();
        }
        TypePtr elem = checkExpr(c->args[0]);
        if (isErrorType(elem)) {
            for (const ExprPtr& a : c->args) checkExpr(a);
            return makeArrayType(makeErrorType(), -1);
        }
        for (size_t i = 1; i < c->args.size(); ++i) {
            requireConvertible(c->args[i], elem, "array element");
        }
        return makeArrayType(elem, -1);
    }

    // name == "__mkod_new"
    target.kind = CallTarget::Kind::New;
    result_.calls[c.get()] = target;
    if (c->args.empty()) {
        error(c->loc, "MK3017", "'new' requires a type name.");
        return makeErrorType();
    }
    if (c->args[0]->kind == ExprKind::StructInit) {
        TypePtr t = checkStructInit(std::static_pointer_cast<StructInitExpr>(c->args[0]));
        target.structType = structInfoOf(t);
        result_.calls[c.get()] = target;
        return makePointerType(t);
    }
    if (c->args[0]->kind != ExprKind::Ident) {
        error(c->loc, "MK3017", "'new' requires a type name, for example 'new Point{...}'.");
        return makeErrorType();
    }
    const std::string typeName = std::static_pointer_cast<IdentExpr>(c->args[0])->name;
    TypePtr base = resolveNamedType(splitDots(typeName), c->loc, currentModule_);
    const StructInfo* info = structInfoOf(base);
    if (info == nullptr) {
        if (base && !isErrorType(base)) {
            error(c->loc, "MK3018", "'new " + typeName + "' requires a struct type.");
        }
        return makeErrorType();
    }
    target.structType = info;
    result_.calls[c.get()] = target;
    if (c->args.size() == 1) return makePointerType(info->selfType);
    error(c->loc, "MK3031", "MKOD 1.0 types have no constructors.",
          "Initialise the fields instead: 'new " + typeName + "{field = value}'.");
    for (size_t i = 1; i < c->args.size(); ++i) checkExpr(c->args[i]);
    return makePointerType(info->selfType);
}

// ---------------------------------------------------------------------------
// MKOD 1.0.5: overload resolution
//
// A module may declare one name several times with different parameter types
// (std.io.print_line for str / i32 / i64 / f64 / bool / char, std.file.read,
// ...). Every argument is checked once, then each candidate is scored (exact
// type match = 2, implicit conversion = 1) and the best one wins. A tie is an
// error rather than a silent pick, so the output never depends on declaration
// order.
// ---------------------------------------------------------------------------
const std::vector<const FuncInfo*>* Analyzer::overloadGroupOf(const FuncInfo* fn) const {
    if (fn == nullptr || fn->isMethod || fn->ownerModule == nullptr) return nullptr;
    auto it = fn->ownerModule->overloads.find(fn->name);
    if (it == fn->ownerModule->overloads.end()) return nullptr;
    if (it->second.size() < 2) return nullptr;
    return &it->second;
}

namespace {

std::string overloadSignatureText(const FuncInfo* fn) {
    std::string out = fn->name + "(";
    size_t offset = fn->hasSelfParam() ? 1 : 0;
    for (size_t i = offset; i < fn->params.size(); ++i) {
        if (i > offset) out += ", ";
        out += typeToString(fn->params[i].type);
    }
    out += ")";
    return out;
}

std::string overloadListText(const std::vector<const FuncInfo*>& group) {
    std::string out;
    for (size_t i = 0; i < group.size(); ++i) {
        if (i > 0) out += ", ";
        out += overloadSignatureText(group[i]);
    }
    return out;
}

std::string argumentListText(const std::vector<TypePtr>& types) {
    std::string out;
    for (size_t i = 0; i < types.size(); ++i) {
        if (i > 0) out += ", ";
        out += typeToString(types[i]);
    }
    return out;
}

}  // namespace

TypePtr Analyzer::checkOverloadCall(const std::shared_ptr<CallExpr>& c,
                                    const std::vector<const FuncInfo*>& group,
                                    const StructInfo* owner, bool receiverIsPointer) {
    std::vector<TypePtr> argTypes;
    argTypes.reserve(c->args.size());
    for (const ExprPtr& a : c->args) argTypes.push_back(checkExpr(a));

    const FuncInfo* best = nullptr;
    int bestScore = -1;
    int tieCount = 0;
    for (const FuncInfo* fn : group) {
        const size_t offset = fn->hasSelfParam() ? 1 : 0;
        const size_t fixed = fn->params.size() - offset;
        const size_t given = c->args.size();
        if (fn->variadic ? (given < fixed) : (given != fixed)) continue;
        int score = 0;
        bool ok = true;
        for (size_t i = 0; i < given && i < fixed; ++i) {
            ConvKind conv = ConvKind::None;
            if (!conversion(argTypes[i], fn->params[i + offset].type, conv)) {
                ok = false;
                break;
            }
            score += sameType(argTypes[i], fn->params[i + offset].type) ? 2 : 1;
        }
        if (!ok) continue;
        if (score > bestScore) {
            best = fn;
            bestScore = score;
            tieCount = 1;
        } else if (score == bestScore) {
            ++tieCount;
        }
    }
    if (best == nullptr) {
        error(c->loc, "MK3012",
              "No overload of '" + group.front()->name + "' matches the arguments (" +
                  argumentListText(argTypes) + ").",
              "Candidates: " + overloadListText(group) + ".");
        return makeErrorType();
    }
    if (tieCount > 1) {
        error(c->loc, "MK3012",
              "Call to '" + group.front()->name +
                  "' is ambiguous: more than one overload matches the arguments (" +
                  argumentListText(argTypes) + ").",
              "Candidates: " + overloadListText(group) + ".");
        return makeErrorType();
    }
    return checkUserCall(c, best, owner, receiverIsPointer);
}

// MKOD 1.0.5 stage 2: a method call on an interface value. The call target is
// the interface slot; each backend dispatches on the implementation tag.
TypePtr Analyzer::checkInterfaceMethodCall(const std::shared_ptr<CallExpr>& c,
                                           const std::shared_ptr<MemberExpr>& callee,
                                           const TypePtr& base) {
    const auto* iface = static_cast<const InterfaceInfo*>(base->decl);
    if (iface == nullptr) return makeErrorType();
    const int slot = iface->findMethod(callee->name);
    if (slot < 0) {
        std::vector<std::string> names;
        for (const InterfaceMethodInfo& m : iface->methods) names.push_back(m.name);
        error(callee->loc, "MK3018",
              "Interface '" + iface->name + "' has no method '" + callee->name + "'.",
              suggestionHint(callee->name, names));
        for (const ExprPtr& a : c->args) checkExpr(a);
        return makeErrorType();
    }
    const InterfaceMethodInfo& m = iface->methods[static_cast<size_t>(slot)];
    if (c->args.size() != m.params.size()) {
        error(c->loc, "MK3011",
              "Method '" + m.name + "' of interface '" + iface->name + "' expects " +
                  std::to_string(m.params.size()) + " argument(s), but " +
                  std::to_string(c->args.size()) + " were given.");
    }
    for (size_t i = 0; i < c->args.size(); ++i) {
        if (i < m.params.size()) {
            requireConvertible(c->args[i], m.params[i],
                               "argument " + std::to_string(i + 1) + " of '" + m.name + "'",
                               "MK3012");
        } else {
            checkExpr(c->args[i]);
        }
    }
    CallTarget target;
    target.kind = CallTarget::Kind::InterfaceMethod;
    target.iface = iface;
    target.slot = slot;
    result_.calls[c.get()] = target;
    return m.ret ? m.ret : makeVoidType();
}

TypePtr Analyzer::checkUserCall(const std::shared_ptr<CallExpr>& c, const FuncInfo* fn,
                                const StructInfo* owner, bool receiverIsPointer) {
    // MKOD 1.0.5 stage 1: a generic function is instantiated for the argument types.
    if (fn->isGeneric) return checkGenericCall(c, fn, owner, receiverIsPointer);
    CallTarget target;
    target.kind = fn->isExtern
                      ? CallTarget::Kind::Extern
                      : (fn->isMethod ? CallTarget::Kind::Method : CallTarget::Kind::Function);
    target.func = fn;
    target.structType = owner ? owner : fn->owner;
    target.onPointer = receiverIsPointer;
    result_.calls[c.get()] = target;

    const size_t offset = fn->hasSelfParam() ? 1 : 0;
    const size_t fixed = fn->params.size() - offset;
    const size_t given = c->args.size();
    const bool arityOk = fn->variadic ? (given >= fixed) : (given == fixed);
    if (!arityOk) {
        error(c->loc, "MK3011",
              "Function '" + fn->name + "' expects " + std::to_string(fixed) +
                  " argument(s), but " + std::to_string(given) + " were given.",
              fn->variadic ? ("This function is variadic: at least " + std::to_string(fixed) +
                              " argument(s) must be provided before the '...' arguments.")
                           : std::string());
    }
    for (size_t i = 0; i < given; ++i) {
        if (i < fixed) {
            const ParamInfo& p = fn->params[i + offset];
            requireConvertible(c->args[i], p.type,
                               "argument " + std::to_string(i + 1) + " of '" + fn->name + "'",
                               "MK3012");
            // MKOD 1.0.6: a `ref T` parameter borrows the caller's variable, so
            // the argument has to be a place (a variable, a field or an element).
            if (p.type && p.type->kind == TypeKind::Reference && c->args[i] &&
                !isLValue(c->args[i])) {
                error(c->args[i]->loc, "MK3012",
                      "Argument " + std::to_string(i + 1) + " of '" + fn->name +
                          "' has type 'ref " + typeToString(p.type->elem) +
                          "', so it needs a variable, a field or an element, not a temporary value.",
                      "Store the value in a 'var' first and pass that variable.");
            }
            // MKOD 1.0.5 stage 5: a function value is a closure, but an extern "C"
            // parameter of function type takes a plain code address, which only a
            // named function has.
            if (fn->isExtern && isFunctionType(p.type) && c->args[i] &&
                c->args[i]->kind == ExprKind::Lambda) {
                error(c->args[i]->loc, "MK3050",
                      "A lambda cannot be passed to parameter " + std::to_string(i + 1) +
                          " of extern function '" + fn->name +
                          "': the C ABI takes a plain function pointer. Pass a named function.");
            }
        } else {
            checkExpr(c->args[i]);
        }
    }
    return fn->ret ? fn->ret : makeVoidType();
}

TypePtr Analyzer::checkMethodCall(const std::shared_ptr<CallExpr>& c,
                                  const std::shared_ptr<MemberExpr>& callee) {
    Symbol baseSym;
    bool baseIsName = false;
    if (callee->base && callee->base->kind == ExprKind::Ident) {
        baseIsName = lookup(std::static_pointer_cast<IdentExpr>(callee->base)->name, baseSym);
    }

    if (baseIsName && baseSym.kind == Symbol::Kind::Module) {
        const ModuleInfo* mod = baseSym.module;
        auto f = mod->funcs.find(callee->name);
        if (f == mod->funcs.end()) {
            error(callee->loc, "MK3003",
                  "Module '" + mod->name + "' has no function '" + callee->name + "'.",
                  suggestionHint(callee->name, moduleCandidates(mod)));
            return makeErrorType();
        }
        if (mod != currentModule_ && !f->second->isPub) {
            error(callee->loc, "MK4006",
                  "'" + f->second->name + "' is private to module '" + mod->name + "'.");
        }
        if (const std::vector<const FuncInfo*>* group = overloadGroupOf(f->second)) {
            return checkOverloadCall(c, *group, nullptr, false);
        }
        return checkUserCall(c, f->second, nullptr, false);
    }

    if (baseIsName && baseSym.kind == Symbol::Kind::StructType) {
        const MethodInfo* method = baseSym.structInfo->findMethod(callee->name);
        if (method == nullptr) {
            error(callee->loc, "MK3018",
                  "Type '" + baseSym.structInfo->name + "' has no method '" + callee->name + "'.",
                  suggestionHint(callee->name, memberCandidates(baseSym.structInfo)));
            return makeErrorType();
        }
        const FuncInfo* fn = funcByDecl_[method->decl];
        if (fn == nullptr) return makeErrorType();
        if (fn->hasSelfParam()) {
            error(callee->loc, "MK3011",
                  "'" + callee->name + "' is an instance method of '" + baseSym.structInfo->name +
                      "'; call it on a value.");
        }
        return checkUserCall(c, fn, baseSym.structInfo, false);
    }

    // MKOD 1.0.5 stage 3(b): `Shape.Circle(2.0)` builds a payload variant.
    if (baseIsName && baseSym.kind == Symbol::Kind::EnumType) {
        const EnumInfo* info = baseSym.enumInfo;
        int index = -1;
        for (size_t i = 0; i < info->variants.size(); ++i) {
            if (info->variants[i].name == callee->name) index = static_cast<int>(i);
        }
        if (index < 0) {
            error(callee->loc, "MK3018",
                  "Enum '" + info->name + "' has no variant '" + callee->name + "'.");
            for (const ExprPtr& a : c->args) checkExpr(a);
            return makeErrorType();
        }
        if (!info->hasPayload) {
            error(callee->loc, "MK3047",
                  "'" + info->name + "." + callee->name + "' is a value, not a constructor.",
                  "Write '" + info->name + "." + callee->name + "' without parentheses.");
            for (const ExprPtr& a : c->args) checkExpr(a);
            return makeErrorType();
        }
        const VariantInfo& v = info->variants[static_cast<size_t>(index)];
        if (v.payloadTypes.size() != c->args.size()) {
            error(c->loc, "MK3047",
                  "Variant '" + info->name + "." + v.name + "' carries " +
                      std::to_string(v.payloadTypes.size()) + " value(s) but the call passes " +
                      std::to_string(c->args.size()) + ".");
            for (const ExprPtr& a : c->args) checkExpr(a);
            return makeErrorType();
        }
        for (size_t i = 0; i < c->args.size(); ++i) {
            requireConvertible(c->args[i], v.payloadTypes[i],
                               "value " + std::to_string(i + 1) + " of '" + info->name + "." +
                                   v.name + "'");
        }
        EnumCtorInfo ctor;
        ctor.info = info;
        ctor.variant = index;
        result_.enumCtors[c.get()] = ctor;
        return info->selfType;
    }

    TypePtr base = checkExpr(callee->base);
    if (base && base->kind == TypeKind::Interface) {
        return checkInterfaceMethodCall(c, callee, base);
    }
    if (isArrayType(base) || isStringType(base) || isOptionType(base) || isResultType(base) ||
        isBoxType(base) || isRcType(base) || isWeakType(base)) {
        return checkBuiltinMethod(c, callee, base);
    }
    const StructInfo* info = structInfoOf(base);
    if (info == nullptr) {
        error(callee->loc, "MK3018",
              "Cannot call a method on a value of type '" + typeToString(base) + "'.");
        for (const ExprPtr& a : c->args) checkExpr(a);
        return makeErrorType();
    }
    const MethodInfo* method = info->findMethod(callee->name);
    if (method == nullptr) {
        const FieldInfo* field = info->findField(callee->name);
        if (field != nullptr && isFunctionType(field->type)) {
            // A callback stored in a field: `self.on_click(1)`.
            MemberRef ref;
            ref.kind = MemberRef::Kind::Field;
            ref.fieldIndex = field->index;
            ref.emitName = field->name;
            result_.members[callee.get()] = ref;
            return checkIndirectCall(c, field->type);
        }
        if (info->findField(callee->name) != nullptr) {
            error(callee->loc, "MK3011",
                  "'" + callee->name + "' is a field of '" + info->name + "', not a method.");
        } else {
            error(callee->loc, "MK3018",
                  "Type '" + info->name + "' has no method '" + callee->name + "'.",
                  suggestionHint(callee->name, memberCandidates(info)));
        }
        for (const ExprPtr& a : c->args) checkExpr(a);
        return makeErrorType();
    }
    const FuncInfo* fn = funcByDecl_[method->decl];
    if (fn == nullptr) return makeErrorType();
    if (!fn->hasSelfParam()) {
        // Static method: `Type.name(...)` or `Module.Type.name(...)`.
        return checkUserCall(c, fn, info, false);
    }
    const bool onPointer = base && base->kind == TypeKind::Pointer;
    MemberRef ref;
    ref.kind = MemberRef::Kind::Method;
    ref.method = fn;
    result_.members[callee.get()] = ref;
    return checkUserCall(c, fn, info, onPointer);
}

TypePtr Analyzer::checkIndirectCall(const std::shared_ptr<CallExpr>& c, const TypePtr& fnType) {
    CallTarget target;
    target.kind = CallTarget::Kind::Indirect;
    result_.calls[c.get()] = target;
    result_.indirectCalls[c.get()] = fnType;

    const size_t fixed = fnType->fnParams.size();
    const size_t given = c->args.size();
    if (fixed != given) {
        error(c->loc, "MK3011",
              "This function value expects " + std::to_string(fixed) + " argument(s), but " +
                  std::to_string(given) + " were given.");
    }
    for (size_t i = 0; i < given; ++i) {
        if (i < fixed) {
            requireConvertible(c->args[i], fnType->fnParams[i],
                               "argument " + std::to_string(i + 1) + " of a function value",
                               "MK3012");
        } else {
            checkExpr(c->args[i]);
        }
    }
    return fnType->fnRet ? fnType->fnRet : makeVoidType();
}

// ---------------------------------------------------------------------------
// MKOD 1.0.5 stage 5: lambdas and closures
// ---------------------------------------------------------------------------
// A lambda is an anonymous function plus an environment. Every variable of an
// enclosing function that the body mentions is captured by value into that
// environment, so a closure outlives the frame that created it. The analyzer
// walks the body in a fresh scope; `lambdaStack_` records where the lambda's
// own scopes start, which is how a name that resolves below that boundary is
// recognised as a capture.
void Analyzer::captureForLambda(const std::string& name, const TypePtr& type, const Expr* expr,
                                int scopeIndex) {
    if (lambdaStack_.empty()) return;
    // Every enclosing lambda between here and the declaring scope must carry the
    // value too, otherwise the inner closure cannot reach it. `scopeIndex` is -1
    // for `self`, which lives outside every scope and is therefore captured by
    // all of them.
    for (auto it = lambdaStack_.rbegin(); it != lambdaStack_.rend(); ++it) {
        if (scopeIndex >= 0 && it->floor <= scopeIndex) break;
        FuncInfo* fn = it->func;
        std::vector<CaptureInfo>& caps = result_.lambdaCaptures[fn];
        int slot = -1;
        for (size_t i = 0; i < caps.size(); ++i) {
            if (caps[i].name == name) {
                slot = static_cast<int>(i);
                break;
            }
        }
        if (slot < 0) {
            CaptureInfo info;
            info.name = name;
            info.type = type;
            caps.push_back(info);
            slot = static_cast<int>(caps.size()) - 1;
        }
        // Only the innermost lambda owns the expression node that reads the
        // variable; the outer ones only forward the value.
        if (it == lambdaStack_.rbegin()) {
            result_.captureIndex[expr] = slot;
        }
    }
}

TypePtr Analyzer::checkLambda(const std::shared_ptr<LambdaExpr>& lam) {
    std::vector<TypePtr> paramTypes;
    paramTypes.reserve(lam->params.size());
    for (const Param& p : lam->params) {
        TypePtr t = resolveType(p.type, currentModule_);
        if (!t) t = makeErrorType();
        if (isVoidType(t)) {
            error(lam->loc, "MK3041", "A lambda parameter cannot have type 'void'.");
            t = makeErrorType();
        }
        paramTypes.push_back(t);
    }
    TypePtr ret = lam->retType ? resolveType(lam->retType, currentModule_) : makeVoidType();
    if (!ret) ret = makeErrorType();

    // The lambda becomes an ordinary function in the function pool, so both
    // backends compile its body with the code they already have. `decl` is kept
    // alive by `lambdaDecls`.
    auto decl = std::make_shared<FuncDecl>();
    decl->loc = lam->loc;
    decl->name = "__lambda" + std::to_string(lambdaCounter_);
    decl->params = lam->params;
    decl->retType = lam->retType;
    decl->body = lam->body;
    decl->isStatic = true;
    result_.lambdaDecls.push_back(decl);

    FuncInfo info;
    info.name = decl->name;
    info.decl = decl.get();
    info.module = currentModule_ ? currentModule_->mod : nullptr;
    info.ownerModule = currentModule_;
    info.loc = lam->loc;
    info.emitName = (currentModule_ ? currentModule_->prefix : std::string("mkod")) + "_lambda" +
                    std::to_string(lambdaCounter_);
    info.ret = ret;
    info.owner = currentStruct_;   // keeps `self` resolvable inside the body
    info.isLambda = true;
    for (size_t i = 0; i < lam->params.size(); ++i) {
        ParamInfo pi;
        pi.name = lam->params[i].name;
        pi.type = paramTypes[i];
        pi.loc = lam->loc;
        info.params.push_back(pi);
    }
    funcPool_.push_back(std::move(info));
    FuncInfo* stored = &funcPool_.back();
    funcByDecl_[decl.get()] = stored;
    result_.lambdaFuncs[lam.get()] = stored;
    result_.lambdaOrder.push_back(stored);
    ++lambdaCounter_;

    // A nested lambda's type is a plain function type; the closure environment
    // never shows up in the source type, so `fn(i32) -> i32` is assignable both
    // to a lambda and to a named function.
    const TypePtr fnType = makeFunctionType(paramTypes, ret);

    LambdaFrame frame;
    frame.floor = static_cast<int>(scopes_.size());
    frame.func = stored;
    lambdaStack_.push_back(frame);
    // checkFunctionBody resets the "current function" state; the lambda body is
    // checked in the middle of the enclosing body, so put it back afterwards.
    const FuncInfo* savedFunc = currentFunc_;
    const StructInfo* savedStruct = currentStruct_;
    const int savedLoopDepth = loopDepth_;
    checkFunctionBody(*stored);
    currentFunc_ = savedFunc;
    currentStruct_ = savedStruct;
    loopDepth_ = savedLoopDepth;
    lambdaStack_.pop_back();

    return fnType;
}

}  // namespace mkod
