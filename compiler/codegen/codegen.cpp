// codegen.cpp - MKOD -> C++20 backend (MarkK 1.0)
#include "codegen.hpp"

#include <algorithm>
#include <iomanip>
#include <set>
#include <sstream>
#include <unordered_set>
#include <unordered_map>

namespace mkod {

namespace {

// C++20 keywords that may legally appear as MKOD identifiers.
const std::unordered_set<std::string>& cppKeywords() {
    static const std::unordered_set<std::string> keywords = {
        "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool",
        "break", "case", "catch", "char", "char8_t", "char16_t", "char32_t", "class", "compl",
        "concept", "const", "consteval", "constexpr", "constinit", "const_cast", "continue",
        "co_await", "co_return", "co_yield", "decltype", "default", "delete", "do", "double",
        "dynamic_cast", "else", "enum", "explicit", "export", "extern", "false", "float", "for",
        "friend", "goto", "if", "inline", "int", "long", "mutable", "namespace", "new",
        "noexcept", "not", "not_eq", "nullptr", "operator", "or", "or_eq", "private",
        "protected", "public", "register", "reinterpret_cast", "requires", "return", "short",
        "signed", "sizeof", "static", "static_assert", "static_cast", "struct", "switch",
        "template", "this", "thread_local", "throw", "true", "try", "typedef", "typeid",
        "typename", "union", "unsigned", "using", "virtual", "void", "volatile", "wchar_t",
        "while", "xor", "xor_eq", "main", "exit", "index",
    };
    return keywords;
}

// Maps an MKOD identifier onto an identifier that is safe in generated C++.
std::string safeName(const std::string& name) {
    if (name.empty()) return std::string("_");
    static const std::string guard = "__mkod";
    if (name.compare(0, guard.size(), guard) == 0) return "mk_" + name;
    if (cppKeywords().count(name) != 0) return "mk_" + name;
    if (name[0] == '_' && name.size() > 1 && name[1] == '_') return "mk" + name;
    return name;
}

std::string escapeString(const std::string& value) {
    std::string out;
    for (unsigned char c : value) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 32 || c >= 127) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\%03o", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

std::string escapeChar(int value) {
    switch (value) {
        case '\n': return "'\\n'";
        case '\r': return "'\\r'";
        case '\t': return "'\\t'";
        case '\\': return "'\\\\'";
        case '\'': return "'\\''";
        default: break;
    }
    if (value >= 32 && value < 127) {
        std::string out = "'";
        out.push_back(static_cast<char>(value));
        out.push_back('\'');
        return out;
    }
    return "static_cast<char>(" + std::to_string(value) + ")";
}

std::string floatText(double value) {
    std::ostringstream ss;
    ss << std::setprecision(17) << value;
    std::string text = ss.str();
    if (text.find('.') == std::string::npos && text.find('e') == std::string::npos &&
        text.find("inf") == std::string::npos && text.find("nan") == std::string::npos) {
        text += ".0";
    }
    return text;
}

std::string opText(Tok op) {
    switch (op) {
        case Tok::Plus: return "+";
        case Tok::Minus: return "-";
        case Tok::Star: return "*";
        case Tok::Slash: return "/";
        case Tok::Percent: return "%";
        case Tok::Amp: return "&";
        case Tok::Pipe: return "|";
        case Tok::Caret: return "^";
        case Tok::Shl: return "<<";
        case Tok::Shr: return ">>";
        case Tok::EqEq: return "==";
        case Tok::NotEq: return "!=";
        case Tok::Lt: return "<";
        case Tok::Le: return "<=";
        case Tok::Gt: return ">";
        case Tok::Ge: return ">=";
        case Tok::KwAnd: return "&&";
        case Tok::KwOr: return "||";
        case Tok::AmpAmp: return "&&";
        case Tok::PipePipe: return "||";
        case Tok::KwIs: return "==";
        case Tok::Assign: return "=";
        case Tok::PlusEq: return "+=";
        case Tok::MinusEq: return "-=";
        case Tok::StarEq: return "*=";
        case Tok::SlashEq: return "/=";
        case Tok::PercentEq: return "%=";
        case Tok::AmpEq: return "&=";
        case Tok::PipeEq: return "|=";
        case Tok::CaretEq: return "^=";
        case Tok::ShlEq: return "<<=";
        case Tok::ShrEq: return ">>=";
        default: return "?";
    }
}

bool isSignedInt(const TypePtr& t) {
    return t && t->kind == TypeKind::Int;
}

}  // namespace

namespace {

class Emitter {
public:
    Emitter(const Program& program, const SemaResult& sema, const CodegenOptions& options)
        : program_(program), sema_(sema), options_(options) {}

    std::string run();

private:
    // ---- output helpers ----------------------------------------------------
    void line(const std::string& text = std::string());
    void raw(const std::string& text);
    std::string pad() const;

    // ---- naming ------------------------------------------------------------
    std::string cppType(const TypePtr& t) const;
    std::string declType(const TypePtr& t, const std::string& name) const;
    std::string identName(const std::shared_ptr<IdentExpr>& id) const;
    std::string tempName(const char* what);
    bool receiverOnPointer(const ExprPtr& base) const;

    // ---- expressions -------------------------------------------------------
    std::string expr(const ExprPtr& e) const;
    // MKOD 1.0.2 panic locations: `, "file.mkod", line, col, "fn"` appended to
    // the runtime check helpers (see runtime.hpp panic_site).
    std::string siteArgs(const SourceLoc& loc) const;
    std::string wrapConv(const ExprPtr& e, std::string text) const;
    std::string call(const std::shared_ptr<CallExpr>& c) const;
    std::string member(const std::shared_ptr<MemberExpr>& m) const;
    std::string structInitialiser(const StructInfo* info, const StructInitExpr& si) const;
    std::string structInitialiserBody(const StructInfo* info, const StructInitExpr& si) const;

