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
// MKOD 1.0.3: "did you mean ..." suggestions (Levenshtein distance)
// ---------------------------------------------------------------------------
int editDistance(const std::string& a, const std::string& b) {
    const size_t n = a.size();
    const size_t m = b.size();
    std::vector<int> previous(m + 1), current(m + 1);
    for (size_t j = 0; j <= m; ++j) previous[j] = static_cast<int>(j);
    for (size_t i = 1; i <= n; ++i) {
        current[0] = static_cast<int>(i);
        for (size_t j = 1; j <= m; ++j) {
            const int cost = a[i - 1] == b[j - 1] ? 0 : 1;
            const int del = previous[j] + 1;
            const int ins = current[j - 1] + 1;
            const int sub = previous[j - 1] + cost;
            current[j] = std::min(del, std::min(ins, sub));
        }
        previous.swap(current);
    }
    return previous[m];
}

std::string suggestName(const std::string& name, const std::vector<std::string>& candidates) {
    if (name.empty()) return std::string();
    // A name of length n accepts at most n/2 + 1 edits, at least 1.
    int best = static_cast<int>(name.size() / 2) + 1;
    if (best < 1) best = 1;
    std::string bestName;
    for (const std::string& c : candidates) {
        if (c.empty() || c == name) continue;
        const int d = editDistance(name, c);
        if (d <= best) {
            // Prefer the closest; break ties on the alphabetically first name
            // so diagnostics stay deterministic across platforms.
            if (bestName.empty() || d < best || c < bestName) {
                best = d;
                bestName = c;
            }
        }
    }
    return bestName;
}

std::string suggestionHint(const std::string& name, const std::vector<std::string>& candidates) {
    const std::string hit = suggestName(name, candidates);
    if (hit.empty()) return std::string();
    return "Did you mean '" + hit + "'?";
}

// ---------------------------------------------------------------------------
// MKOD 1.0.3: candidate name lists fed to suggestionHint()
// ---------------------------------------------------------------------------
namespace {

const std::vector<std::string>& builtinTypeNames() {
    static const std::vector<std::string> names = {
        "void", "bool", "char", "byte", "i8", "i16", "i32", "i64", "int", "isize",
        "u8", "u16", "u32", "u64", "uint", "usize", "f32", "float", "f64", "double",
        "str", "string", "ptr", "ref"};
    return names;
}

}  // namespace

std::vector<std::string> Analyzer::localCandidates() const {
    std::vector<std::string> out;
    for (const auto& scope : scopes_) {
        for (const auto& entry : scope) out.push_back(entry.first);
    }
    return out;
}

std::vector<std::string> Analyzer::moduleCandidates(const ModuleInfo* m) const {
    std::vector<std::string> out;
    if (!m) return out;
    const bool pubOnly = m != currentModule_;
    for (const auto& f : m->funcs) {
        if (!pubOnly || f.second->isPub) out.push_back(f.first);
    }
    for (const auto& s : m->structs) {
        if (!pubOnly || s.second->isPub) out.push_back(s.first);
    }
    for (const auto& e : m->enums) {
        if (!pubOnly || e.second->isPub) out.push_back(e.first);
    }
    for (const auto& i : m->interfaces) {
        if (!pubOnly || i.second->isPub) out.push_back(i.first);
    }
    for (const auto& g : m->globals) {
        if (!pubOnly || g.second->isPub) out.push_back(g.first);
    }
    for (const auto& a : m->importAliases) out.push_back(a.first);
    return out;
}

std::vector<std::string> Analyzer::visibleCandidates() const {
    std::vector<std::string> out = localCandidates();
    if (currentModule_) {
        const std::vector<std::string> own = moduleCandidates(currentModule_);
        out.insert(out.end(), own.begin(), own.end());
        for (const ModuleInfo* imp : currentModule_->imports) {
            const std::vector<std::string> more = moduleCandidates(imp);
            out.insert(out.end(), more.begin(), more.end());
        }
    }
    const std::vector<std::string>& builtins = builtinTypeNames();
    out.insert(out.end(), builtins.begin(), builtins.end());
    return out;
}

