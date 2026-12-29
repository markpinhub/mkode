// codegen.cpp - MKOD -> C++20 backend (MarkK 1.0)
#include "codegen.hpp"

#include <algorithm>
#include <functional>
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

// MKOD 1.0.5 stage 3(b): the C++ field that holds payload value `i` of a
// variant with data (`Shape::Circle(f64)` -> `p_Circle_0`).
std::string payloadField(const VariantInfo& v, size_t i) {
    return "p_" + safeName(v.name) + "_" + std::to_string(i);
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

// MKOD 1.0.6: one operand of an expression whose evaluation order is observable.
// `text` is the C++ text of the operand as it stands; `effect` says that the
// operand can call a function, panic or mutate something, and `literal` that it
// is a constant whose value cannot change.
struct OrderedOperand {
    std::string text;
    bool effect = false;
    bool literal = false;
};

class Emitter {
public:
    Emitter(const Program& program, const SemaResult& sema, const CodegenOptions& options)
        : program_(program), sema_(sema), options_(options) {
        // MKOD 1.0.5 stage 7: the root module owns the entry point, the
        // interface dispatchers and the generic instances.
        if (sema_.rootModule != nullptr && sema_.rootModule->mod != nullptr)
            rootModuleName_ = sema_.rootModule->mod->name;
    }

    std::string run();

    // MKOD 1.0.5 stage 7: emit only one module's definitions (empty: whole program).
    void setOnlyModule(const std::string& name) { onlyModule_ = name; }

private:
    // ---- output helpers ----------------------------------------------------
    void line(const std::string& text = std::string());
    void raw(const std::string& text);
    std::string pad() const;

    // ---- naming ------------------------------------------------------------
    std::string cppType(const TypePtr& t) const;
    std::string declType(const TypePtr& t, const std::string& name) const;
    // MKOD 1.0.5 stage 5: an extern "C" parameter of function type keeps the raw
    // C function-pointer ABI, so the declaration is spelled `R (*)(A...)` and the
    // call site unwraps the closure with mkod::rawFn.
    std::string externCType(const TypePtr& t, const std::string& name) const;
    std::string identName(const std::shared_ptr<IdentExpr>& id) const;
    std::string tempName(const char* what) const;
    bool receiverOnPointer(const ExprPtr& base) const;
    // MKOD 1.0.5 stage 5: closures. A lambda is emitted as a free function whose
    // first parameter is the environment block; captured names are read from it.
    std::string captureRef(const std::string& name) const;
    static std::string lambdaEnvName(const FuncInfo& fn);
    std::string lambdaEnvField(size_t index) const;
    std::string lambdaParam(const ParamInfo& p, bool withName) const;
    void emitLambdaEnv(const FuncInfo& fn);
    void emitLambdaPrototype(const FuncInfo& fn);
    void emitLambda(const FuncInfo& fn);

    // ---- expressions -------------------------------------------------------
    std::string expr(const ExprPtr& e) const;
    // MKOD 1.0.6: C++ leaves the order of evaluation of function arguments and of
    // the operands of a binary operator unspecified (MSVC evaluates them right to
    // left), while MKOD evaluates left to right like the native backend. When two
    // or more operands that are not constants are in play and one of them can
    // have an effect (a call, a panic, a mutation), `ordered` wraps the
    // expression in an immediately invoked lambda that binds every operand to a
    // named reference in source order.
    bool exprHasEffects(const ExprPtr& e) const;
    static bool exprIsLiteral(const ExprPtr& e);
    std::string ordered(const std::vector<OrderedOperand>& operands,
                        const std::function<std::string(const std::vector<std::string>&)>& build) const;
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
                               const TypePtr& subjectType) const;
    // MKOD 1.0.5 stage 3(b): payload enums.
    std::string enumCtorExpr(const EnumInfo& info, int variantIndex,
                             const std::vector<ExprPtr>& args) const;
    std::string patternBinding(const CasePattern& pattern, const std::string& subject,
                               const TypePtr& subjectType) const;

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
    // MKOD 1.0.5 stage 2: one dispatcher per interface method.
    void emitInterfaceDispatchers();
    // MKOD 1.0.5 stage 7: the prototypes of those dispatchers, emitted by every
    // unit that does not define them.
    void emitInterfaceDispatcherPrototypes();
    // MKOD 1.0.5 stage 7: which module owns a definition in this unit.
    bool ownsModule(const Module* m) const;
    bool ownsFunc(const FuncInfo& fn) const;
    bool isRootUnit() const;
    void emitFunction(const FuncInfo& fn);
    void emitGlobal(const GlobalInfo& g);
    void emitEntryPoint();

    const Program& program_;
    const SemaResult& sema_;
    CodegenOptions options_;
    std::string onlyModule_;      // MKOD 1.0.5 stage 7: empty -> whole program
    std::string rootModuleName_;  // name of the root module (entry point owner)
    std::string out_;
    int indent_ = 0;
    mutable int tempCounter_ = 0;
    // MKOD 1.0.2: name of the function whose body is being emitted; used by
    // `siteArgs` for the `in fn <name>` part of a panic.
    std::string currentFn_;
    // MKOD 1.0.5 stage 4: return type of the function being emitted; `expr?`
    // builds the `return None / Err(...)` of that type.
    TypePtr currentRet_;
    // Statements queued by `expr?`; `line()` emits them before the statement
    // that needs them (`expr()` is const, so the queue is mutable).
    mutable std::vector<std::string> pending_;
    std::set<std::string> emittedPrototypes_;
    std::set<std::string> emittedExterns_;
    std::unordered_map<std::string, const StructInfo*> structByEmit_;
    // MKOD 1.0.5 stage 5: the lambdas whose bodies are being emitted, innermost
    // last. `captureRef` consults the innermost one to reach its environment.
    mutable std::vector<const FuncInfo*> lambdaFrames_;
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

CodegenResult generateCppUnit(const Program& program, const SemaResult& sema,
                              const CodegenOptions& options, const std::string& moduleName) {
    Emitter emitter(program, sema, options);
    emitter.setOnlyModule(moduleName);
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
    // MKOD 1.0.5 stage 4: a statement queued by `expr?` runs before this line.
    if (!pending_.empty()) {
        std::vector<std::string> queued;
        queued.swap(pending_);
        for (const std::string& q : queued) line(q);
    }
    if (text.empty()) {
        out_ += "\n";
        return;
    }
    out_ += pad();
    out_ += text;
    out_ += "\n";
}

void Emitter::raw(const std::string& text) { out_ += text; }

std::string Emitter::tempName(const char* what) const {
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
        case TypeKind::Interface: return "mkod::IfaceValue";   // MKOD 1.0.5 stage 2
        case TypeKind::Option:   // MKOD 1.0.5 stage 4
            return "mkod::Option<" + cppType(t->elem) + ">";
        case TypeKind::Result:
            return "mkod::Result<" + cppType(t->elem) + ", " + cppType(t->elem2) + ">";
        // MKOD 1.0.6 stage 3: Box<T>, Rc<T> and Weak<T>.
        case TypeKind::Box:
            return "mkod::Box<" + cppType(t->elem) + ">";
        case TypeKind::Rc:
            return "mkod::Rc<" + cppType(t->elem) + ">";
        case TypeKind::Weak:
            return "mkod::Weak<" + cppType(t->elem) + ">";
        case TypeKind::Null: return "std::nullptr_t";
        case TypeKind::Range: return "mkod::Range<" + cppType(t->elem) + ">";
        case TypeKind::Function: {
            // MKOD 1.0.5 stage 5: a function value is a closure - the code
            // address plus its environment (see mkod::Fn in runtime.hpp).
            std::string out = "mkod::Fn<" + cppType(t->fnRet);
            for (size_t i = 0; i < t->fnParams.size(); ++i) out += ", " + cppType(t->fnParams[i]);
            out += ">";
            return out;
        }
        default: return "int";
    }
}