    // ---- statements --------------------------------------------------------
    void block(const BlockPtr& b);
    void stmt(const StmtPtr& s);
    std::string stmtInline(const StmtPtr& s) const;
    void match(const std::shared_ptr<MatchStmt>& m);
    bool blockReturns(const BlockPtr& b) const;
    bool stmtReturns(const StmtPtr& s) const;
    std::string matchCondition(const CasePattern& pattern, const std::string& subject,
                               const std::string& enumTypeName) const;

    // ---- declarations ------------------------------------------------------
    void collectStructs(const StructInfo* info, std::vector<const StructInfo*>& order,
                        std::set<const StructInfo*>& active, std::set<const StructInfo*>& done);
    const ModuleInfo* moduleInfoOf(const Module* m) const;
    std::string signature(const FuncInfo& fn, bool withNames) const;
    std::string signatureWithName(const FuncInfo& fn, const std::string& emittedName,
                                  bool withNames) const;
    std::string methodEmitName(const FuncInfo& fn) const;
    void emitExternDecl(const FuncInfo& fn);
    void emitStruct(const StructInfo& info);
    void emitEnum(const EnumInfo& info);
    void emitFunction(const FuncInfo& fn);
    void emitGlobal(const GlobalInfo& g);
    void emitEntryPoint();

