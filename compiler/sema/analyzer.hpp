// analyzer.hpp - internal interface of the MKOD semantic analyzer (MarkK 1.0)
//
// Declared separately from sema.hpp so that the implementation can be split
// across several translation units (declarations, statements, expressions).
#pragma once

#include "sema.hpp"

#include <deque>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace mkod {

// A name bound by a `let` / `var` / parameter / loop variable, a function, a
// type or an imported module.
struct Symbol {
    enum class Kind { Variable, Function, StructType, EnumType, Module, InterfaceType } kind = Kind::Variable;
    TypePtr type;
    bool mutableBinding = false;
    bool isConstBinding = false;
    bool isLocal = false;       // declared by let/var/for-in/match binding (MK7002)
    mutable bool used = false;  // a lookup() reached this binding
    const FuncInfo* func = nullptr;
    const StructInfo* structInfo = nullptr;
    const EnumInfo* enumInfo = nullptr;
    const InterfaceInfo* interfaceInfo = nullptr;   // MKOD 1.0.5 stage 2
    const ModuleInfo* module = nullptr;
    const GlobalInfo* global = nullptr;
    SourceLoc loc;
};

// MKOD 1.0.3: "did you mean ..." - returns the closest candidate within a
// small edit distance (empty when nothing is close enough).
int editDistance(const std::string& a, const std::string& b);
std::string suggestName(const std::string& name, const std::vector<std::string>& candidates);
std::string suggestionHint(const std::string& name, const std::vector<std::string>& candidates);

// ---------------------------------------------------------------------------
// The analyzer.  One instance per program; not reusable.
// ---------------------------------------------------------------------------
class Analyzer {
public:
    Analyzer(const Program& program, Diagnostics& diags, const SemaOptions& opts)
        : program_(program), diags_(diags), opts_(opts) {}

    SemaResult run();

private:
    // ---- diagnostics -------------------------------------------------------
    void error(const SourceLoc& loc, const std::string& code, const std::string& msg,
               const std::string& hint = {}) {
        diags_.error(loc, code, msg, hint);
    }
    void warn(const SourceLoc& loc, const std::string& code, const std::string& msg,
              const std::string& hint = {}) {
        diags_.warn(loc, code, msg, hint);
    }

    // ---- scopes ------------------------------------------------------------
    void pushScope() { scopes_.emplace_back(); }
    void popScope();
    void declareLocal(const std::string& name, const Symbol& sym);
    bool lookupLocal(const std::string& name, Symbol& out) const;
    bool lookupInModule(const ModuleInfo* m, const std::string& name, Symbol& out,
                        bool pubOnly) const;
    bool lookup(const std::string& name, Symbol& out) const;

    // ---- MKOD 1.0.3: candidate names for "did you mean ..." hints ----------
    std::vector<std::string> localCandidates() const;
    std::vector<std::string> visibleCandidates() const;
    std::vector<std::string> typeCandidates() const;
    std::vector<std::string> moduleCandidates(const ModuleInfo* m) const;
    std::vector<std::string> memberCandidates(const StructInfo* info) const;

    // ---- phases ------------------------------------------------------------
    void buildModuleInfos();
    void resolveImports();
    void declareNames();
    StructInfo* declareStruct(ModuleInfo& m, const StructDeclPtr& sd);
    EnumInfo* declareEnum(ModuleInfo& m, const EnumDeclPtr& ed);
    FuncInfo* declareFunction(ModuleInfo& m, const FuncDeclPtr& fd, const StructInfo* owner);
    GlobalInfo* declareGlobal(ModuleInfo& m, const std::shared_ptr<GlobalDecl>& gd);
    void resolveDeclarations();
    void checkOverloadSignatures();
    // MKOD 1.0.5 stage 2: interfaces.
    InterfaceInfo* declareInterface(ModuleInfo& m, const InterfaceDeclPtr& id);
    void resolveInterface(InterfaceInfo& info);
    void checkImpls();
    const ImplInfo* findImpl(const InterfaceInfo* iface, const StructInfo* type) const;
    TypePtr checkInterfaceMethodCall(const std::shared_ptr<CallExpr>& c,
                                     const std::shared_ptr<MemberExpr>& callee, const TypePtr& base);
    TypePtr checkOverloadCall(const std::shared_ptr<CallExpr>& c,
                              const std::vector<const FuncInfo*>& group,
                              const StructInfo* owner, bool receiverIsPointer);
    const std::vector<const FuncInfo*>* overloadGroupOf(const FuncInfo* fn) const;
    void resolveStruct(StructInfo& s);
    void resolveEnum(EnumInfo& e);
    void resolveFuncSignature(FuncInfo& f);
    void checkGlobals();
    void checkFunctions();
    void checkFunctionBody(FuncInfo& f);
    // MKOD 1.0.5 stage 6: the `--strict` ownership / borrow pass
    // (sema_ownership.cpp) runs over a body that has already been checked.
    void checkStrictBody(const FuncInfo& f);
    // MKOD 1.0.6 stage 2: the whole-program half of the pass - a global of an
    // owning type is never released.
    void checkStrictGlobals();
    void checkEntryPoint();
    void reportUnusedImports();