// Declarator for a name of type `t`. Every MKOD type - function values
// included, since they lower to mkod::Fn - is spelled `Type name`.
std::string Emitter::declType(const TypePtr& t, const std::string& name) const {
    return cppType(t) + " " + name;
}

// MKOD 1.0.5 stage 5: the declarator of an extern "C" parameter. The runtime
// takes a bare code address there (`mk_thread_spawn(int32_t (*)(void*), void*)`),
// so a function type keeps the plain C spelling instead of mkod::Fn. A function
// pointer needs its name in the middle: `R (*name)(A...)`.
std::string Emitter::externCType(const TypePtr& t, const std::string& name) const {
    if (!isFunctionType(t)) return declType(t, name);
    std::string out = cppType(t->fnRet) + " (*" + name + ")(";
    for (size_t i = 0; i < t->fnParams.size(); ++i) {
        if (i) out += ", ";
        out += cppType(t->fnParams[i]);
    }
    out += ")";
    return out;
}

std::string Emitter::identName(const std::shared_ptr<IdentExpr>& id) const {
    auto found = sema_.identNames.find(id.get());
    if (found != sema_.identNames.end()) return found->second;
    return captureRef(id->name);
}

// MKOD 1.0.5 stage 5: the C++ spelling of a name read inside a lambda body. A
// name the innermost lambda captured lives in its environment; anything else is
// an ordinary local (or a field of `(*this)`).
std::string Emitter::captureRef(const std::string& name) const {
    if (!lambdaFrames_.empty()) {
        const FuncInfo* current = lambdaFrames_.back();
        auto found = sema_.lambdaCaptures.find(current);
        if (found != sema_.lambdaCaptures.end()) {
            for (size_t i = 0; i < found->second.size(); ++i) {
                if (found->second[i].name == name) return lambdaEnvField(i);
            }
        }
    }
    if (name == "self") return "(*this)";
    return safeName(name);
}

std::string Emitter::lambdaEnvName(const FuncInfo& fn) { return fn.emitName + "_env"; }

std::string Emitter::lambdaEnvField(size_t index) const {
    return "__mkod_env.c" + std::to_string(index);
}

// MKOD 1.0.5 stage 5: the same spelling `signatureWithName` uses for a
// parameter, shared by the lambda prototype and definition.
std::string Emitter::lambdaParam(const ParamInfo& p, bool withName) const {
    const bool dynamicArray = p.type && p.type->kind == TypeKind::Array && p.type->arraySize < 0;
    const std::string name = (withName && !p.name.empty()) ? safeName(p.name) : std::string();
    if (dynamicArray) {
        std::string out = "const " + cppType(p.type) + "&";
        if (!name.empty()) out += " " + name;
        return out;
    }
    if (name.empty()) return cppType(p.type);
    return declType(p.type, name);
}

// MKOD 1.0.5 stage 5: the environment a lambda captures into. It is a plain
// struct with one field per captured value, so the closure keeps its own copy
// after the frame that created it is gone.
void Emitter::emitLambdaEnv(const FuncInfo& fn) {
    auto found = sema_.lambdaCaptures.find(&fn);
    if (found == sema_.lambdaCaptures.end() || found->second.empty()) return;
    line("struct " + lambdaEnvName(fn) + " {");
    indent_++;
    for (size_t i = 0; i < found->second.size(); ++i) {
        line(declType(found->second[i].type, "c" + std::to_string(i)) + "{};");
    }
    indent_--;
    line("};");
    line();
}

void Emitter::emitLambdaPrototype(const FuncInfo& fn) {
    if (!emittedPrototypes_.insert(fn.emitName).second) return;
    std::string out = cppType(fn.ret) + " " + fn.emitName + "(void*";
    for (const ParamInfo& p : fn.params) out += ", " + lambdaParam(p, false);
    line(out + ");");
}

void Emitter::emitLambda(const FuncInfo& fn) {
    if (!fn.decl || !fn.decl->body) return;
    const std::string savedFn = currentFn_;
    const TypePtr savedRet = currentRet_;
    currentFn_ = fn.name;
    currentRet_ = fn.ret;
    pending_.clear();
    std::string head = cppType(fn.ret) + " " + fn.emitName + "(void* __mkod_env_raw";
    for (const ParamInfo& p : fn.params) head += ", " + lambdaParam(p, true);
    line(head + ") {");
    indent_++;
    auto found = sema_.lambdaCaptures.find(&fn);
    if (found != sema_.lambdaCaptures.end() && !found->second.empty()) {
        line(lambdaEnvName(fn) + "& __mkod_env = *static_cast<" + lambdaEnvName(fn) +
             "*>(__mkod_env_raw);");
    } else {
        line("(void)__mkod_env_raw;");
    }
    lambdaFrames_.push_back(&fn);
    block(fn.decl->body);
    lambdaFrames_.pop_back();
    if (!isVoidType(fn.ret) && fn.ret && fn.ret->kind != TypeKind::Reference &&
        !blockReturns(fn.decl->body)) {
        line("return {};");
    }
    indent_--;
    line("}");
    line();
    currentFn_ = savedFn;
    currentRet_ = savedRet;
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
        case ConvKind::Interface: {
            // MKOD 1.0.5 stage 2: box a struct into {data, tag}.
            TypePtr from = sema_.typeOf(e.get());
            const StructInfo* st = (from && from->kind == TypeKind::Struct)
                                       ? static_cast<const StructInfo*>(from->decl)
                                       : nullptr;
            const int tag = st != nullptr ? sema_.tagOf(st) : 0;
            return "mkod::ifaceBox<" + cppType(from) + ">(" + text + ", " +
                   std::to_string(tag) + ")";
        }
        default: return text;
    }
}

