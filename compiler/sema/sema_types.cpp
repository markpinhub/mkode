// sema_types.cpp - type resolution, constants and scopes (MarkK 1.0)
#include "analyzer.hpp"

#include <algorithm>

namespace mkod {

namespace {

std::string joinDots(const std::vector<std::string>& path, size_t from) {
    std::string out;
    for (size_t i = from; i < path.size(); ++i) {
        if (!out.empty()) out += ".";
        out += path[i];
    }
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// Type resolution
// ---------------------------------------------------------------------------
TypePtr Analyzer::resolveType(const TypeExprPtr& te, const ModuleInfo* m) {
    if (!te) return nullptr;
    switch (te->kind) {
        case TypeExprKind::Named: {
            auto nt = std::static_pointer_cast<NamedTypeExpr>(te);
            return resolveNamedType(nt->path, te->loc, m);
        }
        case TypeExprKind::Pointer: {
            auto pt = std::static_pointer_cast<PointerTypeExpr>(te);
            if (!pt->inner) return makePointerType(nullptr);   // bare `ptr` == void*
            TypePtr inner = resolveType(pt->inner, m);
            return makePointerType(inner ? inner : makeErrorType());
        }
        case TypeExprKind::Fn: {
            auto ft = std::static_pointer_cast<FnTypeExpr>(te);
            std::vector<TypePtr> params;
            for (const TypeExprPtr& p : ft->params) {
                TypePtr resolved = resolveType(p, m);
                params.push_back(resolved ? resolved : makeErrorType());
            }
            TypePtr ret = ft->ret ? resolveType(ft->ret, m) : makeVoidType();
            return makeFunctionType(params, ret ? ret : makeErrorType());
        }
        case TypeExprKind::Reference: {
            auto rt = std::static_pointer_cast<ReferenceTypeExpr>(te);
            TypePtr inner = resolveType(rt->inner, m);
            return makeReferenceType(inner ? inner : makeErrorType());
        }
        case TypeExprKind::Array: {
            auto at = std::static_pointer_cast<ArrayTypeExpr>(te);
            TypePtr elem = resolveType(at->elem, m);
            long long size = -1;
            if (at->size) {
                if (!constInt(at->size, size) || size <= 0) {
                    error(at->size->loc, "MK3033",
                          "The length of a fixed-size array must be a positive constant integer.");
                    size = -1;
                }
            }
            return makeArrayType(elem ? elem : makeErrorType(), size);
        }
    }
    return makeErrorType();
}

TypePtr Analyzer::resolveNamedType(const std::vector<std::string>& path, const SourceLoc& loc,
                                   const ModuleInfo* m) {
    if (path.empty()) return nullptr;
    Symbol sym;
    if (path.size() == 1) {
        TypePtr builtin;
        if (isBuiltinTypeName(path[0], builtin)) return builtin;
        if (lookupInModule(m, path[0], sym, false)) {
            if (sym.kind == Symbol::Kind::StructType) return sym.structInfo->selfType;
            if (sym.kind == Symbol::Kind::EnumType) return sym.enumInfo->selfType;
        }
        if (m) {
            for (const ModuleInfo* imp : m->imports) {
                if (lookupInModule(imp, path[0], sym, true)) {
                    if (sym.kind == Symbol::Kind::StructType) return sym.structInfo->selfType;
                    if (sym.kind == Symbol::Kind::EnumType) return sym.enumInfo->selfType;
                }
            }
        }
        error(loc, "MK3004", "Unknown type '" + path[0] + "'.",
              "Check the spelling, or import the module that declares it.");
        return nullptr;
    }

    // Qualified name: `module.Type` or `alias.Type`.
    const std::vector<std::string> modulePath(path.begin(), path.end() - 1);
    const std::string typeName = path.back();
    const ModuleInfo* target = nullptr;
    if (m && m->mod && m->mod->name == joinDots(modulePath, 0)) target = m;
    if (!target && m) {
        target = m->findImport(joinDots(modulePath, 0));
        if (!target && modulePath.size() == 1) target = m->findImport(modulePath[0]);
    }
    if (target && lookupInModule(target, typeName, sym, target != m)) {
        if (sym.kind == Symbol::Kind::StructType) return sym.structInfo->selfType;
        if (sym.kind == Symbol::Kind::EnumType) return sym.enumInfo->selfType;
    }
    error(loc, "MK3004", "Unknown type '" + joinDots(path, 0) + "'.");
    return nullptr;
}

bool Analyzer::constInt(const ExprPtr& e, long long& out) {
    if (!e) return false;
    switch (e->kind) {
        case ExprKind::Int:
            out = std::static_pointer_cast<IntLitExpr>(e)->value;
            return true;
        case ExprKind::Char:
            out = static_cast<long long>(std::static_pointer_cast<CharLitExpr>(e)->value);
            return true;
        case ExprKind::Unary: {
            auto u = std::static_pointer_cast<UnaryExpr>(e);
            long long v = 0;
            if (!constInt(u->operand, v)) return false;
            switch (u->op) {
                case Tok::Minus: out = -v; return true;
                case Tok::Plus: out = v; return true;
                case Tok::Tilde: out = ~v; return true;
                default: return false;
            }
        }
        case ExprKind::Binary: {
            auto b = std::static_pointer_cast<BinaryExpr>(e);
            long long l = 0;
            long long r = 0;
            if (!constInt(b->lhs, l) || !constInt(b->rhs, r)) return false;
            switch (b->op) {
                case Tok::Plus: out = l + r; return true;
                case Tok::Minus: out = l - r; return true;
                case Tok::Star: out = l * r; return true;
                case Tok::Slash: if (r == 0) return false; out = l / r; return true;
                case Tok::Percent: if (r == 0) return false; out = l % r; return true;
                case Tok::Shl: out = l << r; return true;
                case Tok::Shr: out = l >> r; return true;
                case Tok::Amp: out = l & r; return true;
                case Tok::Pipe: out = l | r; return true;
                case Tok::Caret: out = l ^ r; return true;
                default: return false;
            }
        }
        case ExprKind::Ident: {
            const std::string& name = std::static_pointer_cast<IdentExpr>(e)->name;
            Symbol sym;
            if (lookup(name, sym) && sym.global && sym.global->hasConstValue) {
                out = sym.global->constValue;
                return true;
            }
            return false;
        }
        default:
            return false;
    }
}

// ---------------------------------------------------------------------------
// Scopes
// ---------------------------------------------------------------------------
void Analyzer::bindSymbol(const std::string& name, const TypePtr& type, bool mut, bool isConst,
                          const SourceLoc& loc) {
    Symbol sym;
    sym.kind = Symbol::Kind::Variable;
    sym.type = type;
    sym.mutableBinding = mut;
    sym.isConstBinding = isConst;
    sym.loc = loc;
    declareLocal(name, sym);
}

void Analyzer::declareLocal(const std::string& name, const Symbol& sym) {
    if (scopes_.empty()) return;
    auto& scope = scopes_.back();
    if (scope.count(name) != 0) {
        error(sym.loc, "MK3014", "'" + name + "' is already declared in this scope.",
              "Use a different name, or assign to the existing binding instead.");
        return;
    }
    scope[name] = sym;
}

bool Analyzer::lookupLocal(const std::string& name, Symbol& out) const {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        auto found = it->find(name);
        if (found != it->end()) {
            out = found->second;
            return true;
        }
    }
    return false;
}

bool Analyzer::lookupInModule(const ModuleInfo* m, const std::string& name, Symbol& out,
                              bool pubOnly) const {
    if (!m) return false;
    auto s = m->structs.find(name);
    if (s != m->structs.end() && (!pubOnly || s->second->isPub)) {
        out = Symbol{};
        out.kind = Symbol::Kind::StructType;
        out.structInfo = s->second;
        out.type = s->second->selfType;
        out.loc = s->second->loc;
        return true;
    }
    auto e = m->enums.find(name);
    if (e != m->enums.end() && (!pubOnly || e->second->isPub)) {
        out = Symbol{};
        out.kind = Symbol::Kind::EnumType;
        out.enumInfo = e->second;
        out.type = e->second->selfType;
        out.loc = e->second->loc;
        return true;
    }
    auto f = m->funcs.find(name);
    if (f != m->funcs.end() && (!pubOnly || f->second->isPub)) {
        out = Symbol{};
        out.kind = Symbol::Kind::Function;
        out.func = f->second;
        out.loc = f->second->loc;
        return true;
    }
    auto g = m->globals.find(name);
    if (g != m->globals.end() && (!pubOnly || g->second->isPub)) {
        out = Symbol{};
        out.kind = Symbol::Kind::Variable;
        out.global = g->second;
        out.type = g->second->type;
        out.mutableBinding = g->second->isVar;
        out.isConstBinding = g->second->isConst;
        out.loc = g->second->loc;
        return true;
    }
    return false;
}

bool Analyzer::lookup(const std::string& name, Symbol& out) const {
    if (lookupLocal(name, out)) return true;
    if (lookupInModule(currentModule_, name, out, false)) return true;
    if (currentModule_) {
        auto alias = currentModule_->importAliases.find(name);
        if (alias != currentModule_->importAliases.end()) {
            out = Symbol{};
            out.kind = Symbol::Kind::Module;
            out.module = alias->second;
            return true;
        }
        for (const ModuleInfo* imp : currentModule_->imports) {
            if (lookupInModule(imp, name, out, true)) return true;
        }
    }
    return false;
}

}  // namespace mkod

