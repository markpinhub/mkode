// sema_check.cpp - conversion rules, statements and expressions (MarkK 1.0)
#include "analyzer.hpp"

#include <set>

namespace mkod {

namespace {

bool isEightBitChar(const TypePtr& t) {
    if (!t) return false;
    if (t->kind == TypeKind::Char) return true;
    return isIntegerType(t) && t->bits == 8;
}

bool bothUnsigned(const TypePtr& a, const TypePtr& b) {
    bool au = a && (a->kind == TypeKind::Uint || a->kind == TypeKind::Char);
    bool bu = b && (b->kind == TypeKind::Uint || b->kind == TypeKind::Char);
    return au && bu;
}

bool comparable(const TypePtr& a, const TypePtr& b) {
    if (isErrorType(a) || isErrorType(b)) return true;
    if (isNumericType(a) && isNumericType(b)) return true;
    if (isStringType(a) && isStringType(b)) return true;
    if (isBoolType(a) && isBoolType(b)) return true;
    if (a && b && a->kind == TypeKind::Char && b->kind == TypeKind::Char) return true;
    if (isPointerType(a) && isPointerType(b)) return true;
    if ((a && a->kind == TypeKind::Null && isPointerType(b)) ||
        (b && b->kind == TypeKind::Null && isPointerType(a))) {
        return true;
    }
    return sameType(a, b);
}

std::string exprLabel(const ExprPtr& e) {
    if (!e) return "expression";
    switch (e->kind) {
        case ExprKind::Ident: return "'" + std::static_pointer_cast<IdentExpr>(e)->name + "'";
        case ExprKind::Member: return "'" + std::static_pointer_cast<MemberExpr>(e)->name + "'";
        case ExprKind::Index: return "element";
        case ExprKind::Self: return "'self'";
        default: return "expression";
    }
}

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

}  // namespace

// ---------------------------------------------------------------------------
// Conversions
// ---------------------------------------------------------------------------
bool Analyzer::conversion(const TypePtr& from, const TypePtr& to, ConvKind& conv) const {
    conv = ConvKind::None;
    if (isErrorType(from) || isErrorType(to)) return true;  // suppress cascades
    if (sameType(from, to)) return true;
    if (from->kind == TypeKind::Null && isPointerType(to)) return true;

    bool fromNumeric = isNumericType(from) || from->kind == TypeKind::Char;
    bool toNumeric = isNumericType(to) || to->kind == TypeKind::Char;
    if (fromNumeric && toNumeric) return true;

    // Function values only convert to an identical function type (sameType).
    if (isFunctionType(from) || isFunctionType(to)) return false;

    // str -> ptr u8 / ptr char: C string interoperability.
    if (isStringType(from) && to->kind == TypeKind::Pointer && isEightBitChar(to->elem)) {
        conv = ConvKind::CStr;
        return true;
    }
    // [T] -> ptr T (pointer to the first element).
    if (isArrayType(from) && to->kind == TypeKind::Pointer && from->elem &&
        sameType(from->elem, to->elem)) {
        conv = isEightBitChar(to->elem) ? ConvKind::BytePtr : ConvKind::Data;
        return true;
    }
    // ptr u8 <-> ptr char (both 8-bit)
    if (from->kind == TypeKind::Pointer && to->kind == TypeKind::Pointer &&
        isEightBitChar(from->elem) && isEightBitChar(to->elem)) {
        return true;
    }
    // Pointer conversions: every T* becomes `ptr` (void*) - this is how MKOD
    // hands structs, arrays and handles to the Windows / Vulkan / Direct3D API.
    if (from->kind == TypeKind::Pointer && to->kind == TypeKind::Pointer) {
        if (!to->elem) {                       // T* -> void*
            if (isEightBitChar(from->elem)) conv = ConvKind::VoidPtr;  // drop const
            return true;
        }
        if (!from->elem) return true;          // void* -> T*
        return false;                          // needs an explicit 'as'
    }
    // str -> ptr (void*): a NUL terminated copy owned by the string value.
    if (isStringType(from) && to->kind == TypeKind::Pointer && !to->elem) {
        conv = ConvKind::VoidPtr;
        return true;
    }
    // implicit dereference of a `ref T`
    if (from->kind == TypeKind::Reference && sameType(from->elem, to)) return true;
    return false;
}

bool Analyzer::requireConvertible(const ExprPtr& value, const TypePtr& to, const std::string& what,
                                 const std::string& code) {
    TypePtr from = result_.typeOf(value.get());
    if (!from) from = checkExpr(value);
    ConvKind conv = ConvKind::None;
    if (isErrorType(from) || isErrorType(to)) return true;
    if (!conversion(from, to, conv)) {
        error(value->loc, code,
              "Type mismatch in " + what + ": expected '" + typeToString(to) + "', found '" +
                  typeToString(from) + "'.",
              "Convert the value explicitly with 'as'.");
        return false;
    }
    mark(value, conv);
    return true;
}

TypePtr Analyzer::usualArithmetic(const TypePtr& a, const TypePtr& b) const {
    if (isErrorType(a) || isErrorType(b)) return makeErrorType();
    if (isFloatType(a) || isFloatType(b)) {
        int bits = 32;
        if ((isFloatType(a) && a->bits == 64) || (isFloatType(b) && b->bits == 64)) bits = 64;
        return makeFloatType(bits);
    }
    int bits = 32;
    if (a->bits > bits) bits = a->bits;
    if (b->bits > bits) bits = b->bits;
    if (bits < 32) bits = 32;
    return makeIntType(bits, !bothUnsigned(a, b));
}

bool Analyzer::isLValue(const ExprPtr& e) const {
    if (!e) return false;
    switch (e->kind) {
        case ExprKind::Ident:
        case ExprKind::Self:
        case ExprKind::Member:
        case ExprKind::Index:
            return true;
        case ExprKind::Unary: {
            auto u = std::static_pointer_cast<UnaryExpr>(e);
            return u->op == Tok::Star;  // dereference
        }
        default:
            return false;
    }
}

bool Analyzer::isFormattable(const TypePtr& t) const {
    return isNumericType(t) || isBoolType(t) || isStringType(t) || (t && t->kind == TypeKind::Char);
}

const StructInfo* Analyzer::structInfoOf(const TypePtr& t) const {
    if (!t) return nullptr;
    const TypePtr& target = (t->kind == TypeKind::Pointer && t->elem) ? t->elem : t;
    if (!isStructType(target)) return nullptr;
    for (const StructInfo& s : structPool_) {
        if (s.selfType && s.selfType->decl == target->decl) return &s;
    }
    return nullptr;
}

TypePtr Analyzer::structTypeOf(const TypePtr& t) const {
    const StructInfo* info = structInfoOf(t);
    return info ? info->selfType : nullptr;
}

// ---------------------------------------------------------------------------
// Statements
// ---------------------------------------------------------------------------
void Analyzer::checkBlock(const BlockPtr& b) {
    if (!b) return;
    pushScope();
    bool terminated = false;
    bool warned = false;
    for (const StmtPtr& s : b->stmts) {
        if (terminated && !warned) {
            warn(s ? s->loc : b->loc, "MK7004",
                 "Unreachable code after 'return', 'break' or 'continue'.",
                 "Remove the statements after the jump, or move them before it.");
            warned = true;
        }
        checkStmt(s);
        if (s && (s->kind == StmtKind::Break || s->kind == StmtKind::Continue ||
                  s->kind == StmtKind::Return)) {
            terminated = true;
        } else if (stmtAlwaysReturns(s)) {
            terminated = true;
        }
    }
    popScope();
}

void Analyzer::checkStmt(const StmtPtr& s) {
    if (!s) return;
    switch (s->kind) {
        case StmtKind::Let:
            checkLet(std::static_pointer_cast<LetStmt>(s));
            return;
        case StmtKind::ExprStmt:
            checkExpr(std::static_pointer_cast<ExprStmt>(s)->expr);
            return;
        case StmtKind::Assign:
            checkAssign(std::static_pointer_cast<AssignStmt>(s));
            return;
        case StmtKind::If: {
            auto i = std::static_pointer_cast<IfStmt>(s);
            TypePtr cond = checkExpr(i->cond);
            if (!isBoolType(cond)) {
                error(i->cond ? i->cond->loc : i->loc, "MK3007",
                      "The condition of 'if' must be 'bool', found '" + typeToString(cond) + "'.");
            }
            checkBlock(i->thenBlock);
            for (const auto& branch : i->elifs) {
                TypePtr c = checkExpr(branch.first);
                if (!isBoolType(c)) {
                    error(branch.first ? branch.first->loc : i->loc, "MK3007",
                          "The condition of 'elif' must be 'bool', found '" + typeToString(c) +
                              "'.");
                }
                checkBlock(branch.second);
            }
            if (i->elseBlock) checkBlock(i->elseBlock);
            return;
        }
        case StmtKind::While: {
            auto w = std::static_pointer_cast<WhileStmt>(s);
            TypePtr cond = checkExpr(w->cond);
            if (!isBoolType(cond)) {
                error(w->cond ? w->cond->loc : w->loc, "MK3007",
                      "The condition of 'while' must be 'bool', found '" + typeToString(cond) +
                          "'.");
            }
            loopDepth_++;
            checkBlock(w->body);
            loopDepth_--;
            return;
        }
        case StmtKind::For: {
            auto f = std::static_pointer_cast<ForStmt>(s);
            pushScope();
            if (f->init) checkStmt(f->init);
            if (f->cond) {
                TypePtr cond = checkExpr(f->cond);
                if (!isBoolType(cond)) {
                    error(f->cond->loc, "MK3007",
                          "The condition of 'for' must be 'bool', found '" + typeToString(cond) +
                              "'.");
                }
            }
            if (f->step) checkStmt(f->step);
            loopDepth_++;
            checkBlock(f->body);
            loopDepth_--;
            popScope();
            return;
        }
        case StmtKind::ForIn:
            checkForIn(std::static_pointer_cast<ForInStmt>(s));
            return;
        case StmtKind::Match:
            checkMatch(std::static_pointer_cast<MatchStmt>(s));
            return;
        case StmtKind::Return: {
            auto r = std::static_pointer_cast<ReturnStmt>(s);
            TypePtr want = currentFunc_ ? currentFunc_->ret : makeVoidType();
            if (r->value) {
                checkExpr(r->value);
                if (isVoidType(want)) {
                    error(r->loc, "MK3013",
                          "'return' with a value is not allowed in a function that returns 'void'.",
                          "Drop the value, or declare a return type.");
                } else {
                    requireConvertible(r->value, want, "return value", "MK3013");
                }
            } else if (!isVoidType(want)) {
                error(r->loc, "MK3013",
                      "'return' without a value in a function that returns '" + typeToString(want) +
                          "'.");
            }
            return;
        }
        case StmtKind::Break:
        case StmtKind::Continue: {
            // The parser already reports MK3001 / MK3002 for statements that are
            // syntactically outside a loop; only guard residual cases here.
            if (loopDepth_ == 0) {
                const bool isBreak = s->kind == StmtKind::Break;
                error(s->loc, isBreak ? "MK3001" : "MK3002",
                      std::string("'") + (isBreak ? "break" : "continue") +
                          "' used outside of a loop.");
            }
            return;
        }
        default:
            return;
    }
}

void Analyzer::checkForIn(const std::shared_ptr<ForInStmt>& f) {
    TypePtr iterable = checkExpr(f->iterable);
    TypePtr elem;
    if (iterable && iterable->kind == TypeKind::Range) {
        elem = iterable->elem;
        if (isFloatType(elem)) {
            error(f->loc, "MK3025", "for-in over a float range is not supported in MKOD 1.0.",
                  "Iterate over an integer range, or use a 'while' loop.");
            elem = makeIntType(32, true);
        }
    } else if (isArrayType(iterable)) {
        elem = iterable->elem;
    } else if (isStringType(iterable)) {
        elem = makeCharType();
    } else {
        error(f->loc, "MK3032",
              "Cannot iterate over a value of type '" + typeToString(iterable) + "'.",
              "for-in accepts a range 'a..b', an array or a 'str'.");
        elem = makeErrorType();
    }
    result_.forInTypes[f.get()] = elem;
    pushScope();
    bindSymbol(f->varName, elem, false, false, f->loc);
    loopDepth_++;
    checkBlock(f->body);
    loopDepth_--;
    popScope();
}

void Analyzer::checkMatch(const std::shared_ptr<MatchStmt>& m) {
    TypePtr valueType = checkExpr(m->value);
    result_.matchTypes[m.get()] = valueType;
    bool wildcard = false;
    std::set<std::string> covered;

    for (const CaseClause& clause : m->cases) {
        const CasePattern& p = clause.pattern;
        switch (p.kind) {
            case PatternKind::Wildcard:
                wildcard = true;
                break;
            case PatternKind::Binding:
                wildcard = true;
                break;
            case PatternKind::Literal: {
                TypePtr lit = checkExpr(p.literal);
                if (!comparable(lit, valueType)) {
                    error(p.literal ? p.literal->loc : m->loc, "MK3016",
                          "The case pattern has type '" + typeToString(lit) +
                              "' but the matched value has type '" + typeToString(valueType) +
                              "'.");
                }
                break;
            }
            case PatternKind::Range: {
                TypePtr lo = checkExpr(p.literal);
                TypePtr hi = checkExpr(p.rangeHigh);
                if (!isNumericType(valueType) || !isNumericType(lo) || !isNumericType(hi)) {
                    error(p.literal ? p.literal->loc : m->loc, "MK3016",
                          "A range pattern requires numeric bounds, found '" +
                              typeToString(valueType) + "'.");
                }
                break;
            }
            case PatternKind::EnumVariant: {
                Symbol sym;
                if (!lookup(p.enumType, sym) || sym.kind != Symbol::Kind::EnumType) {
                    error(m->loc, "MK3016", "Unknown enum type '" + p.enumType + "' in case pattern.",
                          "Write 'case EnumName.Variant:'.");
                    break;
                }
                if (!sameType(sym.enumInfo->selfType, valueType)) {
                    error(m->loc, "MK3016",
                          "The case pattern uses enum '" + sym.enumInfo->name +
                              "' but the matched value has type '" + typeToString(valueType) + "'.");
                    break;
                }
                if (sym.enumInfo->findVariant(p.variant) == nullptr) {
                    error(m->loc, "MK3016",
                          "Enum '" + sym.enumInfo->name + "' has no variant '" + p.variant + "'.");
                    break;
                }
                covered.insert(p.enumType + "." + p.variant);
                break;
            }
        }

        pushScope();
        if (p.kind == PatternKind::Binding) {
            bindSymbol(p.bindingName, valueType, false, false,
                       clause.body ? clause.body->loc : m->loc);
        }
        checkBlock(clause.body);
        popScope();
    }
    if (m->defaultBlock) checkBlock(m->defaultBlock);

    if (m->defaultBlock != nullptr || wildcard) {
        result_.matchExhaustive[m.get()] = true;
        return;
    }
    if (isEnumType(valueType)) {
        const EnumInfo* info = nullptr;
        for (const EnumInfo& e : enumPool_) {
            if (e.selfType && e.selfType->decl == valueType->decl) {
                info = &e;
                break;
            }
        }
        if (info) {
            std::string missing;
            for (const VariantInfo& v : info->variants) {
                if (covered.count(info->name + "." + v.name) == 0) {
                    if (!missing.empty()) missing += ", ";
                    missing += info->name + "." + v.name;
                }
            }
            if (missing.empty()) result_.matchExhaustive[m.get()] = true;
            if (!missing.empty()) {
                error(m->loc, "MK3026", "The 'match' is not exhaustive: missing " + missing + ".",
                      "Add the missing case(s), or a 'default:' block.");
            }
        }
        return;
    }
    error(m->loc, "MK3026", "The 'match' is not exhaustive.",
          "Add a 'default:' block, or a 'case _:' pattern.");
}

void Analyzer::checkLet(const std::shared_ptr<LetStmt>& l) {
    TypePtr declared = l->type ? resolveType(l->type, currentModule_) : nullptr;
    TypePtr inferred;
    if (l->init) inferred = checkExpr(l->init);

    TypePtr type = declared;
    if (declared) {
        if (l->init) requireConvertible(l->init, declared, "'" + l->name + "'");
    } else if (inferred && !isErrorType(inferred)) {
        type = inferred;
    } else if (l->init) {
        error(l->loc, "MK3028", "Cannot infer the type of '" + l->name + "'.",
              "Add a type annotation: 'let " + l->name + ": i32 = <value>'.");
        type = makeErrorType();
    } else {
        error(l->loc, "MK3028", "Variable '" + l->name + "' has neither a type nor an initialiser.",
              "Write 'var " + l->name + ": i32' or 'let " + l->name + " = <value>'.");
        type = makeErrorType();
    }
    result_.letTypes[l.get()] = type;
    bindSymbol(l->name, type, l->isVar, l->isConst, l->loc);
}

void Analyzer::checkAssign(const std::shared_ptr<AssignStmt>& a) {
    if (!a->target) return;
    TypePtr target = checkExpr(a->target);
    TypePtr value = checkExpr(a->value);

    if (a->target->kind == ExprKind::Ident) {
        const std::string& name = std::static_pointer_cast<IdentExpr>(a->target)->name;
        Symbol sym;
        if (lookup(name, sym)) {
            if (sym.kind == Symbol::Kind::Variable && !sym.mutableBinding) {
                error(a->loc, "MK3005", "'" + name + "' is immutable.",
                      sym.isConstBinding ? std::string("A 'const' cannot be reassigned.")
                                         : std::string("Declare it with 'var' to allow assignment."));
            } else if (sym.kind != Symbol::Kind::Variable) {
                error(a->loc, "MK3005", "'" + name + "' is not an assignable variable.");
            }
        }
    } else if (!isLValue(a->target)) {
        error(a->loc, "MK3005",
              "The left hand side of an assignment must be a variable, field or element.");
    }

    if (a->op != Tok::Assign) {
        bool ok = isNumericType(target) && isNumericType(value);
        if (a->op == Tok::PlusEq) {
            ok = ok || (isStringType(target) && isStringType(value));
        }
        if (!ok) {
            error(a->loc, "MK3017",
                  "Operator '" + std::string(tokName(a->op)) + "' is not defined for '" +
                      typeToString(target) + "' and '" + typeToString(value) + "'.");
            return;
        }
    }
    requireConvertible(a->value, target, "assignment to " + exprLabel(a->target));
}

bool Analyzer::stmtAlwaysReturns(const StmtPtr& s) const {
    if (!s) return false;
    switch (s->kind) {
        case StmtKind::Return:
            return true;
        case StmtKind::If: {
            auto i = std::static_pointer_cast<IfStmt>(s);
            if (!i->elseBlock) return false;
            if (!blockAlwaysReturns(i->thenBlock)) return false;
            for (const auto& branch : i->elifs) {
                if (!blockAlwaysReturns(branch.second)) return false;
            }
            return blockAlwaysReturns(i->elseBlock);
        }
        case StmtKind::Match: {
            auto m = std::static_pointer_cast<MatchStmt>(s);
            auto exhaustive = result_.matchExhaustive.find(m.get());
            if (exhaustive == result_.matchExhaustive.end() || !exhaustive->second) return false;
            if (m->defaultBlock && !blockAlwaysReturns(m->defaultBlock)) return false;
            for (const CaseClause& clause : m->cases) {
                if (!blockAlwaysReturns(clause.body)) return false;
            }
            return true;
        }
        default:
            return false;  // loops may execute zero times
    }
}

bool Analyzer::blockAlwaysReturns(const BlockPtr& b) const {
    if (!b) return false;
    for (const StmtPtr& s : b->stmts) {
        if (stmtAlwaysReturns(s)) return true;
    }
    return false;
}

}  // namespace mkod