    // ---- types -------------------------------------------------------------
    TypePtr resolveType(const TypeExprPtr& te, const ModuleInfo* m);
    TypePtr resolveNamedType(const std::vector<std::string>& path, const SourceLoc& loc,
                             const ModuleInfo* m);
    bool constInt(const ExprPtr& e, long long& out);

    // ---- MKOD 1.0.5 stage 5: lambdas ---------------------------------------
    // One entry per lambda whose body is being checked: the first scope index
    // that belongs to the lambda, plus its FuncInfo. A variable found below
    // that index lives in an enclosing function and must be captured.
    struct LambdaFrame {
        int floor = 0;
        FuncInfo* func = nullptr;
    };
    std::vector<LambdaFrame> lambdaStack_;
    int lambdaCounter_ = 0;
    // Index of the scope a `lookup()` resolved a name in (-1 when the name was
    // not a local at all); filled by lookupLocal().
    mutable int lastScopeIndex_ = -1;
    TypePtr checkLambda(const std::shared_ptr<LambdaExpr>& lam);
    // Records that `expr` (an identifier or `self`) inside the innermost lambda
    // reads the variable `name` declared at `scopeIndex`.
    void captureForLambda(const std::string& name, const TypePtr& type, const Expr* expr,
                          int scopeIndex);

    // ---- MKOD 1.0.5 stage 1: generics (sema_generics.cpp) ------------------
    // Type parameters of the declaration whose body is being resolved/checked.
    std::unordered_map<std::string, TypePtr> typeParamScope_;
    int nextImplTag_ = 1;   // MKOD 1.0.5 stage 2: runtime tag of an implementing struct
    // Instantiation key -> instance (the monomorphized function).
    std::unordered_map<std::string, FuncInfo*> genericInstances_;
    // Instances whose bodies still have to be checked.
    std::deque<FuncInfo*> pendingInstances_;
    bool unifyType(const TypePtr& pattern, const TypePtr& actual,
                   std::unordered_map<std::string, TypePtr>& subst) const;
    FuncInfo* instantiateGeneric(const FuncInfo* tmpl,
                                 const std::unordered_map<std::string, TypePtr>& subst,
                                 const SourceLoc& loc);
    TypePtr checkGenericCall(const std::shared_ptr<CallExpr>& c, const FuncInfo* fn,
                             const StructInfo* owner, bool receiverIsPointer);
    std::string mangleType(const TypePtr& t) const;

    // ---- statements --------------------------------------------------------
    void checkBlock(const BlockPtr& b);
    void checkStmt(const StmtPtr& s);
    void checkLet(const std::shared_ptr<LetStmt>& l);
    void checkAssign(const std::shared_ptr<AssignStmt>& a);
    void checkForIn(const std::shared_ptr<ForInStmt>& f);
    void checkMatch(const std::shared_ptr<MatchStmt>& m);
    // MKOD 1.0.5 stage 3: match as an expression + shared case-pattern check.
    TypePtr checkMatchExpr(const std::shared_ptr<MatchExpr>& m);
    bool checkCasePattern(const CasePattern& p, const TypePtr& valueType, const SourceLoc& loc,
                          std::set<std::string>& covered, bool& wildcard);
    // MKOD 1.0.5 stage 3(b): payload enums.
    const EnumInfo* enumInfoOf(const TypePtr& t) const;
    bool isPayloadEnum(const TypePtr& t) const;
    // The enum a case pattern refers to (explicit `Enum.Variant` or the
    // subject's own enum) plus the variant it names; null when it is invalid.
    const EnumInfo* patternEnum(const CasePattern& p, const TypePtr& valueType,
                                const SourceLoc& loc);
    // Binds the payload names of a case pattern in the current scope.
    void bindCasePayload(const CasePattern& p, const TypePtr& valueType, const SourceLoc& loc);
    void checkMatchExhaustive(const TypePtr& valueType, const std::set<std::string>& covered,
                              bool wildcard, bool hasDefault, const SourceLoc& loc,
                              const MatchStmt* stmtKey);
    bool blockAlwaysReturns(const BlockPtr& b) const;
    bool stmtAlwaysReturns(const StmtPtr& s) const;
    void bindSymbol(const std::string& name, const TypePtr& type, bool mut, bool isConst,
                    const SourceLoc& loc, bool isLocal = true);