// MKOD 1.0.6: a constant operand - its value cannot change while the other
// operands are evaluated, so it needs no slot in the ordered form.
bool Emitter::exprIsLiteral(const ExprPtr& e) {
    if (!e) return false;
    switch (e->kind) {
        case ExprKind::Int:
        case ExprKind::Float:
        case ExprKind::Bool:
        case ExprKind::Char:
        case ExprKind::Null:
        case ExprKind::String: return true;
        default: return false;
    }
}

// MKOD 1.0.6: can the expression call a function, panic or mutate something?
// The native backend evaluates the parts of an expression left to right, so an
// effect next to a read of a variable can change what the read sees; the MSVC
// backend has to name the operands in that order (see `ordered`).
bool Emitter::exprHasEffects(const ExprPtr& e) const {
    if (!e) return false;
    switch (e->kind) {
        // Every call: a user function, a method, an extern, a builtin (`unwrap`
        // panics, `push` mutates), a closure, a constructor.
        case ExprKind::Call: return true;
        // `?` returns from the function; a match expression runs its arms.
        case ExprKind::Try:
        case ExprKind::MatchExpr: return true;
        case ExprKind::Await:
            return exprHasEffects(std::static_pointer_cast<AwaitExpr>(e)->expr);
        case ExprKind::Unary: {
            auto u = std::static_pointer_cast<UnaryExpr>(e);
            if (u->op == Tok::KwDelete) return true;
            return exprHasEffects(u->operand);
        }
        case ExprKind::Binary: {
            auto b = std::static_pointer_cast<BinaryExpr>(e);
            // An integer division or modulo checks for zero and overflows.
            if ((b->op == Tok::Slash || b->op == Tok::Percent) &&
                isIntegerType(sema_.typeOf(b->lhs.get())))
                return true;
            return exprHasEffects(b->lhs) || exprHasEffects(b->rhs);
        }
        case ExprKind::InterpString: {
            auto is = std::static_pointer_cast<InterpStringExpr>(e);
            for (const ExprPtr& part : is->exprs) {
                if (exprHasEffects(part)) return true;
            }
            return false;
        }
        case ExprKind::Cast: {
            auto c = std::static_pointer_cast<CastExpr>(e);
            TypePtr to = sema_.typeOf(e.get());
            // `n as Color` checks that n is one of the variant values.
            if (to && to->kind == TypeKind::Enum && to->decl != nullptr &&
                isIntegerType(sema_.typeOf(c->expr.get())))
                return true;
            return exprHasEffects(c->expr);
        }
        case ExprKind::Index: {
            auto ix = std::static_pointer_cast<IndexExpr>(e);
            TypePtr baseType = sema_.typeOf(ix->base.get());
            // An array or string index is bounds-checked (checkIndex panics).
            if (isArrayType(baseType) || isStringType(baseType)) return true;
            return exprHasEffects(ix->base) || exprHasEffects(ix->index);
        }
        case ExprKind::Member:
            return exprHasEffects(std::static_pointer_cast<MemberExpr>(e)->base);
        case ExprKind::StructInit: {
            auto si = std::static_pointer_cast<StructInitExpr>(e);
            for (const FieldInit& f : si->fields) {
                if (exprHasEffects(f.value)) return true;
            }
            return false;
        }
        case ExprKind::Lambda: return false;
        default: return false;
    }
}

