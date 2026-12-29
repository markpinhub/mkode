// sema.cpp - MKOD semantic analysis and type checking (MarkK 1.0)
#include "sema.hpp"
#include "analyzer.hpp"

#include <algorithm>
#include <cctype>

namespace mkod {

// ---------------------------------------------------------------------------
// Declaration metadata lookups
// ---------------------------------------------------------------------------
const FieldInfo* StructInfo::findField(const std::string& n) const {
    for (const FieldInfo& f : fields) {
        if (f.name == n) return &f;
    }
    return nullptr;
}

const MethodInfo* StructInfo::findMethod(const std::string& n) const {
    for (const MethodInfo& m : methods) {
        if (m.name == n) return &m;
    }
    return nullptr;
}

const VariantInfo* EnumInfo::findVariant(const std::string& n) const {
    for (const VariantInfo& v : variants) {
        if (v.name == n) return &v;
    }
    return nullptr;
}

const ModuleInfo* ModuleInfo::findImport(const std::string& moduleName) const {
    auto it = importAliases.find(moduleName);
    return it == importAliases.end() ? nullptr : it->second;
}

namespace {

std::string sanitize(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_') out.push_back(c);
        else out.push_back('_');
    }
    if (out.empty()) out = "module";
    if (std::isdigit(static_cast<unsigned char>(out[0])) != 0) out.insert(out.begin(), '_');
    return out;
}

std::string joinPath(const std::vector<std::string>& path, size_t from) {
    std::string out;
    for (size_t i = from; i < path.size(); ++i) {
        if (!out.empty()) out += ".";
        out += path[i];
    }
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// Pass 1: which names exist where
// ---------------------------------------------------------------------------
void Analyzer::buildModuleInfos() {
    for (const auto& owned : program_.modules) {
        if (!owned) continue;
        ModuleInfo info;
        info.mod = owned.get();
        info.name = owned->name;
        info.prefix = "mkod_" + sanitize(owned->name);
        modulePool_.push_back(std::move(info));
    }
    // Deque storage is stable, so element addresses can be handed out safely.
    size_t index = 0;
    for (const auto& owned : program_.modules) {
        if (!owned) continue;
        ModuleInfo* info = &modulePool_[index++];
        infoByModule_[owned.get()] = info;
        moduleOrder_.push_back(info);
    }
    if (program_.root) {
        auto it = infoByModule_.find(program_.root);
        rootInfo_ = (it == infoByModule_.end()) ? nullptr : it->second;
    }
}

void Analyzer::resolveImports() {
    for (const ModuleInfo* m : moduleOrder_) {
        ModuleInfo* info = infoByModule_[m->mod];
        for (const ImportDecl& imp : m->mod->imports) {
            const std::string full = joinPath(imp.path, 0);
            auto found = std::find_if(moduleOrder_.begin(), moduleOrder_.end(),
                                      [&](const ModuleInfo* other) { return other->name == full; });
            if (found == moduleOrder_.end()) continue;  // already reported by the loader
            info->imports.push_back(*found);
            info->importLocs.push_back(imp.loc);
            info->importQuiet.push_back(!imp.alias.empty() && imp.alias[0] == '_');
            info->importAliases[full] = *found;
            if (!imp.path.empty()) info->importAliases[imp.path.back()] = *found;
            if (!imp.alias.empty()) info->importAliases[imp.alias] = *found;
        }
        // C headers and link directives requested by extern blocks.
        for (const auto& block : m->mod->externs) {
            if (!block->header.empty() &&
                std::find(result_.includes.begin(), result_.includes.end(), block->header) ==
                    result_.includes.end()) {
                result_.includes.push_back(block->header);
            }
            for (const std::string& lib : block->libraries) {
                if (std::find(result_.libraries.begin(), result_.libraries.end(), lib) ==
                    result_.libraries.end()) {
                    result_.libraries.push_back(lib);
                }
            }
        }
    }
}

StructInfo* Analyzer::declareStruct(ModuleInfo& m, const StructDeclPtr& sd) {
    if (m.structs.count(sd->name) != 0) {
        error(sd->loc, "MK3014",
              "Type '" + sd->name + "' is declared more than once in module '" + m.name + "'.",
              "Rename one of the declarations.");
        return nullptr;
    }
    StructInfo info;
    info.name = sd->name;
    info.emitName = m.prefix + "_" + sanitize(sd->name);
    info.isClass = sd->isClass;
    info.isPub = sd->isPub;
    info.module = m.mod;
    info.decl = sd.get();
    info.loc = sd->loc;
    info.selfType = makeStructType(info.name, info.emitName, nullptr);
    structPool_.push_back(std::move(info));
    StructInfo* stored = &structPool_.back();
    stored->selfType = makeStructType(stored->name, stored->emitName, stored);
    m.structs[stored->name] = stored;
    structByDecl_[sd.get()] = stored;
    return stored;
}

EnumInfo* Analyzer::declareEnum(ModuleInfo& m, const EnumDeclPtr& ed) {
    if (m.enums.count(ed->name) != 0) {
        error(ed->loc, "MK3014",
              "Type '" + ed->name + "' is declared more than once in module '" + m.name + "'.",
              "Rename one of the declarations.");
        return nullptr;
    }
    EnumInfo info;
    info.name = ed->name;
    info.emitName = m.prefix + "_" + sanitize(ed->name);
    info.isPub = ed->isPub;
    info.module = m.mod;
    info.decl = ed.get();
    info.loc = ed->loc;
    info.selfType = makeEnumType(info.name, info.emitName, nullptr);
    enumPool_.push_back(std::move(info));
    EnumInfo* stored = &enumPool_.back();
    stored->selfType = makeEnumType(stored->name, stored->emitName, stored);
    m.enums[stored->name] = stored;
    enumByDecl_[ed.get()] = stored;
    return stored;
}

FuncInfo* Analyzer::declareFunction(ModuleInfo& m, const FuncDeclPtr& fd, const StructInfo* owner) {
    // MKOD 1.0.5: a second declaration with the same name in a module is an
    // overload (different parameter types) unless either declaration is extern.
    int overloadIndex = -1;
    if (!owner) {
        auto existing = m.funcs.find(fd->name);
        if (existing != m.funcs.end()) {
            if (fd->isExtern || existing->second->isExtern || !fd->typeParams.empty() ||
                existing->second->isGeneric) {
                error(fd->loc, "MK3014",
                      "Function '" + fd->name + "' is declared more than once in module '" +
                          m.name + "'.",
                      (!fd->typeParams.empty() || existing->second->isGeneric)
                          ? "A generic function cannot be overloaded by name; give it a different name."
                          : "Rename one of the declarations.");
                return nullptr;
            }
            std::vector<const FuncInfo*>& group = m.overloads[fd->name];
            if (group.empty()) group.push_back(existing->second);
            overloadIndex = static_cast<int>(group.size());
        }
    }
    FuncInfo info;
    info.name = fd->name;
    info.isExtern = fd->isExtern;
    info.variadic = fd->variadic;
    info.isPub = fd->isPub;
    info.isMethod = owner != nullptr;
    info.isGeneric = !fd->typeParams.empty();
    info.owner = owner;
    info.module = m.mod;
    info.ownerModule = &m;
    info.decl = fd.get();
    info.loc = fd->loc;
    info.emitName =
        owner ? (owner->emitName + "::" + sanitize(fd->name))
              : (fd->isExtern ? fd->name
                              : (m.prefix + "_" + sanitize(fd->name) +
                                 (overloadIndex > 0 ? ("__ov" + std::to_string(overloadIndex)) : "")));
    funcPool_.push_back(std::move(info));
    FuncInfo* stored = &funcPool_.back();
    funcByDecl_[fd.get()] = stored;
    if (!owner) {
        if (overloadIndex < 0) m.funcs[fd->name] = stored;
        else m.overloads[fd->name].push_back(stored);
    }
    return stored;
}

// MKOD 1.0.5: two overloads of one name must differ in their parameter types.
static bool sameSignature(const FuncInfo* a, const FuncInfo* b) {
    if (a->params.size() != b->params.size()) return false;
    for (size_t i = 0; i < a->params.size(); ++i) {
        if (!sameType(a->params[i].type, b->params[i].type)) return false;
    }
    return true;
}

void Analyzer::checkOverloadSignatures() {
    for (ModuleInfo& m : modulePool_) {
        for (auto& entry : m.overloads) {
            std::vector<const FuncInfo*>& group = entry.second;
            for (size_t i = 1; i < group.size(); ++i) {
                for (size_t j = 0; j < i; ++j) {
                    if (!sameSignature(group[i], group[j])) continue;
                    error(group[i]->loc, "MK3014",
                          "Function '" + entry.first +
                              "' is declared more than once with the same parameter types in module '" +
                              m.name + "'.",
                          "Change the parameter types or rename one of the declarations.");
                    group.erase(group.begin() + static_cast<std::ptrdiff_t>(i));
                    --i;
                    break;
                }
            }
        }
    }
}

GlobalInfo* Analyzer::declareGlobal(ModuleInfo& m, const std::shared_ptr<GlobalDecl>& gd) {
    if (m.globals.count(gd->name) != 0) {
        error(gd->loc, "MK3014",
              "Global '" + gd->name + "' is declared more than once in module '" + m.name + "'.");
        return nullptr;
    }
    GlobalInfo info;
    info.name = gd->name;
    info.emitName = m.prefix + "_" + sanitize(gd->name);
    info.isConst = gd->isConst;
    info.isVar = gd->isVar;
    info.isExtern = gd->isExtern;
    info.isPub = gd->isPub;
    info.module = m.mod;
    info.decl = gd.get();
    info.loc = gd->loc;
    globalPool_.push_back(std::move(info));
    GlobalInfo* stored = &globalPool_.back();
    m.globals[stored->name] = stored;
    globalByDecl_[gd.get()] = stored;
    return stored;
}

void Analyzer::declareNames() {
    // Types first so that a field or parameter may name a type declared later
    // in the same module, then methods, functions and globals.
    for (ModuleInfo& m : modulePool_) {
        for (const StructDeclPtr& sd : m.mod->structs) declareStruct(m, sd);
        for (const EnumDeclPtr& ed : m.mod->enums) declareEnum(m, ed);
        for (const InterfaceDeclPtr& id : m.mod->interfaces) declareInterface(m, id);
    }
    for (ModuleInfo& m : modulePool_) {
        for (const StructDeclPtr& sd : m.mod->structs) {
            StructInfo* owner = structByDecl_[sd.get()];
            if (!owner) continue;
            for (const FuncDeclPtr& method : sd->methods) {
                const FuncInfo* fn = declareFunction(m, method, owner);
                if (!fn) continue;
                owner->methods.push_back(MethodInfo{method->name, method.get(), method->isPub,
                                                    method->loc});
                m.funcs[owner->name + "." + method->name] = fn;
            }
        }
        for (const FuncDeclPtr& fd : m.mod->funcs) declareFunction(m, fd, nullptr);
        // MKOD 1.0.5 stage 2: methods of `impl Interface for Type` blocks are
        // ordinary methods of the implementing struct.
        for (const ImplDeclPtr& im : m.mod->impls) {
            if (!im) continue;
            auto st = m.structs.find(im->typeName);
            if (st == m.structs.end()) continue;   // reported by checkImpls
            StructInfo* owner = const_cast<StructInfo*>(st->second);
            for (const FuncDeclPtr& method : im->methods) {
                if (!method) continue;
                if (owner->findMethod(method->name) != nullptr) {
                    error(method->loc, "MK3014",
                          "Type '" + owner->name + "' already has a method '" + method->name +
                              "'.");
                    continue;
                }
                const FuncInfo* fn = declareFunction(m, method, owner);
                if (!fn) continue;
                owner->methods.push_back(MethodInfo{method->name, method.get(), method->isPub,
                                                    method->loc});
                // The declaration also joins the struct's method list so that
                // both backends emit it like a method written in the struct.
                const_cast<StructDecl*>(owner->decl)->methods.push_back(method);
                m.funcs[owner->name + "." + method->name] = fn;
            }
        }
        for (const auto& block : m.mod->externs) {
            for (const FuncDeclPtr& fd : block->funcs) declareFunction(m, fd, nullptr);
        }
        for (const auto& gd : m.mod->globals) declareGlobal(m, gd);
    }
}

// ---------------------------------------------------------------------------
// Pass 2: resolve declaration types
// ---------------------------------------------------------------------------
void Analyzer::resolveDeclarations() {
    for (StructInfo& s : structPool_) resolveStruct(s);
    for (EnumInfo& e : enumPool_) resolveEnum(e);
    for (InterfaceInfo& i : interfacePool_) resolveInterface(i);
    for (FuncInfo& f : funcPool_) resolveFuncSignature(f);
    checkOverloadSignatures();
    checkImpls();
}

void Analyzer::resolveStruct(StructInfo& s) {
    const ModuleInfo* m = infoByModule_[s.module];
    for (const FieldDecl& f : s.decl->fields) {
        if (s.findField(f.name) != nullptr) {
            error(s.loc, "MK3014",
                  "Field '" + f.name + "' is declared more than once in '" + s.name + "'.");
            continue;
        }
        TypePtr t = resolveType(f.type, m);
        FieldInfo fi;
        fi.name = f.name;
        fi.type = t ? t : makeErrorType();
        fi.isPub = f.isPub;
        fi.index = static_cast<int>(s.fields.size());
        fi.decl = &f;
        fi.loc = f.type ? f.type->loc : s.loc;
        s.fields.push_back(fi);
    }
}

void Analyzer::resolveEnum(EnumInfo& e) {
    const ModuleInfo* m = infoByModule_[e.module];
    TypePtr base = e.decl->baseType ? resolveType(e.decl->baseType, m) : makeIntType(32, true);
    if (!base || !isIntegerType(base)) {
        if (e.decl->baseType) {
            error(e.decl->baseType->loc, "MK3017",
                  "The base type of enum '" + e.name + "' must be an integer type.",
                  "Use one of i8/i16/i32/i64/u8/u16/u32/u64, for example 'enum " + e.name +
                      ": i32'.");
        }
        base = makeIntType(32, true);
    }
    e.base = base;
    e.selfType = makeEnumType(e.name, e.emitName, &e);
    long long next = 0;
    for (const EnumVariantDecl& v : e.decl->variants) {
        if (e.findVariant(v.name) != nullptr) {
            error(e.loc, "MK3014",
                  "Variant '" + v.name + "' is declared more than once in enum '" + e.name + "'.");
            continue;
        }
        long long value = next;
        if (v.value) {
            long long explicitValue = 0;
            if (!constInt(v.value, explicitValue)) {
                error(v.value->loc, "MK3037",
                      "The value of enum variant '" + v.name +
                          "' must be a constant integer expression.");
            } else {
                value = explicitValue;
            }
        }
        VariantInfo vi;
        vi.name = v.name;
        vi.value = value;
        vi.loc = v.value ? v.value->loc : e.loc;
        // MKOD 1.0.5 stage 3(b): `Circle(f64)` / `Rect(w: f64, h: f64)`.
        for (size_t i = 0; i < v.payload.size(); ++i) {
            TypePtr pt = resolveType(v.payload[i], m);
            vi.payloadTypes.push_back(pt ? pt : makeErrorType());
            vi.payloadNames.push_back(i < v.payloadNames.size() ? v.payloadNames[i] : std::string());
        }
        if (vi.hasPayload()) {
            e.hasPayload = true;
            if (static_cast<int>(vi.payloadTypes.size()) > e.payloadSlots)
                e.payloadSlots = static_cast<int>(vi.payloadTypes.size());
        }
        e.variants.push_back(vi);
        next = value + 1;
    }
}

void Analyzer::resolveFuncSignature(FuncInfo& f) {
    const ModuleInfo* m = infoByModule_[f.module];
    const FuncDecl* d = f.decl;
    // MKOD 1.0.5 stage 1: inside a generic declaration the type parameters are
    // in scope as TypeParam types; the substitution map is restored afterwards.
    const std::unordered_map<std::string, TypePtr> savedParams = typeParamScope_;
    typeParamScope_.clear();
    for (const std::string& tp : d->typeParams) typeParamScope_[tp] = makeTypeParamType(tp);
    f.ret = d->retType ? resolveType(d->retType, m) : makeVoidType();
    if (!f.ret) f.ret = makeErrorType();

    for (size_t i = 0; i < d->params.size(); ++i) {
        const Param& p = d->params[i];
        ParamInfo pi;
        pi.name = p.name;
        pi.loc = f.loc;
        if (p.name == "self") {
            pi.isSelf = true;
            if (f.owner == nullptr) {
                error(f.loc, "MK3034", "'self' may only be declared in a method.");
                pi.type = makeErrorType();
            } else {
                pi.type = f.owner->selfType;
            }
        } else if (p.type) {
            TypePtr t = resolveType(p.type, m);
            pi.type = t ? t : makeErrorType();
        } else {
            error(f.loc, "MK3017",
                  "Parameter '" + p.name + "' of '" + f.name + "' needs a type annotation.");
            pi.type = makeErrorType();
        }
        result_.paramTypes[&d->params[i]] = pi.type;
        f.params.push_back(pi);
    }

    if (f.variadic) {
        if (!f.isExtern) {
            error(f.loc, "MK3011", "'...' is only allowed in extern \"C\" declarations.");
        } else if (d->params.empty()) {
            error(f.loc, "MK3011",
                  "A variadic extern function needs at least one named parameter.",
                  "Declare the C signature, for example 'fn printf(format: ptr u8, ...) -> i32'.");
        }
    }
    if (!f.isExtern && d->body == nullptr && !f.isMethod) {
        error(f.loc, "MK3011",
              "Function '" + f.name + "' has no body; declare it inside an extern \"C\" block.");
    }
    typeParamScope_ = savedParams;
}

// ---------------------------------------------------------------------------
// MKOD 1.0.5 stage 2: interfaces
// ---------------------------------------------------------------------------
int InterfaceInfo::findMethod(const std::string& n) const {
    for (size_t i = 0; i < methods.size(); ++i) {
        if (methods[i].name == n) return static_cast<int>(i);
    }
    return -1;
}

const FuncInfo* ImplInfo::method(const std::string& n) const {
    if (iface == nullptr) return nullptr;
    const int slot = iface->findMethod(n);
    if (slot < 0 || static_cast<size_t>(slot) >= methods.size()) return nullptr;
    return methods[static_cast<size_t>(slot)];
}

InterfaceInfo* Analyzer::declareInterface(ModuleInfo& m, const InterfaceDeclPtr& id) {
    if (m.interfaces.count(id->name) != 0 || m.structs.count(id->name) != 0 ||
        m.enums.count(id->name) != 0) {
        error(id->loc, "MK3014", "Type '" + id->name + "' is declared more than once in module '" +
                                     m.name + "'.");
        return nullptr;
    }
    InterfaceInfo info;
    info.name = id->name;
    info.emitName = m.prefix + "_iface_" + sanitize(id->name);
    info.isPub = id->isPub;
    info.module = m.mod;
    info.decl = id.get();
    info.loc = id->loc;
    interfacePool_.push_back(std::move(info));
    InterfaceInfo* stored = &interfacePool_.back();
    stored->selfType = makeInterfaceType(stored->name, stored->emitName, stored);
    m.interfaces[stored->name] = stored;
    return stored;
}

void Analyzer::resolveInterface(InterfaceInfo& info) {
    const ModuleInfo* m = infoByModule_[info.module];
    const InterfaceDecl* d = info.decl;
    for (const FuncDeclPtr& md : d->methods) {
        if (!md) continue;
        if (info.findMethod(md->name) >= 0) {
            error(md->loc, "MK3014",
                  "Method '" + md->name + "' is declared more than once in interface '" +
                      info.name + "'.");
            continue;
        }
        InterfaceMethodInfo mi;
        mi.name = md->name;
        mi.loc = md->loc;
        for (const Param& p : md->params) {
            if (p.name == "self") continue;   // `self` is optional in the interface
            TypePtr t = p.type ? resolveType(p.type, m) : nullptr;
            if (!t) {
                error(md->loc, "MK3017",
                      "Parameter '" + p.name + "' of interface method '" + md->name +
                          "' needs a type annotation.");
                t = makeErrorType();
            }
            mi.params.push_back(t);
        }
        mi.ret = md->retType ? resolveType(md->retType, m) : makeVoidType();
        if (!mi.ret) mi.ret = makeErrorType();
        info.methods.push_back(mi);
    }
}

// Checks every `impl Interface for Type` block: the interface must exist, the
// type must be a struct, and every interface method must be implemented with
// the exact signature. Records one ImplInfo (with its runtime tag) per block.
void Analyzer::checkImpls() {
    for (ModuleInfo& m : modulePool_) {
        for (const ImplDeclPtr& im : m.mod->impls) {
            if (!im) continue;
            const InterfaceInfo* iface = nullptr;
            auto own = m.interfaces.find(im->interfaceName);
            if (own != m.interfaces.end()) {
                iface = own->second;
            } else {
                for (const ModuleInfo* imp : m.imports) {
                    auto found = imp->interfaces.find(im->interfaceName);
                    if (found != imp->interfaces.end() && found->second->isPub) {
                        iface = found->second;
                        m.usedImports.insert(imp);
                        break;
                    }
                }
            }
            if (iface == nullptr) {
                error(im->loc, "MK3039", "'" + im->interfaceName + "' is not an interface.",
                      "Declare it with 'interface " + im->interfaceName + ":'.");
                continue;
            }
            const StructInfo* type = nullptr;
            auto st = m.structs.find(im->typeName);
            if (st != m.structs.end()) {
                type = st->second;
            } else {
                for (const ModuleInfo* imp : m.imports) {
                    auto found = imp->structs.find(im->typeName);
                    if (found != imp->structs.end() && found->second->isPub) {
                        type = found->second;
                        m.usedImports.insert(imp);
                        break;
                    }
                }
            }
            if (type == nullptr) {
                error(im->loc, "MK3040",
                      "'" + im->typeName + "' is not a struct; only a struct can implement '" +
                          iface->name + "'.");
                continue;
            }
            ImplInfo impl;
            impl.iface = iface;
            impl.type = type;
            impl.decl = im.get();
            // The tag identifies the implementing struct at runtime; a struct
            // that implements two interfaces keeps one tag.
            for (const ImplInfo& existing : implPool_) {
                if (existing.type == type) {
                    impl.tag = existing.tag;
                    break;
                }
            }
            if (impl.tag == 0) impl.tag = nextImplTag_++;
            for (const InterfaceMethodInfo& want : iface->methods) {
                const MethodInfo* have = type->findMethod(want.name);
                const FuncInfo* fn = nullptr;
                if (have != nullptr) {
                    auto fit = funcByDecl_.find(have->decl);
                    if (fit != funcByDecl_.end()) fn = fit->second;
                }
                if (fn == nullptr) {
                    error(im->loc, "MK3036",
                          "'" + type->name + "' does not implement method '" + want.name +
                              "' of interface '" + iface->name + "'.",
                          "Add 'fn " + want.name + "(self, ...)' to the impl block.");
                    impl.methods.push_back(nullptr);
                    continue;
                }
                bool match = fn->params.size() == want.params.size() + 1 && fn->hasSelfParam();
                if (match) {
                    for (size_t i = 0; i < want.params.size(); ++i) {
                        if (!sameType(fn->params[i + 1].type, want.params[i])) {
                            match = false;
                            break;
                        }
                    }
                    if (match && !sameType(fn->ret, want.ret)) match = false;
                }
                if (!match) {
                    error(im->loc, "MK3038",
                          "Method '" + want.name + "' of '" + type->name +
                              "' does not match the signature required by interface '" +
                              iface->name + "'.",
                          "The interface declares: fn " + want.name + "(self, ...) -> " +
                              typeToString(want.ret) + ".");
                }
                impl.methods.push_back(fn);
            }
            implPool_.push_back(std::move(impl));
        }
    }
}

// Finds the impl block that binds `type` to `iface` (nullptr when there is none).
const ImplInfo* Analyzer::findImpl(const InterfaceInfo* iface, const StructInfo* type) const {
    if (iface == nullptr || type == nullptr) return nullptr;
    for (const ImplInfo& impl : implPool_) {
        if (impl.iface == iface && impl.type == type) return &impl;
    }
    return nullptr;
}

void Analyzer::checkEntryPoint() {
    if (!opts_.requireMain || !rootInfo_) return;
    auto it = rootInfo_->funcs.find("main");
    if (it == rootInfo_->funcs.end()) {
        error(SourceLoc{rootInfo_->mod->file, 0, 0}, "MK4005",
              "No entry point found: module '" + rootInfo_->name + "' does not declare 'fn main'.",
              "Add 'fn main() -> i32:' to the program.");
        return;
    }
    const FuncInfo* main = it->second;
    bool ok = true;
    // MKOD 1.0.5 stage 8: the entry point must stay a plain function - nothing
    // would ever await an async `main`.
    if (main->decl != nullptr && main->decl->isAsync) {
        error(main->loc, "MK4008", "'main' cannot be an 'async fn'.",
              "Remove 'async' from 'main'; await the tasks inside it instead.");
        ok = false;
    }
    if (!main->params.empty()) {
        error(main->loc, "MK4008", "'main' must not declare parameters.",
              "MKOD 1.0 entry points take no arguments: 'fn main() -> i32'.");
        ok = false;
    }
    if (!isVoidType(main->ret) && !(isIntegerType(main->ret) && main->ret->bits == 32)) {
        error(main->loc, "MK4008",
              "'main' must return 'i32' or 'void', found '" + typeToString(main->ret) + "'.");
        ok = false;
    }
    if (ok) result_.mainFunc = main;
}


// ---------------------------------------------------------------------------
// Entry point of the analysis
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// MKOD 1.0.3: unused import warning (MK7003)
// ---------------------------------------------------------------------------
void Analyzer::reportUnusedImports() {
    for (const ModuleInfo* m : moduleOrder_) {
        for (size_t i = 0; i < m->imports.size(); ++i) {
            const ModuleInfo* target = m->imports[i];
            if (m->usedImports.count(target) != 0) continue;
            if (i < m->importQuiet.size() && m->importQuiet[i]) continue;
            const SourceLoc loc = i < m->importLocs.size() ? m->importLocs[i] : SourceLoc{};
            warn(loc, "MK7003", "Import '" + target->name + "' is never used.",
                 "Remove the import, or alias it with a leading '_' (import ... as _"
                 + target->name.substr(target->name.find_last_of('.') == std::string::npos
                                           ? 0
                                           : target->name.find_last_of('.') + 1)
                 + ") to silence this warning.");
        }
    }
}

SemaResult Analyzer::run() {
    buildModuleInfos();
    resolveImports();
    declareNames();
    resolveDeclarations();
    checkGlobals();
    checkFunctions();
    // MKOD 1.0.6 stage 2: `--strict` also reports the objects that stay alive
    // (a global of an owning type), now that every global type is resolved.
    if (opts_.strict) checkStrictGlobals();
    checkEntryPoint();
    reportUnusedImports();
    result_.modules = moduleOrder_;
    result_.rootModule = rootInfo_;
    result_.ok = !diags_.hasErrors();
    // Pointer stability: moving a std::deque transfers ownership of its blocks,
    // so every StructInfo*/FuncInfo*/ModuleInfo* handed out above stays valid.
    result_.arena = std::make_shared<SemaArena>();
    result_.funcByDecl.reserve(funcByDecl_.size());
    for (const auto& entry : funcByDecl_) result_.funcByDecl[entry.first] = entry.second;
    result_.arena->structs = std::move(structPool_);
    result_.arena->enums = std::move(enumPool_);
    result_.arena->funcs = std::move(funcPool_);
    result_.arena->globals = std::move(globalPool_);
    result_.arena->modules = std::move(modulePool_);
    result_.arena->interfaces = std::move(interfacePool_);
    result_.arena->impls = std::move(implPool_);
    // MKOD 1.0.5 stage 2: interfaces and their implementations for the backends.
    for (const InterfaceInfo& iface : result_.arena->interfaces) {
        result_.interfaces.push_back(&iface);
    }
    for (const ImplInfo& impl : result_.arena->impls) {
        result_.impls.push_back(&impl);
    }
    return std::move(result_);
}

SemaResult analyzeProgram(const Program& program, Diagnostics& diags, const SemaOptions& options) {
    Analyzer analyzer(program, diags, options);
    return analyzer.run();
}

// ---------------------------------------------------------------------------
// Pass 3: initialisers and function bodies
// ---------------------------------------------------------------------------
void Analyzer::checkGlobals() {
    for (ModuleInfo& m : modulePool_) {
        currentModule_ = &m;
        currentStruct_ = nullptr;
        currentFunc_ = nullptr;
        for (const std::shared_ptr<GlobalDecl>& gd : m.mod->globals) {
            GlobalInfo* g = globalByDecl_[gd.get()];
            if (!g) continue;
            TypePtr declared = gd->type ? resolveType(gd->type, &m) : nullptr;
            TypePtr inferred;
            if (gd->init) {
                pushScope();
                inferred = checkExpr(gd->init);
                popScope();
            }
            if (declared) {
                if (gd->init) requireConvertible(gd->init, declared, "initialiser of '" + gd->name + "'");
                g->type = declared;
            } else if (inferred && !isErrorType(inferred)) {
                g->type = inferred;
            } else {
                error(gd->loc, "MK3028",
                      "Cannot infer the type of '" + gd->name + "'; add a type annotation.",
                      "'" + gd->name + ": i32 = <value>'");
                g->type = makeErrorType();
            }
            if (gd->init) {
                long long value = 0;
                if (constInt(gd->init, value)) {
                    g->hasConstValue = true;
                    g->constValue = value;
                }
            }
            g->typeResolved = true;
            result_.globalTypes[gd.get()] = g->type;
        }
    }
}

void Analyzer::checkFunctions() {
    // MKOD 1.0.5 stage 1: a generic declaration is a template and is not checked
    // on its own; its monomorphized instances are checked when the worklist is
    // drained (a body check may instantiate more functions).
    const size_t initial = funcPool_.size();
    for (size_t i = 0; i < initial; ++i) {
        if (funcPool_[i].isGeneric) continue;
        checkFunctionBody(funcPool_[i]);
    }
    while (!pendingInstances_.empty()) {
        FuncInfo* instance = pendingInstances_.front();
        pendingInstances_.pop_front();
        checkFunctionBody(*instance);
    }
}

void Analyzer::checkFunctionBody(FuncInfo& f) {
    if (f.isExtern || !f.decl || !f.decl->body) return;
    // MKOD 1.0.5 stage 1: an instance body is checked with its substitution in
    // scope, so `T` resolves to the concrete type argument.
    const std::unordered_map<std::string, TypePtr> savedParams = typeParamScope_;
    if (!f.typeSubst.empty()) {
        typeParamScope_ = f.typeSubst;
    } else if (f.decl->typeParams.empty()) {
        typeParamScope_.clear();
    }
    currentModule_ = infoByModule_[f.module];
    currentStruct_ = f.owner;
    currentFunc_ = &f;
    loopDepth_ = 0;
    pushScope();
    for (const ParamInfo& p : f.params) {
        if (p.isSelf) continue;  // `self` is resolved through the owning type
        // MKOD 1.0.6: a `ref T` parameter is a mutable alias of the caller's
        // variable, so assigning to it writes through the reference.
        const bool byRef = p.type && p.type->kind == TypeKind::Reference;
        bindSymbol(p.name, p.type, byRef, false, f.loc, false);  // parameters are not MK7002 candidates
    }
    checkBlock(f.decl->body);
    popScope();
    // MKOD 1.0.5 stage 6: `--strict` runs the ownership / borrow checks over the
    // body that was just checked (it reads the recorded expression types).
    if (opts_.strict) checkStrictBody(f);
    if (!isVoidType(f.ret) && !blockAlwaysReturns(f.decl->body)) {
        warn(f.loc, "MK7001",
             "Control may reach the end of '" + f.name + "', which must return '" +
                 typeToString(f.ret) + "'.",
             "Make sure every path ends with a 'return' statement.");
    }
    currentFunc_ = nullptr;
    currentStruct_ = nullptr;
    typeParamScope_ = savedParams;
}



}  // namespace mkod
