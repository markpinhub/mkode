// sema_generics.cpp - MKOD 1.0.5 stage 1: generic functions
//
// A generic declaration (`fn max_of<T>(a: T, b: T) -> T`) is a template: it is
// never emitted. Every call site is monomorphized: the analyzer unifies the
// declared parameter types with the argument types, builds the substitution
// (T -> i32, ...), deep-clones the declaration so the instance owns its AST
// nodes, registers the instance as an ordinary function and checks its body
// with the substitution in scope. Both backends then see a plain function.
#include "analyzer.hpp"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

namespace mkod {

namespace {

// Type with every TypeParam replaced by its substitution.
TypePtr substituteType(const TypePtr& t, const std::unordered_map<std::string, TypePtr>& subst) {
    if (!t) return t;
    switch (t->kind) {
        case TypeKind::TypeParam: {
            auto it = subst.find(t->name);
            return it == subst.end() ? t : it->second;
        }
        case TypeKind::Pointer:
            return makePointerType(substituteType(t->elem, subst));
        case TypeKind::Reference:
            return makeReferenceType(substituteType(t->elem, subst));
        case TypeKind::Range:
            return makeRangeType(substituteType(t->elem, subst));
        case TypeKind::Box:
            return makeBoxType(substituteType(t->elem, subst));
        case TypeKind::Rc:
            return makeRcType(substituteType(t->elem, subst));
        case TypeKind::Weak:
            return makeWeakType(substituteType(t->elem, subst));
        case TypeKind::Option:
            return makeOptionType(substituteType(t->elem, subst));
        case TypeKind::Result:
            return makeResultType(substituteType(t->elem, subst),
                                  substituteType(t->elem2, subst));
        case TypeKind::Array:
            return makeArrayType(substituteType(t->elem, subst), t->arraySize);
        case TypeKind::Function: {
            std::vector<TypePtr> params;
            for (const TypePtr& p : t->fnParams) params.push_back(substituteType(p, subst));
            return makeFunctionType(params, substituteType(t->fnRet, subst));
        }
        default:
            return t;
    }
}

ExprPtr cloneExpr(const ExprPtr& e);
StmtPtr cloneStmt(const StmtPtr& s);
BlockPtr cloneBlock(const BlockPtr& b);

// Deep clone of a declaration body. Sema keys every per-expression fact on the
// node address, so an instance must own its own nodes. Type expressions are
// immutable during analysis and are shared.
ExprPtr cloneExpr(const ExprPtr& e) {
    if (!e) return nullptr;
    switch (e->kind) {
        case ExprKind::Int:
            return std::make_shared<IntLitExpr>(*std::static_pointer_cast<IntLitExpr>(e));
        case ExprKind::Float:
            return std::make_shared<FloatLitExpr>(*std::static_pointer_cast<FloatLitExpr>(e));
        case ExprKind::Bool:
            return std::make_shared<BoolLitExpr>(*std::static_pointer_cast<BoolLitExpr>(e));
        case ExprKind::Char:
            return std::make_shared<CharLitExpr>(*std::static_pointer_cast<CharLitExpr>(e));
        case ExprKind::Null:
            return std::make_shared<NullLitExpr>(*std::static_pointer_cast<NullLitExpr>(e));
        case ExprKind::String:
            return std::make_shared<StringLitExpr>(*std::static_pointer_cast<StringLitExpr>(e));
        case ExprKind::Ident:
            return std::make_shared<IdentExpr>(*std::static_pointer_cast<IdentExpr>(e));
        case ExprKind::Self:
            return std::make_shared<SelfExpr>(*std::static_pointer_cast<SelfExpr>(e));
        case ExprKind::InterpString: {
            auto in = std::static_pointer_cast<InterpStringExpr>(e);
            auto out = std::make_shared<InterpStringExpr>();
            out->loc = in->loc;
            out->text = in->text;
            for (const ExprPtr& part : in->exprs) out->exprs.push_back(cloneExpr(part));
            return out;
        }
        case ExprKind::Unary: {
            auto in = std::static_pointer_cast<UnaryExpr>(e);
            auto out = std::make_shared<UnaryExpr>();
            out->loc = in->loc;
            out->op = in->op;
            out->operand = cloneExpr(in->operand);
            return out;
        }
        case ExprKind::Binary: {
            auto in = std::static_pointer_cast<BinaryExpr>(e);
            auto out = std::make_shared<BinaryExpr>();
            out->loc = in->loc;
            out->op = in->op;
            out->lhs = cloneExpr(in->lhs);
            out->rhs = cloneExpr(in->rhs);
            return out;
        }
        case ExprKind::Call: {
            auto in = std::static_pointer_cast<CallExpr>(e);
            auto out = std::make_shared<CallExpr>();
            out->loc = in->loc;
            out->callee = cloneExpr(in->callee);
            out->argNames = in->argNames;
            for (const ExprPtr& a : in->args) out->args.push_back(cloneExpr(a));
            return out;
        }
        case ExprKind::Index: {
            auto in = std::static_pointer_cast<IndexExpr>(e);
            auto out = std::make_shared<IndexExpr>();
            out->loc = in->loc;
            out->base = cloneExpr(in->base);
            out->index = cloneExpr(in->index);
            return out;
        }
        case ExprKind::Member: {
            auto in = std::static_pointer_cast<MemberExpr>(e);
            auto out = std::make_shared<MemberExpr>();
            out->loc = in->loc;
            out->name = in->name;
            out->base = cloneExpr(in->base);
            return out;
        }
        case ExprKind::Cast: {
            auto in = std::static_pointer_cast<CastExpr>(e);
            auto out = std::make_shared<CastExpr>();
            out->loc = in->loc;
            out->type = in->type;
            out->expr = cloneExpr(in->expr);
            return out;
        }
        case ExprKind::StructInit: {
            auto in = std::static_pointer_cast<StructInitExpr>(e);
            auto out = std::make_shared<StructInitExpr>();
            out->loc = in->loc;
            out->typeName = in->typeName;
            for (const FieldInit& f : in->fields) {
                FieldInit copy;
                copy.name = f.name;
                copy.value = cloneExpr(f.value);
                out->fields.push_back(copy);
            }
            return out;
        }
        case ExprKind::Try: {   // MKOD 1.0.5 stage 4: `expr?`
            auto in = std::static_pointer_cast<TryExpr>(e);
            auto out = std::make_shared<TryExpr>();
            out->loc = in->loc;
            out->expr = cloneExpr(in->expr);
            return out;
        }
        case ExprKind::Await: {   // MKOD 1.0.5 stage 8: `await expr` in a generic body
            auto in = std::static_pointer_cast<AwaitExpr>(e);
            auto out = std::make_shared<AwaitExpr>();
            out->loc = in->loc;
            out->expr = cloneExpr(in->expr);
            return out;
        }
        case ExprKind::Lambda: {   // MKOD 1.0.5 stage 5: a lambda inside a generic body
            auto in = std::static_pointer_cast<LambdaExpr>(e);
            auto out = std::make_shared<LambdaExpr>();
            out->loc = in->loc;
            out->params = in->params;   // names plus shared type expressions
            out->retType = in->retType;
            out->body = cloneBlock(in->body);
            return out;
        }
    }
    return nullptr;
}
StmtPtr cloneStmt(const StmtPtr& s) {
    if (!s) return nullptr;
    switch (s->kind) {
        case StmtKind::Let: {
            auto in = std::static_pointer_cast<LetStmt>(s);
            auto out = std::make_shared<LetStmt>();
            out->loc = in->loc;
            out->isVar = in->isVar;
            out->isConst = in->isConst;
            out->name = in->name;
            out->type = in->type;
            out->init = cloneExpr(in->init);
            return out;
        }
        case StmtKind::ExprStmt: {
            auto in = std::static_pointer_cast<ExprStmt>(s);
            auto out = std::make_shared<ExprStmt>();
            out->loc = in->loc;
            out->expr = cloneExpr(in->expr);
            return out;
        }
        case StmtKind::Assign: {
            auto in = std::static_pointer_cast<AssignStmt>(s);
            auto out = std::make_shared<AssignStmt>();
            out->loc = in->loc;
            out->op = in->op;
            out->target = cloneExpr(in->target);
            out->value = cloneExpr(in->value);
            return out;
        }
        case StmtKind::If: {
            auto in = std::static_pointer_cast<IfStmt>(s);
            auto out = std::make_shared<IfStmt>();
            out->loc = in->loc;
            out->cond = cloneExpr(in->cond);
            out->thenBlock = cloneBlock(in->thenBlock);
            out->elseBlock = cloneBlock(in->elseBlock);
            for (const auto& branch : in->elifs) {
                out->elifs.emplace_back(cloneExpr(branch.first), cloneBlock(branch.second));
            }
            return out;
        }
        case StmtKind::While: {
            auto in = std::static_pointer_cast<WhileStmt>(s);
            auto out = std::make_shared<WhileStmt>();
            out->loc = in->loc;
            out->cond = cloneExpr(in->cond);
            out->body = cloneBlock(in->body);
            return out;
        }
        case StmtKind::For: {
            auto in = std::static_pointer_cast<ForStmt>(s);
            auto out = std::make_shared<ForStmt>();
            out->loc = in->loc;
            out->init = cloneStmt(in->init);
            out->cond = cloneExpr(in->cond);
            out->step = cloneStmt(in->step);
            out->body = cloneBlock(in->body);
            return out;
        }
        case StmtKind::ForIn: {
            auto in = std::static_pointer_cast<ForInStmt>(s);
            auto out = std::make_shared<ForInStmt>();
            out->loc = in->loc;
            out->varName = in->varName;
            out->iterable = cloneExpr(in->iterable);
            out->body = cloneBlock(in->body);
            return out;
        }
        case StmtKind::Return: {
            auto in = std::static_pointer_cast<ReturnStmt>(s);
            auto out = std::make_shared<ReturnStmt>();
            out->loc = in->loc;
            out->value = cloneExpr(in->value);
            return out;
        }
        case StmtKind::Break: {
            auto out = std::make_shared<BreakStmt>();
            out->loc = s->loc;
            return out;
        }
        case StmtKind::Continue: {
            auto out = std::make_shared<ContinueStmt>();
            out->loc = s->loc;
            return out;
        }
        case StmtKind::Defer: {
            auto in = std::static_pointer_cast<DeferStmt>(s);
            auto out = std::make_shared<DeferStmt>();
            out->loc = in->loc;
            out->stmt = cloneStmt(in->stmt);
            return out;
        }
        case StmtKind::Match: {
            auto in = std::static_pointer_cast<MatchStmt>(s);
            auto out = std::make_shared<MatchStmt>();
            out->loc = in->loc;
            out->value = cloneExpr(in->value);
            out->defaultBlock = cloneBlock(in->defaultBlock);
            for (const CaseClause& clause : in->cases) {
                CaseClause copy;
                copy.pattern = clause.pattern;
                copy.pattern.literal = cloneExpr(clause.pattern.literal);
                copy.pattern.rangeHigh = cloneExpr(clause.pattern.rangeHigh);
                copy.body = cloneBlock(clause.body);
                out->cases.push_back(copy);
            }
            return out;
        }
        case StmtKind::Block:
            break;   // a bare block is not a statement node in MKOD's AST
    }
    return nullptr;
}

BlockPtr cloneBlock(const BlockPtr& b) {
    if (!b) return nullptr;
    auto out = std::make_shared<Block>();
    out->loc = b->loc;
    for (const StmtPtr& st : b->stmts) out->stmts.push_back(cloneStmt(st));
    return out;
}

FuncDeclPtr cloneFuncDecl(const FuncDecl* fd) {
    if (!fd) return nullptr;
    auto out = std::make_shared<FuncDecl>();
    out->loc = fd->loc;
    out->name = fd->name;
    out->typeParams = fd->typeParams;
    for (const Param& p : fd->params) {
        Param copy;
        copy.name = p.name;
        copy.type = p.type;
        out->params.push_back(copy);
    }
    out->retType = fd->retType;
    out->body = cloneBlock(fd->body);
    out->isExtern = fd->isExtern;
    out->isMethod = fd->isMethod;
    out->variadic = fd->variadic;
    out->externName = fd->externName;
    out->externAbi = fd->externAbi;
    out->ownerType = fd->ownerType;
    out->isStatic = fd->isStatic;
    out->isPub = fd->isPub;
    return out;
}

}  // namespace
// Mangling for the instance name: i32 -> i32, [i32] -> arr_i32, ptr u8 -> ptr_u8,
// a struct/enum -> its emitName. The result is an identifier.
std::string Analyzer::mangleType(const TypePtr& t) const {
    if (!t) return "void";
    switch (t->kind) {
        case TypeKind::Int: return "i" + std::to_string(t->bits);
        case TypeKind::Uint: return "u" + std::to_string(t->bits);
        case TypeKind::Float: return "f" + std::to_string(t->bits);
        case TypeKind::Bool: return "bool";
        case TypeKind::Char: return "char";
        case TypeKind::String: return "str";
        case TypeKind::Void: return "void";
        case TypeKind::Pointer:
            return t->elem ? ("ptr_" + mangleType(t->elem)) : std::string("ptr");
        case TypeKind::Reference: return "ref_" + mangleType(t->elem);
        case TypeKind::Array: return "arr_" + mangleType(t->elem);
        case TypeKind::Box: return "box_" + mangleType(t->elem);
        case TypeKind::Rc: return "rc_" + mangleType(t->elem);
        case TypeKind::Weak: return "weak_" + mangleType(t->elem);
        case TypeKind::Struct:
        case TypeKind::Enum:
            return t->emitName.empty() ? t->name : t->emitName;
        case TypeKind::Function: {
            std::string out = "fn";
            for (const TypePtr& p : t->fnParams) out += "_" + mangleType(p);
            return out + "_ret_" + mangleType(t->fnRet);
        }
        case TypeKind::TypeParam: return "T_" + t->name;
        default: return "value";
    }
}

// Unifies a declared parameter type (which may contain type parameters) with
// the concrete argument type.
bool Analyzer::unifyType(const TypePtr& pattern, const TypePtr& actual,
                         std::unordered_map<std::string, TypePtr>& subst) const {
    if (!pattern || !actual) return false;
    if (pattern->kind == TypeKind::TypeParam) {
        auto it = subst.find(pattern->name);
        if (it != subst.end()) return sameType(it->second, actual);
        subst[pattern->name] = actual;
        return true;
    }
    if (pattern->kind != actual->kind) return false;
    switch (pattern->kind) {
        case TypeKind::Pointer:
        case TypeKind::Reference:
        case TypeKind::Range:
        case TypeKind::Box:
        case TypeKind::Rc:
        case TypeKind::Weak:
        case TypeKind::Array:
            if (pattern->kind == TypeKind::Array && pattern->arraySize >= 0 &&
                pattern->arraySize != actual->arraySize) {
                return false;
            }
            if (!pattern->elem) return !actual->elem;
            return unifyType(pattern->elem, actual->elem, subst);
        case TypeKind::Function: {
            if (pattern->fnParams.size() != actual->fnParams.size()) return false;
            for (size_t i = 0; i < pattern->fnParams.size(); ++i) {
                if (!unifyType(pattern->fnParams[i], actual->fnParams[i], subst)) return false;
            }
            return unifyType(pattern->fnRet, actual->fnRet, subst);
        }
        default:
            return sameType(pattern, actual);
    }
}
// Creates (or returns the existing) monomorphized instance of a generic
// function for one substitution.
FuncInfo* Analyzer::instantiateGeneric(const FuncInfo* tmpl,
                                       const std::unordered_map<std::string, TypePtr>& subst,
                                       const SourceLoc& loc) {
    if (tmpl == nullptr || tmpl->decl == nullptr || tmpl->ownerModule == nullptr) return nullptr;
    std::string key = tmpl->emitName;
    std::string suffix;
    for (const std::string& tp : tmpl->decl->typeParams) {
        auto it = subst.find(tp);
        if (it == subst.end() || !it->second) return nullptr;
        key += "|" + mangleType(it->second);
        suffix += "__" + mangleType(it->second);
    }
    auto found = genericInstances_.find(key);
    if (found != genericInstances_.end()) return found->second;

    FuncDeclPtr clone = cloneFuncDecl(tmpl->decl);
    clone->typeParams.clear();
    clone->isPub = true;

    FuncInfo info;
    info.name = tmpl->decl->name;
    info.emitName = tmpl->emitName + "__g" + suffix;
    info.isPub = true;
    info.ownerModule = tmpl->ownerModule;
    info.module = tmpl->module;
    info.decl = clone.get();
    info.loc = loc;
    info.typeSubst = subst;
    info.ret = substituteType(tmpl->ret, subst);
    if (!info.ret) info.ret = makeVoidType();
    for (const ParamInfo& p : tmpl->params) {
        ParamInfo pi = p;
        pi.type = substituteType(p.type, subst);
        if (!pi.type) pi.type = makeErrorType();
        info.params.push_back(pi);
    }
    funcPool_.push_back(std::move(info));
    FuncInfo* stored = &funcPool_.back();

    // The clone joins the module's function list so that both backends emit it
    // exactly like a hand-written function.
    const_cast<Module*>(tmpl->module)->funcs.push_back(clone);
    funcByDecl_[clone.get()] = stored;
    genericInstances_[key] = stored;
    pendingInstances_.push_back(stored);
    return stored;
}

TypePtr Analyzer::checkGenericCall(const std::shared_ptr<CallExpr>& c, const FuncInfo* fn,
                                   const StructInfo* owner, bool receiverIsPointer) {
    std::vector<TypePtr> argTypes;
    argTypes.reserve(c->args.size());
    for (const ExprPtr& a : c->args) argTypes.push_back(checkExpr(a));

    const size_t offset = fn->hasSelfParam() ? 1 : 0;
    const size_t fixed = fn->params.size() - offset;
    const size_t given = c->args.size();
    if (given != fixed) {
        error(c->loc, "MK3011",
              "Function '" + fn->name + "' expects " + std::to_string(fixed) +
                  " argument(s), but " + std::to_string(given) + " were given.");
        return makeErrorType();
    }

    std::unordered_map<std::string, TypePtr> subst;
    for (size_t i = 0; i < fixed; ++i) {
        const TypePtr& pattern = fn->params[i + offset].type;
        if (!unifyType(pattern, argTypes[i], subst)) {
            error(c->loc, "MK3012",
                  "Argument " + std::to_string(i + 1) + " of generic '" + fn->name +
                      "' has type '" + typeToString(argTypes[i]) +
                      "', which does not match the parameter type '" + typeToString(pattern) +
                      "'.");
            return makeErrorType();
        }
    }

    // Every declared type parameter must be bound by the arguments.
    for (const std::string& tp : fn->decl->typeParams) {
        if (subst.find(tp) == subst.end()) {
            error(c->loc, "MK3019",
                  "Cannot infer type parameter '" + tp + "' of '" + fn->name +
                      "' from the argument types.",
                  "Pass a value whose type mentions '" + tp + "', for example a parameter of type '" +
                      tp + "'.");
            return makeErrorType();
        }
    }

    FuncInfo* instance = instantiateGeneric(fn, subst, c->loc);
    if (instance == nullptr) return makeErrorType();
    return checkUserCall(c, instance, owner, receiverIsPointer);
}

}  // namespace mkod