// MKOD 1.0.6: builds `build(names)` where `names[i]` is the C++ text to use for
// operand i. If no operand has an effect, or fewer than two of them can change
// while the others are evaluated, the expression is left as it is. Otherwise
// every non-constant operand is bound to a named forwarding reference inside an
// immediately invoked lambda, in source order, and the expression uses those
// names - so the operands are evaluated left to right exactly like the native
// backend, whatever order the C++ compiler would have picked.
std::string Emitter::ordered(
    const std::vector<OrderedOperand>& operands,
    const std::function<std::string(const std::vector<std::string>&)>& build) const {
    size_t effects = 0;
    size_t live = 0;
    std::vector<std::string> names;
    names.reserve(operands.size());
    for (const OrderedOperand& o : operands) {
        if (o.effect) ++effects;
        if (!o.literal) ++live;
        names.push_back(o.text);
    }
    if (effects == 0 || live < 2) return build(names);
    std::string out = "([&]() -> decltype(auto) { ";
    for (size_t i = 0; i < operands.size(); ++i) {
        if (operands[i].literal) continue;
        const std::string name = "__o" + std::to_string(i);
        out += "auto&& " + name + " = " + operands[i].text + "; ";
        names[i] = name;
    }
    out += "return " + build(names) + "; }())";
    return out;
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

// MKOD 1.0.5 stage 7: does this unit own the definitions of `m`? With no
// `onlyModule_` every module is owned (the whole-program translation unit).
bool Emitter::ownsModule(const Module* m) const {
    if (onlyModule_.empty()) return true;
    if (m == nullptr) return onlyModule_ == rootModuleName_;   // safety: emitted once
    return m->name == onlyModule_;
}

// A monomorphized generic instance depends on the types of the module that
// *calls* it, which is not part of the declaring module's dependency closure.
// The root unit is recompiled whenever anything in the program changes, so all
// instances are emitted there.
bool Emitter::ownsFunc(const FuncInfo& fn) const {
    if (onlyModule_.empty()) return true;
    if (!fn.typeSubst.empty()) return onlyModule_ == rootModuleName_;
    return ownsModule(fn.module);
}

bool Emitter::isRootUnit() const { return onlyModule_.empty() || onlyModule_ == rootModuleName_; }

std::string Emitter::run() {
    line("// Generated by the MarkK 1.0 compiler (MKOD) from " + options_.sourceName + ".");
    if (!onlyModule_.empty()) line("// Translation unit of module " + onlyModule_ + ".");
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
    // MKOD 1.0.5 stage 2: dispatchers for interface methods need the structs.
    // MKOD 1.0.5 stage 7: only the root unit defines them; every other unit
    // carries their prototypes.
    if (isRootUnit()) emitInterfaceDispatchers();
    else emitInterfaceDispatcherPrototypes();

    // MKOD 1.0.5 stage 5: the environment struct of every closure. It must be
    // complete before the function that creates the closure is emitted.
    bool anyLambdaEnv = false;
    for (const FuncInfo* lam : sema_.lambdaOrder) {
        if (lam == nullptr) continue;
        auto caps = sema_.lambdaCaptures.find(lam);
        if (caps == sema_.lambdaCaptures.end() || caps->second.empty()) continue;
        emitLambdaEnv(*lam);
        anyLambdaEnv = true;
    }
    if (anyLambdaEnv) line();

    // 5. Prototypes.
    for (const ModuleInfo* mod : sema_.modules) {
        for (const FuncDeclPtr& fd : mod->mod->funcs) {
            auto byDecl = sema_.funcByDecl.find(fd.get());
            if (byDecl == sema_.funcByDecl.end() || byDecl->second == nullptr) continue;
            const FuncInfo* info = byDecl->second;
            // Instance methods live inside their struct; static methods are
            // free functions and need a prototype like any other function.
            if (info->isMethod && info->hasSelfParam()) continue;
            if (info->isExtern) continue;
            if (info->isGeneric) continue;   // MKOD 1.0.5 stage 1: template, never emitted
            if (fd->name == "main" && mod == sema_.rootModule) continue;
            const std::string emitName = info->isMethod ? methodEmitName(*info) : info->emitName;
            if (!emittedPrototypes_.insert(emitName).second) continue;
            line(signatureWithName(*info, emitName, true) + ";");
        }
    }
    // MKOD 1.0.5 stage 7: a static method (a method without `self`) is a free
    // function whose name is derived from its struct. In a single translation
    // unit its definition is always emitted before any caller; with one unit per
    // module every unit needs the prototype because the definition lives in the
    // struct's own module.
    for (const ModuleInfo* mod : sema_.modules) {
        for (const StructDeclPtr& sd : mod->mod->structs) {
            for (const FuncDeclPtr& md : sd->methods) {
                auto found = mod->funcs.find(sd->name + "." + md->name);
                if (found == mod->funcs.end() || found->second == nullptr) continue;
                const FuncInfo* info = found->second;
                if (info->hasSelfParam()) continue;   // instance method: declared in the struct
                if (info->isExtern || info->isGeneric) continue;
                const std::string emitName = methodEmitName(*info);
                if (!emittedPrototypes_.insert(emitName).second) continue;
                line(signatureWithName(*info, emitName, true) + ";");
            }
        }
    }
    // MKOD 1.0.5 stage 5: a lambda's prototype - its first parameter is the
    // environment block the closure carries.
    for (const FuncInfo* lam : sema_.lambdaOrder) {
        if (lam != nullptr) emitLambdaPrototype(*lam);
    }
    line();

    // 6. Method definitions, then free function definitions.
    for (const ModuleInfo* mod : sema_.modules) {
        for (const StructDeclPtr& sd : mod->mod->structs) {
            for (const FuncDeclPtr& md : sd->methods) {
                auto found = mod->funcs.find(sd->name + "." + md->name);
                if (found != mod->funcs.end() && ownsFunc(*found->second)) emitFunction(*found->second);
            }
        }
    }
    for (const ModuleInfo* mod : sema_.modules) {
        for (const FuncDeclPtr& fd : mod->mod->funcs) {
            auto byDecl = sema_.funcByDecl.find(fd.get());
            if (byDecl == sema_.funcByDecl.end() || byDecl->second == nullptr) continue;
            if (byDecl->second->isExtern) continue;
            if (byDecl->second->isGeneric) continue;   // template, never emitted
            if (!ownsFunc(*byDecl->second)) continue;
            emitFunction(*byDecl->second);
        }
    }
    // MKOD 1.0.5 stage 5: lambda definitions, one per closure. A lambda belongs
    // to the module whose body created it.
    for (const FuncInfo* lam : sema_.lambdaOrder) {
        if (lam != nullptr && ownsFunc(*lam)) emitLambda(*lam);
    }

    // 7. Global definitions.
    for (const ModuleInfo* mod : sema_.modules) {
        for (const auto& gd : mod->mod->globals) {
            auto found = mod->globals.find(gd->name);
            if (found != mod->globals.end() && ownsModule(found->second->module))
                emitGlobal(*found->second);
        }
    }

    // 8. The C++ entry point (root unit only).
    if (isRootUnit()) emitEntryPoint();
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
    // MKOD 1.0.5 stage 5: a function-typed parameter keeps the raw C function
    // pointer ABI (see externCType).
    out += cppType(fn.ret) + " " + fn.emitName + "(";
    bool first = true;
    for (const ParamInfo& p : fn.params) {
        if (!first) out += ", ";
        first = false;
        if (!p.name.empty()) {
            out += externCType(p.type, safeName(p.name));
        } else {
            out += externCType(p.type, "");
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
    // MKOD 1.0.5 stage 3(b): an enum with data is a tagged struct - one field
    // per payload value, so `str` and struct payloads keep their C++ type.
    if (info.hasPayload) {
        line("struct " + info.emitName + " {");
        indent_++;
        line("int tag = 0;");
        for (const VariantInfo& v : info.variants) {
            for (size_t i = 0; i < v.payloadTypes.size(); ++i) {
                line(cppType(v.payloadTypes[i]) + " " + payloadField(v, i) + "{};");
            }
        }
        indent_--;
        line("};");
        line();
        return;
    }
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

// MKOD 1.0.5 stage 2: one free function per interface method that switches on
// the implementation tag and calls the implementing struct's method.
void Emitter::emitInterfaceDispatcherPrototypes() {
    bool any = false;
    for (const InterfaceInfo* iface : sema_.interfaces) {
        if (iface == nullptr) continue;
        for (const InterfaceMethodInfo& m : iface->methods) {
            std::string head = cppType(m.ret) + " " + iface->emitName + "__" + safeName(m.name) +
                               "(mkod::IfaceValue self";
            for (size_t i = 0; i < m.params.size(); ++i) {
                head += ", " + cppType(m.params[i]);
            }
            head += ")";
            line(head + ";");
            any = true;
        }
    }
    if (any) line();
}

void Emitter::emitInterfaceDispatchers() {
    for (const InterfaceInfo* iface : sema_.interfaces) {
        if (iface == nullptr) continue;
        const std::vector<const ImplInfo*> impls = sema_.implsOf(iface);
        for (size_t slot = 0; slot < iface->methods.size(); ++slot) {
            const InterfaceMethodInfo& m = iface->methods[slot];
            std::string head = cppType(m.ret) + " " + iface->emitName + "__" + safeName(m.name) +
                               "(mkod::IfaceValue self";
            std::string callArgs;
            for (size_t i = 0; i < m.params.size(); ++i) {
                const std::string pname = "p" + std::to_string(i);
                head += ", " + declType(m.params[i], pname);
                if (!callArgs.empty()) callArgs += ", ";
                callArgs += pname;
            }
            head += ")";
            line(head + " {");
            indent_++;
            for (const ImplInfo* impl : impls) {
                const FuncInfo* fn = impl->method(m.name);
                if (fn == nullptr) continue;
                std::string call = "static_cast<" + impl->type->emitName +
                                   "*>(self.data)->" + safeName(m.name) + "(" + callArgs + ")";
                if (isVoidType(m.ret)) {
                    line("if (self.tag == " + std::to_string(impl->tag) + ") { " + call + "; return; }");
                } else {
                    line("if (self.tag == " + std::to_string(impl->tag) + ") return " + call + ";");
                }
            }
            if (!isVoidType(m.ret)) line("return {};");
            indent_--;
            line("}");
        }
        line();
    }
}

void Emitter::emitFunction(const FuncInfo& fn) {
    if (!fn.decl || !fn.decl->body) return;
    const std::string savedFn = currentFn_;
    const TypePtr savedRet = currentRet_;
    currentFn_ = fn.name;
    currentRet_ = fn.ret;
    pending_.clear();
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
        currentRet_ = savedRet;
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
    currentRet_ = savedRet;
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
            // Locals are emitted without `const`: MKOD's checker already rejects
            // assignment to a `let` binding, and a `const` local makes `&x` a
            // `const T*` (a `ptr T` out-parameter rejects it) while writing
            // through that pointer would be undefined behaviour for MSVC.
            std::string out;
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
        case StmtKind::Defer: {
            // MKOD 1.0.5 stage 4: an RAII guard runs the statement on every exit
            // path of the enclosing block (fallthrough, return, break, continue).
            auto d = std::static_pointer_cast<DeferStmt>(s);
            const std::string id = tempName("defer");
            line("mkod::DeferGuard " + id + "{[&]() { " + stmtInline(d->stmt) + "; }};");
            return;
        }
        case StmtKind::If: {
            auto i = std::static_pointer_cast<IfStmt>(s);
            // MKOD 1.0.5 stage 4: build every condition first, so the statements
            // queued by `expr?` are emitted before the whole if-chain.
            const std::string cond = expr(i->cond);
            std::vector<std::string> elifConds;
            for (const auto& branch : i->elifs) elifConds.push_back(expr(branch.first));
            line("if (" + cond + ") {");
            indent_++;
            block(i->thenBlock);
            indent_--;
            for (size_t k = 0; k < i->elifs.size(); ++k) {
                line("} else if (" + elifConds[k] + ") {");
                indent_++;
                block(i->elifs[k].second);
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
                // MKOD 1.0.6: the lower bound is evaluated before the upper one
                // (C++ would leave the order of the two initialisers open).
                const std::string start = tempName("lo");
                line("{");
                indent_++;
                line(elemType + " " + start + " = " + lo + ";");
                line(elemType + " " + bound + " = " + hi + ";");
                line("for (" + elemType + " " + var + " = " + start + "; " + var + " <= " + bound +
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
                                    const TypePtr& subjectType) const {
    const EnumInfo* enumInfo =
        (subjectType && subjectType->kind == TypeKind::Enum)
            ? static_cast<const EnumInfo*>(subjectType->decl)
            : nullptr;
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
            if (enumInfo == nullptr) return "false";
            if (enumInfo->hasPayload) {
                // MKOD 1.0.5 stage 3(b): the tag word of the tagged struct.
                const VariantInfo* v = enumInfo->findVariant(pattern.variant);
                if (v == nullptr) return "false";
                return subject + ".tag == " + std::to_string(v->value);
            }
            return subject + " == " + enumInfo->emitName + "::" + safeName(pattern.variant);
    }
    return "false";
}

// MKOD 1.0.5 stage 3(b): the declarations a `case` arm starts with - the bound
// subject (`case x:`) or the payload values of a variant (`case Circle(r):`).
std::string Emitter::patternBinding(const CasePattern& pattern, const std::string& subject,
                                    const TypePtr& subjectType) const {
    if (pattern.kind == PatternKind::Binding) {
        return cppType(subjectType) + " " + safeName(pattern.bindingName) + " = " + subject + "; ";
    }
    if (pattern.kind != PatternKind::EnumVariant || pattern.bindings.empty()) return std::string();
    const EnumInfo* enumInfo =
        (subjectType && subjectType->kind == TypeKind::Enum)
            ? static_cast<const EnumInfo*>(subjectType->decl)
            : nullptr;
    const VariantInfo* v = enumInfo ? enumInfo->findVariant(pattern.variant) : nullptr;
    if (v == nullptr) return std::string();
    std::string out;
    for (size_t i = 0; i < pattern.bindings.size() && i < v->payloadTypes.size(); ++i) {
        if (pattern.bindings[i].empty()) continue;   // '_'
        out += cppType(v->payloadTypes[i]) + " " + safeName(pattern.bindings[i]) + " = " + subject +
               "." + payloadField(*v, i) + "; ";
    }
    return out;
}

void Emitter::match(const std::shared_ptr<MatchStmt>& m) {
    TypePtr subjectType = sema_.typeOf(m->value.get());
    const std::string subject = tempName("match");
    line("{");
    indent_++;
    line("const auto " + subject + " = " + expr(m->value) + ";");
    for (size_t i = 0; i < m->cases.size(); ++i) {
        const CaseClause& clause = m->cases[i];
        line((i == 0 ? "if (" : "} else if (") +
             matchCondition(clause.pattern, subject, subjectType) + ") {");
        indent_++;
        const std::string bind = patternBinding(clause.pattern, subject, subjectType);
        if (!bind.empty()) line(bind);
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
    // MKOD 1.0.6: `include_text("path")` - the text the semantic pass read from
    // the file, emitted as a string literal exactly like a literal in the source.
    auto included = sema_.includedTexts.find(e.get());
    if (included != sema_.includedTexts.end()) {
        const std::string& value = included->second;
        if (value.find('\0') != std::string::npos)
            return "mkod::str(\"" + escapeString(value) + "\", " +
                   std::to_string(value.size()) + "u)";
        return "mkod::str(\"" + escapeString(value) + "\")";
    }
    switch (e->kind) {
        case ExprKind::MatchExpr: {
            // MKOD 1.0.5 stage 3: an immediately invoked lambda holds the arms.
            auto me = std::static_pointer_cast<MatchExpr>(e);
            TypePtr subjectType = sema_.typeOf(me->value.get());
            const std::string subject = tempName("mexpr");
            const TypePtr resultType = sema_.typeOf(e.get());
            std::string out = "([&]() -> " + cppType(resultType) + " { const auto " + subject +
                              " = " + expr(me->value) + "; ";
            for (const auto& arm : me->cases) {
                out += "if (" + matchCondition(arm.first, subject, subjectType) + ") { ";
                out += patternBinding(arm.first, subject, subjectType);
                out += "return " + expr(arm.second) + "; } ";
            }
            if (me->defaultExpr) out += "return " + expr(me->defaultExpr) + "; ";
            out += "}())";
            return out;
        }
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
            // MKOD 1.0.5 stage 4: the bare `None` constructor.
            if (sema_.builtinCtors.count(e.get()) != 0)
                return cppType(sema_.typeOf(e.get())) + "::none()";
            return identName(std::static_pointer_cast<IdentExpr>(e));
        case ExprKind::Self: {
            // MKOD 1.0.5 stage 5: `self` captured by a closure in a method.
            auto captured = sema_.captureIndex.find(e.get());
            if (captured != sema_.captureIndex.end())
                return lambdaEnvField(static_cast<size_t>(captured->second));
            return "(*this)";
        }
        case ExprKind::Lambda: {
            // MKOD 1.0.5 stage 5: build the environment from the captured values
            // and hand the lambda's code plus that environment to mkod::Fn.
            auto lam = std::static_pointer_cast<LambdaExpr>(e);
            auto found = sema_.lambdaFuncs.find(lam.get());
            if (found == sema_.lambdaFuncs.end() || found->second == nullptr)
                return "/* unresolved lambda */";
            const FuncInfo& fn = *found->second;
            std::string env;
            auto caps = sema_.lambdaCaptures.find(&fn);
            if (caps != sema_.lambdaCaptures.end() && !caps->second.empty()) {
                env = "new " + lambdaEnvName(fn) + "{";
                for (size_t i = 0; i < caps->second.size(); ++i) {
                    if (i) env += ", ";
                    env += captureRef(caps->second[i].name);
                }
                env += "}";
            } else {
                env = "nullptr";
            }
            return cppType(sema_.typeOf(e.get())) + "::of(&" + fn.emitName + ", " + env + ")";
        }
        case ExprKind::InterpString: {
            auto is = std::static_pointer_cast<InterpStringExpr>(e);
            // MKOD 1.0.6: the parts of an interpolation are evaluated left to
            // right like the native backend - `operator+` does not order its
            // operands in C++ (MSVC evaluates them right to left).
            std::vector<OrderedOperand> parts;
            for (size_t i = 0; i < is->text.size(); ++i) {
                if (!is->text[i].empty()) {
                    parts.push_back(OrderedOperand{
                        "mkod::str(\"" + escapeString(is->text[i]) + "\")", false, true});
                }
                if (i < is->exprs.size() && is->exprs[i]) {
                    parts.push_back(OrderedOperand{
                        "mkod::toString(" + expr(is->exprs[i]) + ")",
                        exprHasEffects(is->exprs[i]), false});
                }
            }
            return ordered(parts, [](const std::vector<std::string>& names) {
                std::string out;
                for (const std::string& name : names) {
                    if (!out.empty()) out += " + ";
                    out += name;
                }
                return out.empty() ? std::string("mkod::str()") : ("(" + out + ")");
            });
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
                case Tok::Amp: {
                    // MKOD 1.0.5: a dynamic array parameter is passed as
                    // `const std::vector<T>&`, so `&xs` is a const pointer and
                    // an out-parameter of type `ptr` rejects it. Drop the const
                    // (the runtime only reads or fills the storage it is given).
                    TypePtr operandType = sema_.typeOf(u->operand.get());
                    if (u->operand && u->operand->kind == ExprKind::Ident && operandType &&
                        operandType->kind == TypeKind::Array && operandType->arraySize < 0) {
                        return "(const_cast<" + cppType(operandType) + "*>(&" +
                               expr(u->operand) + "))";
                    }
                    // MKOD 1.0.5 stage 6: a `let` scalar is emitted as
                    // `const T name`, so `&x` would be a `const T*` and a
                    // `ptr T` parameter (the out-parameter idiom) rejects it.
                    // The checker already stops MKOD code from assigning to the
                    // binding, so drop the const here as well.
                    if (u->operand && u->operand->kind == ExprKind::Ident && operandType &&
                        !isStructType(operandType) && !isArrayType(operandType) &&
                        operandType->kind != TypeKind::Pointer &&
                        operandType->kind != TypeKind::Reference &&
                        !isFunctionType(operandType)) {
                        return "(const_cast<" + cppType(operandType) + "*>(&" +
                               expr(u->operand) + "))";
                    }
                    return "(&" + expr(u->operand) + ")";
                }
                case Tok::KwDelete: return "(delete " + expr(u->operand) + ")";
                default: return "/* unsupported unary operator */";
            }
        }
        case ExprKind::Binary: {
            auto b = std::static_pointer_cast<BinaryExpr>(e);
            TypePtr leftType = sema_.typeOf(b->lhs.get());
            const bool integerOperands = isIntegerType(leftType);
            const std::string lhs = expr(b->lhs);
            const std::string rhs = expr(b->rhs);
            // MKOD 1.0.6: the operands of an operator are evaluated left to
            // right like the native backend. `&&` and `||` short-circuit, so
            // their right operand must stay where it is.
            const bool shortCircuit = b->op == Tok::KwAnd || b->op == Tok::KwOr ||
                                      b->op == Tok::AmpAmp || b->op == Tok::PipePipe;
            auto render = [&](const std::string& left, const std::string& right) {
                if (integerOperands && b->op == Tok::Slash) {
                    return "mkod::checkedDiv(" + left + ", " + right + siteArgs(e->loc) + ")";
                }
                if (integerOperands && b->op == Tok::Percent) {
                    return "mkod::checkedMod(" + left + ", " + right + siteArgs(e->loc) + ")";
                }
                return "(" + left + " " + opText(b->op) + " " + right + ")";
            };
            if (shortCircuit) return render(lhs, rhs);
            return ordered({{lhs, exprHasEffects(b->lhs), exprIsLiteral(b->lhs)},
                            {rhs, exprHasEffects(b->rhs), exprIsLiteral(b->rhs)}},
                           [&](const std::vector<std::string>& names) {
                               return render(names[0], names[1]);
                           });
        }
        case ExprKind::Call:
            return call(std::static_pointer_cast<CallExpr>(e));
        case ExprKind::Try: {
            // MKOD 1.0.5 stage 4: `expr?`. The guard is queued as a statement;
            // `line()` emits it before the statement that uses the value.
            auto t = std::static_pointer_cast<TryExpr>(e);
            const TypePtr inner = sema_.typeOf(t->expr.get());
            const std::string tmp = tempName("try");
            pending_.push_back("auto " + tmp + " = " + expr(t->expr) + ";");
            if (isOptionType(inner)) {
                pending_.push_back("if (!" + tmp + ".has) return " + cppType(currentRet_) +
                                   "::none();");
            } else {
                pending_.push_back("if (!" + tmp + ".ok) return " + cppType(currentRet_) +
                                   "::err_of(" + tmp + ".error);");
            }
            return tmp + ".value";
        }
        case ExprKind::Await: {
            // MKOD 1.0.5 stage 8: tasks are eager, so taking the value of a task
            // is the operand itself. The parentheses keep the operand a single
            // expression when it is used inside a larger one.
            auto a = std::static_pointer_cast<AwaitExpr>(e);
            return "(" + expr(a->expr) + ")";
        }
        case ExprKind::Index: {
            auto ix = std::static_pointer_cast<IndexExpr>(e);
            TypePtr baseType = sema_.typeOf(ix->base.get());
            const std::string base = expr(ix->base);
            const std::string index = expr(ix->index);
            const bool checked = isArrayType(baseType) || isStringType(baseType);
            // MKOD 1.0.6: the base and the index are evaluated left to right.
            return ordered({{base, exprHasEffects(ix->base), exprIsLiteral(ix->base)},
                            {index, exprHasEffects(ix->index), exprIsLiteral(ix->index)}},
                           [&](const std::vector<std::string>& names) {
                               if (checked) {
                                   return "(" + names[0] +
                                          ")[mkod::checkIndex(static_cast<long long>(" + names[1] +
                                          "), (" + names[0] + ").size(), \"array\"" +
                                          siteArgs(e->loc) + ")]";
                               }
                               return "(" + names[0] + ")[" + names[1] + "]";
                           });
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
            // MKOD 1.0.5: `n as Color` checks that n is one of the variant
            // values (mkod::castToEnum panics otherwise).
            if (to && to->kind == TypeKind::Enum && to->decl != nullptr &&
                isIntegerType(sema_.typeOf(c->expr.get()))) {
                const auto* info = static_cast<const EnumInfo*>(to->decl);
                std::string values;
                for (size_t i = 0; i < info->variants.size(); ++i) {
                    if (i > 0) values += ", ";
                    values += std::to_string(info->variants[i].value) + "LL";
                }
                return "mkod::castToEnum<" + cppType(to) + ">(static_cast<long long>(" + inner +
                       "), \"" + escapeString(info->name) + "\", {" + values + "}" +
                       siteArgs(c->loc) + ")";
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

// MKOD 1.0.5 stage 3(b): builds a payload enum value. The generated lambda
// fills the tag word and the payload fields of the tagged struct.
std::string Emitter::enumCtorExpr(const EnumInfo& info, int variantIndex,
                                  const std::vector<ExprPtr>& args) const {
    if (variantIndex < 0 || static_cast<size_t>(variantIndex) >= info.variants.size())
        return "/* invalid enum variant */";
    const VariantInfo& v = info.variants[static_cast<size_t>(variantIndex)];
    std::string out = "([&]() -> " + info.emitName + " { " + info.emitName + " __e{}; __e.tag = " +
                      std::to_string(v.value) + "; ";
    for (size_t i = 0; i < args.size() && i < v.payloadTypes.size(); ++i) {
        out += "__e." + payloadField(v, i) + " = " + wrapConv(args[i], expr(args[i])) + "; ";
    }
    out += "return __e; }())";
    return out;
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
    // MKOD 1.0.5 stage 3(b): `Shape.Point` - a variant without data inside an
    // enum that has payload variants.
    auto enumCtor = sema_.enumCtors.find(m.get());
    if (enumCtor != sema_.enumCtors.end()) {
        return enumCtorExpr(*enumCtor->second.info, enumCtor->second.variant,
                            std::vector<ExprPtr>());
    }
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
    // MKOD 1.0.6: `move(x)` - the object leaves the binding and the result is
    // the value itself (the source is reset to a default value).
    if (sema_.moveCalls.count(c.get()) != 0 && !c->args.empty()) {
        return "mkod::take(" + expr(c->args[0]) + ")";
    }
    // MKOD 1.0.5 stage 3(b): `Shape.Circle(2.0)` - a payload variant.
    auto enumCtor = sema_.enumCtors.find(c.get());
    if (enumCtor != sema_.enumCtors.end()) {
        return enumCtorExpr(*enumCtor->second.info, enumCtor->second.variant, c->args);
    }
    // MKOD 1.0.5 stage 4: `Some(x)` / `Ok(x)` / `Err(e)` constructors.
    auto ctor = sema_.builtinCtors.find(c.get());
    if (ctor != sema_.builtinCtors.end()) {
        const std::string type = cppType(sema_.typeOf(c.get()));
        const std::string& op = ctor->second;
        if (op == "optNone") return type + "::none()";
        const std::string arg = c->args.empty() ? std::string() : expr(c->args[0]);
        // MKOD 1.0.6 stage 3: `Box(v)` / `Rc(v)`.
        if (op == "boxNew" || op == "rcNew") return type + "(" + arg + ")";
        if (op == "optSome") return type + "::some(" + arg + ")";
        if (op == "resOk") return type + "::ok_of(" + arg + ")";
        return type + "::err_of(" + arg + ")";
    }
    // Built-in method of an array / string or `len(x)`.
    auto builtin = sema_.builtinCalls.find(c.get());
    if (builtin != sema_.builtinCalls.end()) {
        const std::string& op = builtin->second.op;
        // MKOD 1.0.5 stage 4: the Option / Result methods are members of the
        // mkod::Option / mkod::Result templates; MKOD 1.0.6 stage 3 adds the
        // Box / Rc / Weak methods of the mkod::Box / Rc / Weak templates.
        if (op.rfind("opt", 0) == 0 || op.rfind("res", 0) == 0 || op.rfind("box", 0) == 0 ||
            op.rfind("rc", 0) == 0 || op.rfind("weak", 0) == 0) {
            static const std::unordered_map<std::string, std::string> memberName = {
                {"optIsSome", "is_some"},   {"optIsNone", "is_none"},
                {"optUnwrap", "unwrap"},    {"optUnwrapOr", "unwrap_or"},
                {"resIsOk", "is_ok"},       {"resIsErr", "is_err"},
                {"resUnwrap", "unwrap"},    {"resUnwrapErr", "unwrap_err"},
                {"resUnwrapOr", "unwrap_or"},
                {"boxGet", "get"},          {"boxSet", "set"},
                {"rcGet", "get"},           {"rcSet", "set"},
                {"rcClone", "clone"},       {"rcDowngrade", "downgrade"},
                {"rcStrongCount", "strong_count"}, {"rcWeakCount", "weak_count"},
                {"weakUpgrade", "upgrade"}, {"weakStrongCount", "strong_count"},
                {"weakWeakCount", "weak_count"}};
            auto found = memberName.find(op);
            const std::string member = found == memberName.end() ? op : found->second;
            // MKOD 1.0.6: the receiver and the arguments are evaluated left to
            // right like the native backend.
            std::vector<OrderedOperand> operands;
            if (c->callee && c->callee->kind == ExprKind::Member) {
                const ExprPtr& base = std::static_pointer_cast<MemberExpr>(c->callee)->base;
                operands.push_back(
                    OrderedOperand{expr(base), exprHasEffects(base), exprIsLiteral(base)});
            }
            const size_t offset = operands.size();
            for (const ExprPtr& a : c->args) {
                operands.push_back(OrderedOperand{expr(a), exprHasEffects(a), exprIsLiteral(a)});
            }
            return ordered(operands, [&](const std::vector<std::string>& names) {
                std::string out = "(";
                if (offset != 0) out += names[0];
                out += ")." + member + "(";
                for (size_t i = offset; i < names.size(); ++i) {
                    if (i != offset) out += ", ";
                    out += wrapConv(c->args[i - offset], names[i]);
                }
                return out + ")";
            });
        }
        // MKOD 1.0.6: the receiver (when there is one) and the arguments are
        // evaluated left to right like the native backend.
        std::vector<OrderedOperand> operands;
        if (c->callee && c->callee->kind == ExprKind::Member) {
            const ExprPtr& base = std::static_pointer_cast<MemberExpr>(c->callee)->base;
            operands.push_back(
                OrderedOperand{expr(base), exprHasEffects(base), exprIsLiteral(base)});
        }
        const size_t offset = operands.size();
        for (const ExprPtr& a : c->args) {
            operands.push_back(OrderedOperand{expr(a), exprHasEffects(a), exprIsLiteral(a)});
        }
        return ordered(operands, [&](const std::vector<std::string>& names) {
            std::string out = "mkod::" + op + "(";
            for (size_t i = 0; i < names.size(); ++i) {
                if (i != 0) out += ", ";
                out += i < offset ? names[i] : wrapConv(c->args[i - offset], names[i]);
            }
            return out + ")";
        });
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
    // MKOD 1.0.6: the arguments of a call (and the receiver of a method call)
    // are evaluated left to right like the native backend; C++ leaves the order
    // of function arguments unspecified and MSVC evaluates them right to left.
    // `receiver` is the base of a method call (null when there is none); the
    // build callback receives the operand names and the index of the first
    // argument (0 without a receiver, 1 with one).
    auto orderedArgs =
        [&](const ExprPtr& receiver,
            const std::function<std::string(const std::vector<std::string>&, size_t)>& build) {
            std::vector<OrderedOperand> operands;
            if (receiver) {
                operands.push_back(OrderedOperand{expr(receiver), exprHasEffects(receiver),
                                                  exprIsLiteral(receiver)});
            }
            const size_t offset = operands.size();
            for (const ExprPtr& a : c->args) {
                operands.push_back(
                    OrderedOperand{expr(a), exprHasEffects(a), exprIsLiteral(a)});
            }
            return ordered(operands, [&](const std::vector<std::string>& names) {
                return build(names, offset);
            });
        };
    // Argument i with its implicit conversion applied to the named operand.
    auto renderArgs = [&](const std::vector<std::string>& names, size_t offset) {
        std::string out;
        for (size_t i = 0; i < c->args.size(); ++i) {
            if (i != 0) out += ", ";
            out += wrapConv(c->args[i], names[offset + i]);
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
                return orderedArgs(nullptr, [&](const std::vector<std::string>& names,
                                                size_t offset) {
                    return methodEmitName(*target.func) + "(" + renderArgs(names, offset) + ")";
                });
            }
            if (c->callee && c->callee->kind == ExprKind::Member) {
                auto callee = std::static_pointer_cast<MemberExpr>(c->callee);
                const char* access = receiverOnPointer(callee->base) ? "->" : ".";
                return orderedArgs(callee->base, [&](const std::vector<std::string>& names,
                                                     size_t offset) {
                    return "(" + names[0] + ")" + access + safeName(callee->name) + "(" +
                           renderArgs(names, offset) + ")";
                });
            }
            break;
        }
        case CallTarget::Kind::Function:
            if (target.func != nullptr) {
                return orderedArgs(nullptr, [&](const std::vector<std::string>& names,
                                                size_t offset) {
                    return target.func->emitName + "(" + renderArgs(names, offset) + ")";
                });
            }
            break;
        case CallTarget::Kind::Extern:
            if (target.func != nullptr) {
                // MKOD 1.0.5 stage 5: an extern "C" parameter of function type
                // takes a bare code address, so a MKOD function value (a closure)
                // is unwrapped here (mkod::rawFn panics for one with captures).
                std::vector<OrderedOperand> operands;
                for (const ExprPtr& a : c->args) {
                    operands.push_back(
                        OrderedOperand{expr(a), exprHasEffects(a), exprIsLiteral(a)});
                }
                return ordered(operands, [&](const std::vector<std::string>& names) {
                    std::string out = target.func->emitName + "(";
                    for (size_t i = 0; i < c->args.size(); ++i) {
                        if (i) out += ", ";
                        std::string arg = wrapConv(c->args[i], names[i]);
                        if (i < target.func->params.size() &&
                            isFunctionType(target.func->params[i].type)) {
                            // Spell the closure type out: a named function decays
                            // to a plain pointer, which template deduction cannot
                            // match against mkod::Fn on its own.
                            const std::string fnType = cppType(target.func->params[i].type);
                            arg = "mkod::rawFn(" + fnType + "(" + arg + ")" + siteArgs(c->loc) +
                                  ")";
                        }
                        out += arg;
                    }
                    return out + ")";
                });
            }
            break;
        case CallTarget::Kind::Indirect: {
            // MKOD 1.0.5 stage 5: the closure is checked before it is called, so
            // a null function value panics with a source location like the native
            // backend instead of jumping to address 0.
            const std::string site = siteArgs(c->loc);
            const std::string check =
                site.empty() ? "mkod::checkFn(__f)" : "mkod::checkFn(__f" + site + ")";
            // MKOD 1.0.6: the arguments are evaluated left to right as well.
            const std::string callText =
                orderedArgs(nullptr, [&](const std::vector<std::string>& names, size_t offset) {
                    return "__f(" + renderArgs(names, offset) + ")";
                });
            return "([&]() -> decltype(auto) { auto&& __f = " + expr(c->callee) + "; " +
                   check + "; return " + callText + "; }())";
        }
        case CallTarget::Kind::InterfaceMethod: {
            // MKOD 1.0.5 stage 2: call the generated dispatcher for the slot.
            if (target.iface == nullptr || target.slot < 0 ||
                static_cast<size_t>(target.slot) >= target.iface->methods.size())
                return "/* invalid interface call */";
            if (!c->callee || c->callee->kind != ExprKind::Member)
                return "/* invalid interface call */";
            const InterfaceMethodInfo& m =
                target.iface->methods[static_cast<size_t>(target.slot)];
            auto callee = std::static_pointer_cast<MemberExpr>(c->callee);
            return orderedArgs(callee->base, [&](const std::vector<std::string>& names,
                                                 size_t offset) {
                return target.iface->emitName + "__" + safeName(m.name) + "(" + names[0] +
                       (c->args.empty() ? std::string() : ", " + renderArgs(names, offset)) +
                       ")";
            });
        }
        default:
            break;
    }
    return "/* unresolved call */";
}

}  // namespace mkod