    const Program& program_;
    const SemaResult& sema_;
    CodegenOptions options_;
    std::string out_;
    int indent_ = 0;
    int tempCounter_ = 0;
    // MKOD 1.0.2: name of the function whose body is being emitted; used by
    // `siteArgs` for the `in fn <name>` part of a panic.
    std::string currentFn_;
    std::set<std::string> emittedPrototypes_;
    std::set<std::string> emittedExterns_;
    std::unordered_map<std::string, const StructInfo*> structByEmit_;
};

}  // namespace

CodegenResult generateCpp(const Program& program, const SemaResult& sema,
                          const CodegenOptions& options) {
    Emitter emitter(program, sema, options);
    CodegenResult result;
    result.cpp = emitter.run();
    result.ok = true;
    return result;
}

// ---------------------------------------------------------------------------
// Output helpers
// ---------------------------------------------------------------------------
std::string Emitter::pad() const { return std::string(static_cast<size_t>(indent_) * 4, ' '); }

void Emitter::line(const std::string& text) {
    if (text.empty()) {
        out_ += "\n";
        return;
    }
    out_ += pad();
    out_ += text;
    out_ += "\n";
}

void Emitter::raw(const std::string& text) { out_ += text; }

std::string Emitter::tempName(const char* what) {
    return std::string("__mkod_") + what + std::to_string(tempCounter_++);
}

// ---------------------------------------------------------------------------
// Types and names
// ---------------------------------------------------------------------------
std::string Emitter::cppType(const TypePtr& t) const {
    if (!t) return "void";
    switch (t->kind) {
        case TypeKind::Void: return "void";
        case TypeKind::Bool: return "bool";
        case TypeKind::Char: return "char";
        case TypeKind::Int:
        case TypeKind::Uint:
            return std::string("mkod::") + (t->kind == TypeKind::Int ? "i" : "u") +
                   std::to_string(t->bits);
        case TypeKind::Float: return std::string("mkod::f") + std::to_string(t->bits);
        case TypeKind::String: return "mkod::str";
        case TypeKind::Pointer: {
            const TypePtr& e = t->elem;
            if (!e) return "void*";                     // bare `ptr` == void*
            if (e->kind == TypeKind::Char || (isIntegerType(e) && e->bits == 8)) {
                return "const char*";
            }
            return cppType(e) + "*";
        }
        case TypeKind::Reference: return cppType(t->elem) + "&";
        case TypeKind::Array:
            if (t->arraySize < 0) return "mkod::Array<" + cppType(t->elem) + ">";
            return "std::array<" + cppType(t->elem) + ", " + std::to_string(t->arraySize) + ">";
        case TypeKind::Struct:
        case TypeKind::Enum:
            if (!t->emitName.empty()) return t->emitName;
            return t->name.empty() ? std::string("int") : t->name;
        case TypeKind::Null: return "std::nullptr_t";
        case TypeKind::Range: return "mkod::Range<" + cppType(t->elem) + ">";
        case TypeKind::Function: {
            // A function value: `mkod::i32 (*)(mkod::i32, mkod::str)`.
            std::string out = cppType(t->fnRet) + " (*)(";
            for (size_t i = 0; i < t->fnParams.size(); ++i) {
                if (i) out += ", ";
                out += cppType(t->fnParams[i]);
            }
            out += ")";
            return out;
        }
        default: return "int";
    }
}

// Declarator for a name of type `t`. Function pointer types need the name in
// the middle: `mkod::i32 (*cb)(mkod::i32)`, not `mkod::i32 (*)(mkod::i32) cb`.
std::string Emitter::declType(const TypePtr& t, const std::string& name) const {
    if (t && t->kind == TypeKind::Function) {
        std::string out = cppType(t->fnRet) + " (*" + name + ")(";
        for (size_t i = 0; i < t->fnParams.size(); ++i) {
            if (i) out += ", ";
            out += cppType(t->fnParams[i]);
        }
        out += ")";
        return out;
    }
    return cppType(t) + " " + name;
}

std::string Emitter::identName(const std::shared_ptr<IdentExpr>& id) const {
    auto found = sema_.identNames.find(id.get());
    if (found != sema_.identNames.end()) return found->second;
    return safeName(id->name);
}

bool Emitter::receiverOnPointer(const ExprPtr& base) const {
    TypePtr t = sema_.typeOf(base.get());
    return t && t->kind == TypeKind::Pointer;
}

std::string Emitter::siteArgs(const SourceLoc& loc) const {
    // Panic location suffix for runtime helpers: file, line, column, function.
    // Without a file (synthetic AST nodes) the helper falls back to the plain
    // single-line 1.0.1 panic, so the suffix is omitted entirely.
    if (loc.file.empty()) return std::string();
    std::string out = ", \"" + escapeString(loc.file) + "\", " + std::to_string(loc.line) + ", " +
                      std::to_string(loc.column) + ", \"" +
                      (currentFn_.empty() ? std::string("<entry>") : escapeString(currentFn_)) +
                      "\"";
    return out;
}

std::string Emitter::wrapConv(const ExprPtr& e, std::string text) const {
    switch (sema_.convOf(e.get())) {
        case ConvKind::CStr: return "(" + text + ").c_str()";
        case ConvKind::Data: return "(" + text + ").data()";
        case ConvKind::Str: return "mkod::toString(" + text + ")";
        case ConvKind::VoidPtr: return "mkod::asVoidPtr(" + text + ")";
        case ConvKind::BytePtr: return "mkod::bytesOf(" + text + ")";
        default: return text;
    }
}

// ---------------------------------------------------------------------------
// Translation unit layout
// ---------------------------------------------------------------------------
const ModuleInfo* Emitter::moduleInfoOf(const Module* m) const {
    for (const ModuleInfo* info : sema_.modules) {
        if (info->mod == m) return info;
    }
    return nullptr;
}

std::string Emitter::run() {
    line("// Generated by the MarkK 1.0 compiler (MKOD) from " + options_.sourceName + ".");
    line("// Do not edit: this file is regenerated on every build.");
    line();
    line("#include <mkod/runtime.hpp>");
    line("#include <mkod/rt_platform.hpp>");
    line("extern \"C\" void mk_rt_init(int argc, char** argv);");
    for (const std::string& include : sema_.includes) {
        if (include.find('/') != std::string::npos || include.find('\\') != std::string::npos) {
            line("#include \"" + include + "\"");
        } else {
            line("#include <" + include + ">");
        }
    }
    for (const std::string& lib : sema_.libraries) {
        line("#pragma comment(lib, \"" + lib + ".lib\")");
    }
    line();

    for (const ModuleInfo* mod : sema_.modules) {
        for (const StructDeclPtr& sd : mod->mod->structs) {
            auto found = mod->structs.find(sd->name);
            if (found != mod->structs.end()) structByEmit_[found->second->emitName] = found->second;
        }
    }

    // 1. Foreign declarations (C ABI).
    bool anyExtern = false;
    std::set<std::string> seenExtern;
    for (const ModuleInfo* mod : sema_.modules) {
        for (const auto& entry : mod->funcs) {
            const FuncInfo* fn = entry.second;
            if (!fn->isExtern) continue;
            if (!seenExtern.insert(fn->emitName).second) continue;
            emitExternDecl(*fn);
            anyExtern = true;
        }
    }
    if (anyExtern) line();

    // 2. Forward declarations of every user defined type.
    bool anyForward = false;
    for (const ModuleInfo* mod : sema_.modules) {
        for (const StructDeclPtr& sd : mod->mod->structs) {
            auto found = mod->structs.find(sd->name);
            if (found == mod->structs.end()) continue;
            line("struct " + found->second->emitName + ";");
            anyForward = true;
        }
    }
    if (anyForward) line();

    // 3. Declarations of the global variables (definitions follow the functions).
    for (const ModuleInfo* mod : sema_.modules) {
        for (const auto& gd : mod->mod->globals) {
            auto found = mod->globals.find(gd->name);
            if (found == mod->globals.end() || found->second->isExtern) continue;
            const GlobalInfo& global = *found->second;
            line("extern " + std::string(global.isConst && !isFunctionType(global.type) ? "const " : "") +
                 declType(global.type, global.emitName) + ";");
        }
    }
    line();

    // 4. Enums, then structs in dependency order.
    for (const ModuleInfo* mod : sema_.modules) {
        for (const EnumDeclPtr& ed : mod->mod->enums) {
            auto found = mod->enums.find(ed->name);
            if (found != mod->enums.end()) emitEnum(*found->second);
        }
    }
    std::vector<const StructInfo*> order;
    std::set<const StructInfo*> active;
    std::set<const StructInfo*> done;
    for (const ModuleInfo* mod : sema_.modules) {
        for (const StructDeclPtr& sd : mod->mod->structs) {
            auto found = mod->structs.find(sd->name);
            if (found != mod->structs.end()) collectStructs(found->second, order, active, done);
        }
    }
    for (const StructInfo* info : order) emitStruct(*info);

    // 5. Prototypes.
    for (const ModuleInfo* mod : sema_.modules) {
        for (const FuncDeclPtr& fd : mod->mod->funcs) {
            auto found = mod->funcs.find(fd->name);
            if (found == mod->funcs.end()) continue;
            // Instance methods live inside their struct; static methods are
            // free functions and need a prototype like any other function.
            if (found->second->isMethod && found->second->hasSelfParam()) continue;
            if (found->second->isExtern) continue;
            if (fd->name == "main" && mod == sema_.rootModule) continue;
            const std::string emitName = found->second->isMethod ? methodEmitName(*found->second)
                                                                 : found->second->emitName;
            if (!emittedPrototypes_.insert(emitName).second) continue;
            line(signatureWithName(*found->second, emitName, true) + ";");
        }
    }
    line();

    // 6. Method definitions, then free function definitions.
    for (const ModuleInfo* mod : sema_.modules) {
        for (const StructDeclPtr& sd : mod->mod->structs) {
            for (const FuncDeclPtr& md : sd->methods) {
                auto found = mod->funcs.find(sd->name + "." + md->name);
                if (found != mod->funcs.end()) emitFunction(*found->second);
            }
        }
    }
    for (const ModuleInfo* mod : sema_.modules) {
        for (const FuncDeclPtr& fd : mod->mod->funcs) {
            auto found = mod->funcs.find(fd->name);
            if (found == mod->funcs.end() || found->second->isExtern) continue;
            emitFunction(*found->second);
        }
    }

    // 7. Global definitions.
    for (const ModuleInfo* mod : sema_.modules) {
        for (const auto& gd : mod->mod->globals) {
            auto found = mod->globals.find(gd->name);
            if (found != mod->globals.end()) emitGlobal(*found->second);
        }
    }

    // 8. The C++ entry point.
    emitEntryPoint();
    return out_;
}

// ---------------------------------------------------------------------------
// Declarations
// ---------------------------------------------------------------------------
void Emitter::collectStructs(const StructInfo* info, std::vector<const StructInfo*>& order,
                             std::set<const StructInfo*>& active, std::set<const StructInfo*>& done) {
    if (info == nullptr || done.count(info) != 0 || active.count(info) != 0) return;
    active.insert(info);
    std::vector<TypePtr> dependencies;
    for (const FieldInfo& field : info->fields) dependencies.push_back(field.type);
    const ModuleInfo* mod = moduleInfoOf(info->module);
    if (mod != nullptr) {
        for (const MethodInfo& method : info->methods) {
            auto found = mod->funcs.find(info->name + "." + method.name);
            if (found == mod->funcs.end()) continue;
            for (const ParamInfo& p : found->second->params) {
                if (!p.isSelf) dependencies.push_back(p.type);
            }
            dependencies.push_back(found->second->ret);
        }
    }
    for (const TypePtr& type : dependencies) {
        if (!type) continue;
        const TypePtr& target = (type->kind == TypeKind::Array) ? type->elem : type;
        if (target && target->kind == TypeKind::Struct) {
            auto found = structByEmit_.find(target->emitName);
            if (found != structByEmit_.end() && found->second != info) {
                collectStructs(found->second, order, active, done);
            }
        }
    }
    active.erase(info);
    done.insert(info);
    order.push_back(info);
}

std::string Emitter::signature(const FuncInfo& fn, bool withNames) const {
    return signatureWithName(fn, fn.emitName, withNames);
}

std::string Emitter::signatureWithName(const FuncInfo& fn, const std::string& emittedName,
                                       bool withNames) const {
    std::string out = cppType(fn.ret) + " " + emittedName + "(";
    const size_t start = (fn.owner != nullptr && fn.hasSelfParam()) ? 1 : 0;
    bool first = true;
    for (size_t i = start; i < fn.params.size(); ++i) {
        const ParamInfo& p = fn.params[i];
        if (!first) out += ", ";
        first = false;
        bool dynamicArray = p.type && p.type->kind == TypeKind::Array && p.type->arraySize < 0;
        const std::string name = (withNames && !p.name.empty()) ? safeName(p.name) : std::string();
        if (dynamicArray) {
            out += "const " + cppType(p.type) + "&";
            if (!name.empty()) out += " " + name;
        } else if (name.empty()) {
            out += cppType(p.type);
        } else {
            out += declType(p.type, name);
        }
    }
    if (fn.variadic) {
        if (!first) out += ", ";
        out += "...";
        first = false;
    }
    (void)first;
    out += ")";
    return out;
}

void Emitter::emitExternDecl(const FuncInfo& fn) {
    bool dllImport = false;
    if (fn.decl != nullptr && !fn.decl->externAbi.empty()) {
        const std::string& abi = fn.decl->externAbi;
        dllImport = abi != "C" && abi != "C++" && abi != "c" && abi != "c++";
    }
    std::string out = "extern \"C\" ";
    if (dllImport) out += "__declspec(dllimport) ";
    out += cppType(fn.ret) + " " + fn.emitName + "(";
    bool first = true;
    for (const ParamInfo& p : fn.params) {
        if (!first) out += ", ";
        first = false;
        if (!p.name.empty()) {
            out += declType(p.type, safeName(p.name));
        } else {
            out += cppType(p.type);
        }
    }
    if (fn.variadic) {
        if (!first) out += ", ";
        out += "...";
        first = false;
    }
    (void)first;
    out += ");";
    line(out);
}

std::string Emitter::methodEmitName(const FuncInfo& fn) const {
    if (fn.owner != nullptr) return fn.owner->emitName + "_" + safeName(fn.name);
    return fn.emitName;
}

void Emitter::emitEnum(const EnumInfo& info) {
    line("enum class " + info.emitName + " : " + cppType(info.base) + " {");
    indent_++;
    for (size_t i = 0; i < info.variants.size(); ++i) {
        const VariantInfo& v = info.variants[i];
        std::string text = safeName(v.name) + " = " + std::to_string(v.value);
        if (i + 1 < info.variants.size()) text += ",";
        line(text);
    }
    indent_--;
    line("};");
    line();
}

void Emitter::emitStruct(const StructInfo& info) {
    line("struct " + info.emitName + " {");
    indent_++;
    for (const FieldInfo& field : info.fields) {
        line(declType(field.type, safeName(field.name)) + "{};");
    }
    const ModuleInfo* mod = moduleInfoOf(info.module);
    if (mod != nullptr) {
        for (const MethodInfo& method : info.methods) {
            auto found = mod->funcs.find(info.name + "." + method.name);
            if (found == mod->funcs.end()) continue;
            // Only instance methods are members; `fn name()` without `self` is a
            // static method and is emitted as a free function.
            if (!found->second->hasSelfParam()) continue;
            line(signatureWithName(*found->second, safeName(found->second->name), true) + ";");
        }
    }
    indent_--;
    line("};");
    line();
}

void Emitter::emitFunction(const FuncInfo& fn) {
    if (!fn.decl || !fn.decl->body) return;
    const std::string savedFn = currentFn_;
    currentFn_ = fn.name;
    if (fn.isMethod && fn.hasSelfParam() && fn.owner != nullptr) {
        // `Ret Type::method(params)` - the receiver becomes `(*this)`.
        std::string head = cppType(fn.ret) + " " + fn.owner->emitName + "::" +
                           safeName(fn.name) + "(";
        const size_t start = 1;
        bool first = true;
        for (size_t i = start; i < fn.params.size(); ++i) {
            const ParamInfo& p = fn.params[i];
            if (!first) head += ", ";
            first = false;
            bool dynamicArray = p.type && p.type->kind == TypeKind::Array && p.type->arraySize < 0;
            const std::string name = p.name.empty() ? std::string() : safeName(p.name);
            if (dynamicArray) {
                head += "const " + cppType(p.type) + "&";
                if (!name.empty()) head += " " + name;
            } else if (name.empty()) {
                head += cppType(p.type);
            } else {
                head += declType(p.type, name);
            }
        }
        head += ")";
        line(head + " {");
        indent_++;
        block(fn.decl->body);
        if (!isVoidType(fn.ret) && fn.ret && fn.ret->kind != TypeKind::Reference &&
            !blockReturns(fn.decl->body)) {
            line("return {};");
        }
        indent_--;
        line("}");
        line();
        currentFn_ = savedFn;
        return;
    }
    line(signatureWithName(fn, fn.isMethod ? methodEmitName(fn) : fn.emitName, true) + " {");
    indent_++;
    block(fn.decl->body);
    if (!isVoidType(fn.ret) && fn.ret && fn.ret->kind != TypeKind::Reference &&
        !blockReturns(fn.decl->body)) {
        line("return {};");  // sema warned (MK7001): keep the C++ compilable
    }
    indent_--;
    line("}");
    line();
    currentFn_ = savedFn;
}

void Emitter::emitGlobal(const GlobalInfo& g) {
    if (g.isExtern) return;
    std::string decl = (g.isConst && !isFunctionType(g.type) ? "const " : "") +
                       declType(g.type, g.emitName);
    if (g.decl && g.decl->init) {
        decl += " = " + wrapConv(g.decl->init, expr(g.decl->init));
    } else {
        decl += "{}";
    }
    line(decl + ";");
}

void Emitter::emitEntryPoint() {
    const FuncInfo* main = sema_.mainFunc;
    if (main == nullptr) return;
    line();
    line("int main(int argc, char** argv) {");
    indent_++;
    line("mk_rt_init(argc, argv);");
    if (isVoidType(main->ret)) {
        line(main->emitName + "();");
        line("return 0;");
    } else {
        line("return static_cast<int>(" + main->emitName + "());");
    }
    indent_--;
    line("}");
}

// ---------------------------------------------------------------------------
// Statements
// ---------------------------------------------------------------------------
void Emitter::block(const BlockPtr& b) {
    if (!b) return;
    for (const StmtPtr& s : b->stmts) stmt(s);
}

bool Emitter::blockReturns(const BlockPtr& b) const {
    if (!b) return false;
    for (const StmtPtr& s : b->stmts) {
        if (stmtReturns(s)) return true;
    }
    return false;
}

bool Emitter::stmtReturns(const StmtPtr& s) const {
    if (!s) return false;
    switch (s->kind) {
        case StmtKind::Return:
            return true;
        case StmtKind::If: {
            auto i = std::static_pointer_cast<IfStmt>(s);
            if (!i->elseBlock) return false;
            if (!blockReturns(i->thenBlock)) return false;
            for (const auto& branch : i->elifs) {
                if (!blockReturns(branch.second)) return false;
            }
            return blockReturns(i->elseBlock);
        }
        case StmtKind::Match: {
            auto m = std::static_pointer_cast<MatchStmt>(s);
            auto exhaustive = sema_.matchExhaustive.find(m.get());
            if (exhaustive == sema_.matchExhaustive.end() || !exhaustive->second) return false;
            if (m->defaultBlock && !blockReturns(m->defaultBlock)) return false;
            for (const CaseClause& clause : m->cases) {
                if (!blockReturns(clause.body)) return false;
            }
            return true;
        }
        default:
            return false;
    }
}

std::string Emitter::stmtInline(const StmtPtr& s) const {
    if (!s) return std::string();
    switch (s->kind) {
        case StmtKind::Let: {
            auto l = std::static_pointer_cast<LetStmt>(s);
            auto found = sema_.letTypes.find(l.get());
            TypePtr t = found == sema_.letTypes.end() ? nullptr : found->second;
            // Aggregates and pointers are emitted without `const`: MKOD's checker already
// rejects assignment to a `let` binding, and methods (plus the objects a
// pointer refers to) must stay modifiable.
            const bool constBinding =
                !l->isVar && !isFunctionType(t) && !isStructType(t) && !isArrayType(t) &&
                !(t && (t->kind == TypeKind::Pointer || t->kind == TypeKind::Reference));
            std::string out = constBinding ? "const " : "";
            out += declType(t, safeName(l->name));
            out += l->init ? (" = " + wrapConv(l->init, expr(l->init))) : std::string("{}");
            return out;
        }
        case StmtKind::ExprStmt:
            return expr(std::static_pointer_cast<ExprStmt>(s)->expr);
        case StmtKind::Assign: {
            auto a = std::static_pointer_cast<AssignStmt>(s);
            return expr(a->target) + " " + opText(a->op) + " " +
                   wrapConv(a->value, expr(a->value));
        }
        default:
            return std::string();
    }
}

void Emitter::stmt(const StmtPtr& s) {
    if (!s) return;
    switch (s->kind) {
        case StmtKind::Let:
        case StmtKind::ExprStmt:
        case StmtKind::Assign:
            line(stmtInline(s) + ";");
            return;
        case StmtKind::If: {
            auto i = std::static_pointer_cast<IfStmt>(s);
            line("if (" + expr(i->cond) + ") {");
            indent_++;
            block(i->thenBlock);
            indent_--;
            for (const auto& branch : i->elifs) {
                line("} else if (" + expr(branch.first) + ") {");
                indent_++;
                block(branch.second);
                indent_--;
            }
            if (i->elseBlock) {
                line("} else {");
                indent_++;
                block(i->elseBlock);
                indent_--;
            }
            line("}");
            return;
        }
        case StmtKind::While: {
            auto w = std::static_pointer_cast<WhileStmt>(s);
            line("while (" + expr(w->cond) + ") {");
            indent_++;
            block(w->body);
            indent_--;
            line("}");
            return;
        }
        case StmtKind::For: {
            auto f = std::static_pointer_cast<ForStmt>(s);
            std::string init = stmtInline(f->init);
            std::string cond = f->cond ? expr(f->cond) : std::string("true");
            std::string step = stmtInline(f->step);
            line("for (" + init + "; " + cond + "; " + step + ") {");
            indent_++;
            block(f->body);
            indent_--;
            line("}");
            return;
        }
        case StmtKind::ForIn: {
            auto f = std::static_pointer_cast<ForInStmt>(s);
            auto typeFound = sema_.forInTypes.find(f.get());
            std::string elemType =
                cppType(typeFound == sema_.forInTypes.end() ? nullptr : typeFound->second);
            const std::string var = safeName(f->varName);
            TypePtr iterable = sema_.typeOf(f->iterable.get());
            if (iterable && iterable->kind == TypeKind::Range && f->iterable &&
                f->iterable->kind == ExprKind::Call) {
                auto rangeCall = std::static_pointer_cast<CallExpr>(f->iterable);
                std::string lo = "0";
                std::string hi = "0";
                if (!rangeCall->args.empty()) {
                    lo = wrapConv(rangeCall->args[0], expr(rangeCall->args[0]));
                }
                if (rangeCall->args.size() > 1) {
                    hi = wrapConv(rangeCall->args[1], expr(rangeCall->args[1]));
                }
                const std::string bound = tempName("hi");
                line("{");
                indent_++;
                line(elemType + " " + bound + " = " + hi + ";");
                line("for (" + elemType + " " + var + " = " + lo + "; " + var + " <= " + bound +
                     "; ++" + var + ") {");
                indent_++;
                block(f->body);
                indent_--;
                line("}");
                indent_--;
                line("}");
            } else {
                const std::string seq = tempName("seq");
                const std::string index = tempName("i");
                line("{");
                indent_++;
                line("const auto& " + seq + " = " + expr(f->iterable) + ";");
                line("for (std::size_t " + index + " = 0; " + index + " < " + seq + ".size(); ++" +
                     index + ") {");
                indent_++;
                line(elemType + " " + var + " = " + seq + "[" + index + "];");
                block(f->body);
                indent_--;
                line("}");
                indent_--;
                line("}");
            }
            return;
        }
        case StmtKind::Return: {
            auto r = std::static_pointer_cast<ReturnStmt>(s);
            if (r->value) {
                line("return " + wrapConv(r->value, expr(r->value)) + ";");
            } else {
                line("return;");
            }
            return;
        }
        case StmtKind::Break:
            line("break;");
            return;
        case StmtKind::Continue:
            line("continue;");
            return;
        case StmtKind::Match:
            match(std::static_pointer_cast<MatchStmt>(s));
            return;
        default:
            return;
    }
}

std::string Emitter::matchCondition(const CasePattern& pattern, const std::string& subject,
                                    const std::string& enumTypeName) const {
    switch (pattern.kind) {
        case PatternKind::Wildcard:
        case PatternKind::Binding:
            return "true";
        case PatternKind::Literal:
            return subject + " == " + wrapConv(pattern.literal, expr(pattern.literal));
        case PatternKind::Range: {
            std::string lo = wrapConv(pattern.literal, expr(pattern.literal));
            std::string hi = wrapConv(pattern.rangeHigh, expr(pattern.rangeHigh));
            return "(" + subject + " >= " + lo + " && " + subject + " <= " + hi + ")";
        }
        case PatternKind::EnumVariant:
            if (enumTypeName.empty()) return "false";
            return subject + " == " + enumTypeName + "::" + safeName(pattern.variant);
    }
    return "false";
}

void Emitter::match(const std::shared_ptr<MatchStmt>& m) {
    TypePtr subjectType = sema_.typeOf(m->value.get());
    const std::string enumName =
        (subjectType && subjectType->kind == TypeKind::Enum) ? subjectType->emitName : std::string();
    const std::string subject = tempName("match");
    line("{");
    indent_++;
    line("const auto " + subject + " = " + expr(m->value) + ";");
    for (size_t i = 0; i < m->cases.size(); ++i) {
        const CaseClause& clause = m->cases[i];
        line((i == 0 ? "if (" : "} else if (") + matchCondition(clause.pattern, subject, enumName) +
             ") {");
        indent_++;
        if (clause.pattern.kind == PatternKind::Binding) {
            line(cppType(subjectType) + " " + safeName(clause.pattern.bindingName) + " = " + subject +
                 ";");
        }
        block(clause.body);
        indent_--;
    }
    if (m->defaultBlock) {
        line(m->cases.empty() ? "{" : "} else {");
        indent_++;
        block(m->defaultBlock);
        indent_--;
        line("}");
    } else if (!m->cases.empty()) {
        line("}");
    }
    indent_--;
    line("}");
}

// ---------------------------------------------------------------------------
// Expressions
// ---------------------------------------------------------------------------
std::string Emitter::expr(const ExprPtr& e) const {
    if (!e) return "/* error */";
    switch (e->kind) {
        case ExprKind::Int: {
            auto lit = std::static_pointer_cast<IntLitExpr>(e);
            if (lit->isUnsigned) return std::to_string(lit->uvalue) + "ull";
            if (lit->value > 2147483647LL || lit->value < -2147483648LL) {
                return std::to_string(lit->value) + "ll";
            }
            return std::to_string(lit->value);
        }
        case ExprKind::Float:
            return floatText(std::static_pointer_cast<FloatLitExpr>(e)->value);
        case ExprKind::Bool:
            return std::static_pointer_cast<BoolLitExpr>(e)->value ? "true" : "false";
        case ExprKind::Char:
            return escapeChar(std::static_pointer_cast<CharLitExpr>(e)->value);
        case ExprKind::Null:
            return "nullptr";
        case ExprKind::String: {
            const std::string value = std::static_pointer_cast<StringLitExpr>(e)->value;
            // MKOD 1.0.2: a literal with an embedded NUL must keep its full length,
            // so it is emitted with an explicit size instead of `std::string(const char*)`.
            if (value.find('\0') != std::string::npos)
                return "mkod::str(\"" + escapeString(value) + "\", " +
                       std::to_string(value.size()) + "u)";
            return "mkod::str(\"" + escapeString(value) + "\")";
        }
        case ExprKind::Ident:
            if (const FuncInfo* fn = sema_.funcValueOf(e.get())) return "(&" + fn->emitName + ")";
            return identName(std::static_pointer_cast<IdentExpr>(e));
        case ExprKind::Self:
            return "(*this)";
        case ExprKind::InterpString: {
            auto is = std::static_pointer_cast<InterpStringExpr>(e);
            std::string out;
            for (size_t i = 0; i < is->text.size(); ++i) {
                if (!is->text[i].empty()) {
                    if (!out.empty()) out += " + ";
                    out += "mkod::str(\"" + escapeString(is->text[i]) + "\")";
                }
                if (i < is->exprs.size() && is->exprs[i]) {
                    if (!out.empty()) out += " + ";
                    out += "mkod::toString(" + expr(is->exprs[i]) + ")";
                }
            }
            return out.empty() ? std::string("mkod::str()") : ("(" + out + ")");
        }
        case ExprKind::Unary: {
            auto u = std::static_pointer_cast<UnaryExpr>(e);
            switch (u->op) {
                case Tok::Minus: return "(-" + expr(u->operand) + ")";
                case Tok::Plus: return "(+" + expr(u->operand) + ")";
                case Tok::Bang:
                case Tok::KwNot: return "(!" + expr(u->operand) + ")";
                case Tok::Tilde: return "(~" + expr(u->operand) + ")";
                case Tok::Star: return "(*" + expr(u->operand) + ")";
                case Tok::Amp: return "(&" + expr(u->operand) + ")";
                case Tok::KwDelete: return "(delete " + expr(u->operand) + ")";
                default: return "/* unsupported unary operator */";
            }
        }
        case ExprKind::Binary: {
            auto b = std::static_pointer_cast<BinaryExpr>(e);
            std::string lhs = expr(b->lhs);
            std::string rhs = expr(b->rhs);
            TypePtr leftType = sema_.typeOf(b->lhs.get());
            const bool integerOperands = isIntegerType(leftType);
            if (integerOperands && b->op == Tok::Slash) {
                return "mkod::checkedDiv(" + lhs + ", " + rhs + siteArgs(e->loc) + ")";
            }
            if (integerOperands && b->op == Tok::Percent) {
                return "mkod::checkedMod(" + lhs + ", " + rhs + siteArgs(e->loc) + ")";
            }
            return "(" + lhs + " " + opText(b->op) + " " + rhs + ")";
        }
        case ExprKind::Call:
            return call(std::static_pointer_cast<CallExpr>(e));
        case ExprKind::Index: {
            auto ix = std::static_pointer_cast<IndexExpr>(e);
            TypePtr baseType = sema_.typeOf(ix->base.get());
            std::string base = expr(ix->base);
            std::string index = expr(ix->index);
            if (isArrayType(baseType) || isStringType(baseType)) {
                return "(" + base + ")[mkod::checkIndex(static_cast<long long>(" + index + "), (" +
                       base + ").size(), \"array\"" + siteArgs(e->loc) + ")]";
            }
            return "(" + base + ")[" + index + "]";
        }
        case ExprKind::Member:
            return member(std::static_pointer_cast<MemberExpr>(e));
        case ExprKind::Cast: {
            auto c = std::static_pointer_cast<CastExpr>(e);
            TypePtr to = sema_.typeOf(e.get());
            const std::string inner = wrapConv(c->expr, expr(c->expr));
            if (isFunctionType(to)) {
                return "(static_cast<" + cppType(to) + ">(" + inner + "))";
            }
            return "mkod::castTo<" + cppType(to) + ">(" + inner + ")";
        }
        case ExprKind::StructInit: {
            auto si = std::static_pointer_cast<StructInitExpr>(e);
            auto found = sema_.structInits.find(si.get());
            const StructInfo* info = found == sema_.structInits.end() ? nullptr : found->second;
            if (info == nullptr) return "/* invalid aggregate initialiser */";
            return structInitialiser(info, *si);
        }
    }
    return "/* error */";
}

std::string Emitter::structInitialiserBody(const StructInfo* info, const StructInitExpr& si) const {
    std::vector<std::string> values(info->fields.size(), "{}");
    for (const FieldInit& f : si.fields) {
        const FieldInfo* fi = info->findField(f.name);
        if (fi == nullptr) continue;
        values[static_cast<size_t>(fi->index)] =
            f.value ? wrapConv(f.value, expr(f.value)) : std::string("{}");
    }
    std::string out = "{";
    for (size_t i = 0; i < values.size(); ++i) {
        if (i != 0) out += ", ";
        out += values[i];
    }
    out += "}";
    return out;
}

std::string Emitter::structInitialiser(const StructInfo* info, const StructInitExpr& si) const {
    return info->emitName + structInitialiserBody(info, si);
}

std::string Emitter::member(const std::shared_ptr<MemberExpr>& m) const {
    auto found = sema_.members.find(m.get());
    if (found == sema_.members.end()) {
        return "(" + expr(m->base) + ")." + safeName(m->name);
    }
    const MemberRef& ref = found->second;
    switch (ref.kind) {
        case MemberRef::Kind::EnumVariant: {
            TypePtr type = sema_.typeOf(m.get());
            std::string owner = (type && !type->emitName.empty()) ? type->emitName : ref.emitName;
            const size_t pos = owner.find("::");
            if (pos != std::string::npos) owner = owner.substr(0, pos);
            return owner + "::" + safeName(m->name);
        }
        case MemberRef::Kind::Qualified:
            if (const FuncInfo* fn = sema_.funcValueOf(m.get())) return "(&" + fn->emitName + ")";
            return ref.emitName;
        case MemberRef::Kind::Field:
        case MemberRef::Kind::Method: {
            const char* access = receiverOnPointer(m->base) ? "->" : ".";
            return "(" + expr(m->base) + ")" + access + safeName(m->name);
        }
    }
    return "/* invalid member access */";
}

std::string Emitter::call(const std::shared_ptr<CallExpr>& c) const {
    // Built-in method of an array / string or `len(x)`.
    auto builtin = sema_.builtinCalls.find(c.get());
    if (builtin != sema_.builtinCalls.end()) {
        std::string out = "mkod::" + builtin->second.op + "(";
        bool first = true;
        auto add = [&](const std::string& text) {
            if (!first) out += ", ";
            first = false;
            out += text;
        };
        if (c->callee && c->callee->kind == ExprKind::Member) {
            add(expr(std::static_pointer_cast<MemberExpr>(c->callee)->base));
        }
        for (const ExprPtr& a : c->args) add(wrapConv(a, expr(a)));
        out += ")";
        return out;
    }

    auto found = sema_.calls.find(c.get());
    if (found == sema_.calls.end()) return "/* unresolved call */";
    const CallTarget& target = found->second;
    auto argumentList = [&](size_t from) {
        std::string out;
        for (size_t i = from; i < c->args.size(); ++i) {
            if (i != from) out += ", ";
            out += wrapConv(c->args[i], expr(c->args[i]));
        }
        return out;
    };

    switch (target.kind) {
        case CallTarget::Kind::Range: {
            TypePtr type = sema_.typeOf(c.get());
            std::string elem = (type && type->elem) ? cppType(type->elem) : std::string("mkod::i32");
            return "mkod::Range<" + elem + ">{" + argumentList(0) + "}";
        }
        case CallTarget::Kind::Array: {
            TypePtr type = sema_.typeOf(c.get());
            std::string elem = (type && type->elem) ? cppType(type->elem) : std::string("mkod::i32");
            return "mkod::Array<" + elem + ">{" + argumentList(0) + "}";
        }
        case CallTarget::Kind::New: {
            const StructInfo* info = target.structType;
            if (info == nullptr) return "/* invalid new */";
            if (!c->args.empty() && c->args[0] && c->args[0]->kind == ExprKind::StructInit) {
                auto si = std::static_pointer_cast<StructInitExpr>(c->args[0]);
                auto initFound = sema_.structInits.find(si.get());
                const StructInfo* initialised =
                    initFound == sema_.structInits.end() ? info : initFound->second;
                return "new " + initialised->emitName + structInitialiserBody(initialised, *si);
            }
            return "new " + info->emitName + "{}";
        }
        case CallTarget::Kind::Method: {
            if (target.func != nullptr && !target.func->hasSelfParam()) {
                // Static method: emitted as a free function with a mangled name.
                return methodEmitName(*target.func) + "(" + argumentList(0) + ")";
            }
            if (c->callee && c->callee->kind == ExprKind::Member) {
                auto callee = std::static_pointer_cast<MemberExpr>(c->callee);
                const char* access = receiverOnPointer(callee->base) ? "->" : ".";
                return "(" + expr(callee->base) + ")" + access + safeName(callee->name) + "(" +
                       argumentList(0) + ")";
            }
            break;
        }
        case CallTarget::Kind::Function:
        case CallTarget::Kind::Extern:
            if (target.func != nullptr) {
                return target.func->emitName + "(" + argumentList(0) + ")";
            }
            break;
        case CallTarget::Kind::Indirect:
            return "(" + expr(c->callee) + ")(" + argumentList(0) + ")";
        default:
            break;
    }
    return "/* unresolved call */";
}

}  // namespace mkod