std::vector<std::string> Analyzer::typeCandidates() const {
    std::vector<std::string> out = builtinTypeNames();
    if (currentModule_) {
        for (const auto& s : currentModule_->structs) out.push_back(s.first);
        for (const auto& e : currentModule_->enums) out.push_back(e.first);
        for (const ModuleInfo* imp : currentModule_->imports) {
            for (const auto& s : imp->structs) {
                if (s.second->isPub) out.push_back(s.first);
            }
            for (const auto& e : imp->enums) {
                if (e.second->isPub) out.push_back(e.first);
            }
        }
    }
    return out;
}

std::vector<std::string> Analyzer::memberCandidates(const StructInfo* info) const {
    std::vector<std::string> out;
    if (!info) return out;
    for (const FieldInfo& f : info->fields) out.push_back(f.name);
    for (const MethodInfo& m : info->methods) out.push_back(m.name);
    return out;
}

// ---------------------------------------------------------------------------
// Type resolution
// ---------------------------------------------------------------------------
TypePtr Analyzer::resolveType(const TypeExprPtr& te, const ModuleInfo* m) {
    if (!te) return nullptr;
    switch (te->kind) {
        case TypeExprKind::Named: {
            auto nt = std::static_pointer_cast<NamedTypeExpr>(te);
            if (!nt->typeArgs.empty()) {
                // MKOD 1.0.5 stage 4: the built-in generic types.
                const bool isOption = nt->path.size() == 1 && nt->path[0] == "Option";
                const bool isResult = nt->path.size() == 1 && nt->path[0] == "Result";
                const bool isBox = nt->path.size() == 1 && nt->path[0] == "Box";
                const bool isRc = nt->path.size() == 1 && nt->path[0] == "Rc";
                const bool isWeak = nt->path.size() == 1 && nt->path[0] == "Weak";
                if (isBox || isRc || isWeak) {
                    if (nt->typeArgs.size() != 1) {
                        error(te->loc, "MK3045",
                              "'" + nt->path[0] + "' takes exactly one type argument.",
                              "Write '" + nt->path[0] + "<i32>'.");
                        return makeErrorType();
                    }
                    TypePtr inner = resolveType(nt->typeArgs[0], m);
                    if (!inner) inner = makeErrorType();
                    if (isBox) return makeBoxType(inner);
                    if (isRc) return makeRcType(inner);
                    return makeWeakType(inner);
                }
                if (isOption) {
                    if (nt->typeArgs.size() != 1) {
                        error(te->loc, "MK3045", "'Option' takes exactly one type argument.",
                              "Write 'Option<i32>'.");
                        return makeErrorType();
                    }
                    TypePtr inner = resolveType(nt->typeArgs[0], m);
                    return makeOptionType(inner ? inner : makeErrorType());
                }
                if (isResult) {
                    if (nt->typeArgs.size() != 2) {
                        error(te->loc, "MK3045", "'Result' takes exactly two type arguments.",
                              "Write 'Result<i32, str>'.");
                        return makeErrorType();
                    }
                    TypePtr okType = resolveType(nt->typeArgs[0], m);
                    TypePtr errType = resolveType(nt->typeArgs[1], m);
                    return makeResultType(okType ? okType : makeErrorType(),
                                          errType ? errType : makeErrorType());
                }
                error(te->loc, "MK3045",
                      "Type '" + nt->path.back() + "' does not take type arguments.",
                      "Only 'Option<T>', 'Result<T, E>', 'Box<T>', 'Rc<T>' and 'Weak<T>' are "
                      "generic types.");
                return makeErrorType();
            }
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
        // MKOD 1.0.5 stage 1: a type parameter of the declaration being resolved.
        auto typeParam = typeParamScope_.find(path[0]);
        if (typeParam != typeParamScope_.end()) return typeParam->second;
        if (lookupInModule(m, path[0], sym, false)) {
            if (sym.kind == Symbol::Kind::StructType) return sym.structInfo->selfType;
            if (sym.kind == Symbol::Kind::EnumType) return sym.enumInfo->selfType;
            if (sym.kind == Symbol::Kind::InterfaceType) return sym.interfaceInfo->selfType;
        }
        if (m) {
            for (const ModuleInfo* imp : m->imports) {
                if (lookupInModule(imp, path[0], sym, true)) {
                    m->usedImports.insert(imp);  // MK7003
                    if (sym.kind == Symbol::Kind::StructType) return sym.structInfo->selfType;
                    if (sym.kind == Symbol::Kind::EnumType) return sym.enumInfo->selfType;
                    if (sym.kind == Symbol::Kind::InterfaceType) return sym.interfaceInfo->selfType;
                }
            }
        }
        std::string hint = "Check the spelling, or import the module that declares it.";
        const std::string suggestion = suggestionHint(path[0], typeCandidates());
        if (!suggestion.empty()) hint += " " + suggestion;
        error(loc, "MK3004", "Unknown type '" + path[0] + "'.", hint);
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
    if (target && target != m) m->usedImports.insert(target);  // MK7003
    if (target && lookupInModule(target, typeName, sym, target != m)) {
        if (sym.kind == Symbol::Kind::StructType) return sym.structInfo->selfType;
        if (sym.kind == Symbol::Kind::EnumType) return sym.enumInfo->selfType;
        if (sym.kind == Symbol::Kind::InterfaceType) return sym.interfaceInfo->selfType;
    }
    // MKOD 1.0.3: suggest the closest type declared by that module.
    std::vector<std::string> candidates;
    if (target) {
        for (const auto& s : target->structs) {
            if (target == m || s.second->isPub) candidates.push_back(s.first);
        }
        for (const auto& e : target->enums) {
            if (target == m || e.second->isPub) candidates.push_back(e.first);
        }
    } else if (m) {
        for (const auto& s : m->structs) candidates.push_back(s.first);
        for (const auto& e : m->enums) candidates.push_back(e.first);
        for (const ModuleInfo* imp : m->imports) {
            for (const auto& s : imp->structs) {
                if (s.second->isPub) candidates.push_back(s.first);
            }
            for (const auto& e : imp->enums) {
                if (e.second->isPub) candidates.push_back(e.first);
            }
        }
    }
    error(loc, "MK3004", "Unknown type '" + joinDots(path, 0) + "'.",
          suggestionHint(typeName, candidates));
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
                          const SourceLoc& loc, bool isLocal) {
    Symbol sym;
    sym.kind = Symbol::Kind::Variable;
    sym.type = type;
    sym.mutableBinding = mut;
    sym.isConstBinding = isConst;
    sym.isLocal = isLocal;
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

// MKOD 1.0.3: when a scope ends, every local declared in it that was never
// read is reported as MK7002. Names starting with '_' opt out, which is the
// documented way to silence the warning for intentionally unused bindings.
void Analyzer::popScope() {
    if (scopes_.empty()) return;
    const auto scope = std::move(scopes_.back());
    scopes_.pop_back();
    for (const auto& entry : scope) {
        const Symbol& sym = entry.second;
        if (!sym.isLocal || sym.used) continue;
        if (!entry.first.empty() && entry.first[0] == '_') continue;
        warn(sym.loc, "MK7002", "Local variable '" + entry.first + "' is never used.",
             "Use it, remove it, or prefix the name with '_' to silence this warning.");
    }
}

bool Analyzer::lookupLocal(const std::string& name, Symbol& out) const {
    // MKOD 1.0.5 stage 5: remember which scope the name was found in so that a
    // lambda body can tell its own locals from the enclosing function's.
    for (size_t i = scopes_.size(); i > 0; --i) {
        auto found = scopes_[i - 1].find(name);
        if (found != scopes_[i - 1].end()) {
            out = found->second;
            found->second.used = true;   // MK7002: suppress the unused-local warning
            lastScopeIndex_ = static_cast<int>(i) - 1;
            return true;
        }
    }
    lastScopeIndex_ = -1;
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
    // MKOD 1.0.5 stage 2: interfaces are types too.
    auto i = m->interfaces.find(name);
    if (i != m->interfaces.end() && (!pubOnly || i->second->isPub)) {
        out = Symbol{};
        out.kind = Symbol::Kind::InterfaceType;
        out.interfaceInfo = i->second;
        out.type = i->second->selfType;
        out.loc = i->second->loc;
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
            // MK7003: naming an imported module (or its alias) counts as a use.
            currentModule_->usedImports.insert(alias->second);
            return true;
        }
        for (const ModuleInfo* imp : currentModule_->imports) {
            if (lookupInModule(imp, name, out, true)) {
                // MK7003: reaching a public member through an import is a use.
                currentModule_->usedImports.insert(imp);
                return true;
            }
        }
    }
    return false;
}

}  // namespace mkod