    // ---- expressions -------------------------------------------------------
    TypePtr checkExpr(const ExprPtr& e);
    TypePtr checkCall(const std::shared_ptr<CallExpr>& c);
    TypePtr checkBuiltinCall(const std::shared_ptr<CallExpr>& c, const std::string& name);
    // MKOD 1.0.6: `include_text("path")` - the file is read at compile time.
    TypePtr checkIncludeText(const std::shared_ptr<CallExpr>& c);
    // MKOD 1.0.6: `move(x)` - the object leaves the binding.
    TypePtr checkMove(const std::shared_ptr<CallExpr>& c);
    TypePtr checkBinary(const std::shared_ptr<BinaryExpr>& b);
    TypePtr checkUnary(const std::shared_ptr<UnaryExpr>& u);
    TypePtr checkIndex(const std::shared_ptr<IndexExpr>& ix);
    TypePtr checkMember(const std::shared_ptr<MemberExpr>& m);
    TypePtr checkCast(const std::shared_ptr<CastExpr>& c);
    TypePtr checkStructInit(const std::shared_ptr<StructInitExpr>& si);
    TypePtr checkInterp(const std::shared_ptr<InterpStringExpr>& is);
    TypePtr checkUserCall(const std::shared_ptr<CallExpr>& c, const FuncInfo* fn,
                          const StructInfo* owner, bool receiverIsPointer);
    TypePtr checkMethodCall(const std::shared_ptr<CallExpr>& c,
                            const std::shared_ptr<MemberExpr>& callee);
    TypePtr checkBuiltinMethod(const std::shared_ptr<CallExpr>& c,
                               const std::shared_ptr<MemberExpr>& callee, const TypePtr& baseType);
    TypePtr checkIndirectCall(const std::shared_ptr<CallExpr>& c, const TypePtr& fnType);
    // MKOD 1.0.5 stage 4: `Some(x)` / `None` / `Ok(x)` / `Err(e)` constructors
    // and the `expr?` propagation operator.
    TypePtr checkBuiltinCtor(const std::shared_ptr<CallExpr>& c, const std::string& name);
    TypePtr checkTry(const std::shared_ptr<TryExpr>& t);
    // MKOD 1.0.5 stage 8: `await expr` inside an `async fn`.
    TypePtr checkAwait(const std::shared_ptr<AwaitExpr>& a);
    TypePtr checkFunctionValue(const ExprPtr& e, const Symbol& sym);
    bool requireMutableArray(const ExprPtr& receiver, const std::string& method);
    TypePtr structTypeOf(const TypePtr& t) const;
    const StructInfo* structInfoOf(const TypePtr& t) const;

    // ---- conversions -------------------------------------------------------
    bool conversion(const TypePtr& from, const TypePtr& to, ConvKind& conv) const;
    bool requireConvertible(const ExprPtr& value, const TypePtr& to, const std::string& what,
                            const std::string& code = "MK3006");
    TypePtr usualArithmetic(const TypePtr& a, const TypePtr& b) const;
    bool isLValue(const ExprPtr& e) const;
    bool isFormattable(const TypePtr& t) const;

    void record(const ExprPtr& e, const TypePtr& t) { result_.exprTypes[e.get()] = t; }
    void mark(const ExprPtr& e, ConvKind kind) {
        if (kind != ConvKind::None) result_.conversions[e.get()] = kind;
    }

    // ---- state -------------------------------------------------------------
    const Program& program_;
    Diagnostics& diags_;
    SemaOptions opts_;
    SemaResult result_;

    std::deque<StructInfo> structPool_;
    std::deque<EnumInfo> enumPool_;
    std::deque<InterfaceInfo> interfacePool_;   // MKOD 1.0.5 stage 2
    std::deque<ImplInfo> implPool_;
    std::deque<FuncInfo> funcPool_;
    std::deque<GlobalInfo> globalPool_;
    std::deque<ModuleInfo> modulePool_;
    std::unordered_map<const Module*, ModuleInfo*> infoByModule_;
    std::unordered_map<const StructDecl*, StructInfo*> structByDecl_;
    std::unordered_map<const EnumDecl*, EnumInfo*> enumByDecl_;
    std::unordered_map<const FuncDecl*, FuncInfo*> funcByDecl_;
    std::unordered_map<const GlobalDecl*, GlobalInfo*> globalByDecl_;
    std::vector<const ModuleInfo*> moduleOrder_;
    const ModuleInfo* rootInfo_ = nullptr;

    std::vector<std::unordered_map<std::string, Symbol>> scopes_;
    const ModuleInfo* currentModule_ = nullptr;
    const StructInfo* currentStruct_ = nullptr;
    const FuncInfo* currentFunc_ = nullptr;
    int loopDepth_ = 0;
    // MKOD 1.0.5 stage 4: `expr?` returns from the enclosing function, so it is
    // rejected where a loop re-evaluates the expression or the C++ backend
    // would have to return from an inner lambda (a match expression arm).
    int tryBlockedDepth_ = 0;
};

} // namespace mkod
