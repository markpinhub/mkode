// sema_ownership.cpp - MKOD 1.0.5 stage 6: strict ownership and borrow checks.
//
// MKOD keeps value semantics, so nothing in this file changes what a program
// means; it only rejects three patterns that are mistakes in every language
// that lets a program name memory. The checks run when `--strict`
// (`SemaOptions::strict`) is given:
//
//   MK3060  the address of a local escapes the function: `return &x`, storing
//           `&x` in a global, in a `new` object or in a closure
//   MK3061  a value is used after `delete` (including a second `delete`)
//   MK3062  one call borrows the same variable twice (`f(x, x)` where both
//           parameters are `ref T`)
//
// MKOD 1.0.6 stage 2 adds the three shapes that keep a heap object alive for
// the rest of the run (the ownership model is described in §5.6 of
// PROMPT_FOR_AI_MODELS.MD):
//
//   MK3063  a binding that owns an object hands out its address (`&s`) or a raw
//           byte pointer (`s as ptr u8`, `xs as ptr T`), so the backend never
//           releases it
//   MK3064  the result of an indirect (closure) call is an owning value: the
//           calling statement cannot own it
//   MK3065  a global of an owning type (or a store into one) keeps its object
//           until the process ends
//
// The pass works on the checked AST: a forward walk per function body that
// keeps track of which variables hold the address of a local and which were
// already deleted. Branches are merged conservatively (a name counts as deleted
// only when every path deleted it).

#include "analyzer.hpp"

#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mkod {
namespace {

// State of the checks inside one function body.
struct StrictState {
    // Pointer variable -> the local whose address it holds (`let p = &x`).
    std::unordered_map<std::string, std::string> localAddr;
    // Variables whose `delete` already ran; assigning to one clears the entry.
    std::unordered_set<std::string> freed;
    // Names declared in this function (parameters, `let` / `var`, loop and match
    // bindings, captured variables of a lambda).
    std::unordered_set<std::string> locals;
    // MKOD 1.0.6 stage 2: bindings that hold a heap object of their own (the
    // native backend releases those when the block ends, §5.6).
    std::unordered_set<std::string> owning;
    // MKOD 1.0.6: bindings whose object was handed over with `move(x)`; using
    // one of them again is MK3066.
    std::unordered_set<std::string> moved;
};

// MKOD 1.0.6 stage 2: a value of an owning type lives in its own heap object and
// is released by the native backend (see PROMPT_FOR_AI_MODELS.MD §5.6). The list
// mirrors the backend's `typeIsOwning`.
bool owningValueType(const TypePtr& t) {
    if (!t) return false;
    switch (t->kind) {
        case TypeKind::String:
        case TypeKind::Array:
        case TypeKind::Struct:
        case TypeKind::Function:
        case TypeKind::Option:
        case TypeKind::Result:
        case TypeKind::Interface:
        case TypeKind::Range:
        case TypeKind::Box:
        case TypeKind::Rc:
        case TypeKind::Weak:
            return true;
        case TypeKind::Enum: {
            const auto* info = t->decl != nullptr ? static_cast<const EnumInfo*>(t->decl) : nullptr;
            return info != nullptr && info->hasPayload;
        }
        default:
            return false;
    }
}

// MKOD 1.0.6: a string literal and `include_text(...)` are pinned objects: no
// heap object is created for them, so they never need a release.
bool pinnedLiteral(const SemaResult& sema, const ExprPtr& e) {
    if (!e) return false;
    if (e->kind == ExprKind::String) return true;
    return sema.includedTexts.count(e.get()) != 0;
}

// The base variable of `x`, `x.f`, `xs[i]` or `&x`, or "" when there is none.
std::string baseName(const ExprPtr& e) {
    ExprPtr cur = e;
    while (cur) {
        switch (cur->kind) {
            case ExprKind::Member:
                cur = std::static_pointer_cast<MemberExpr>(cur)->base;
                break;
            case ExprKind::Index:
                cur = std::static_pointer_cast<IndexExpr>(cur)->base;
                break;
            case ExprKind::Unary: {
                auto u = std::static_pointer_cast<UnaryExpr>(cur);
                if (u->op != Tok::Amp) return std::string();
                cur = u->operand;
                break;
            }
            case ExprKind::Ident:
                return std::static_pointer_cast<IdentExpr>(cur)->name;
            default:
                return std::string();
        }
    }
    return std::string();
}

// The local whose address `e` denotes, or "" when `e` is not the address of one.
std::string localAddressOf(const ExprPtr& e, const StrictState& st) {
    if (!e) return std::string();
    if (e->kind == ExprKind::Unary) {
        auto u = std::static_pointer_cast<UnaryExpr>(e);
        if (u->op != Tok::Amp) return std::string();
        const std::string name = baseName(u->operand);
        return (!name.empty() && st.locals.count(name) != 0) ? name : std::string();
    }
    if (e->kind == ExprKind::Ident) {
        const std::string& name = std::static_pointer_cast<IdentExpr>(e)->name;
        auto found = st.localAddr.find(name);
        return found == st.localAddr.end() ? std::string() : found->second;
    }
    return std::string();
}

StrictState mergeStates(const std::vector<StrictState>& outs) {
    if (outs.empty()) return StrictState{};
    StrictState out = outs.front();
    for (size_t i = 1; i < outs.size(); ++i) {
        std::unordered_set<std::string> keepFreed;
        for (const std::string& name : out.freed) {
            if (outs[i].freed.count(name) != 0) keepFreed.insert(name);
        }
        out.freed = keepFreed;
        for (auto it = out.localAddr.begin(); it != out.localAddr.end();) {
            auto other = outs[i].localAddr.find(it->first);
            if (other == outs[i].localAddr.end() || other->second != it->second) {
                it = out.localAddr.erase(it);
            } else {
                ++it;
            }
        }
    }
    return out;
}

class StrictChecker {
public:
    StrictChecker(const SemaResult& sema, Diagnostics& diags, const FuncInfo& fn)
        : sema_(sema), diags_(diags), fn_(fn) {
        // MKOD 1.0.6 stage 2: the diagnostics about objects that stay alive are
        // for the program the user wrote. The standard library is shipped code
        // that talks to the Windows API through raw pointers on purpose, so its
        // own functions are not reported.
        reportLeaks_ = fn.module == nullptr || fn.module->name.rfind("std.", 0) != 0;
    }

    void run(const BlockPtr& body) {
        for (const ParamInfo& p : fn_.params) {
            if (!p.name.empty()) st_.locals.insert(p.name);
        }
        // A lambda body reads the variables its closure captured: they live in
        // the environment block, not in this frame, but they are not globals.
        // An address among the captures was already reported at the closure that
        // took it, so the body marks it as "seen" (an empty target) instead of
        // reporting the same escape again on every use.
        auto caps = sema_.lambdaCaptures.find(&fn_);
        if (caps != sema_.lambdaCaptures.end()) {
            for (const CaptureInfo& cap : caps->second) {
                st_.locals.insert(cap.name);
                st_.localAddr[cap.name] = std::string();
            }
        }
        block(body);
    }

private:
    const SemaResult& sema_;
    Diagnostics& diags_;
    const FuncInfo& fn_;
    StrictState st_;
    // False inside a `std.` module: its functions are not reported (see the
    // constructor).
    bool reportLeaks_ = true;
    // MKOD 1.0.7: the expression being visited is a `&x` argument of an
    // `extern "C"` call, so the address is a borrow for the duration of the call.
    bool borrowAddressArg_ = false;

    void error(const SourceLoc& loc, const std::string& code, const std::string& msg,
               const std::string& hint = std::string()) {
        diags_.error(loc, code, msg, hint);
    }

    // ---- escapes (MK3060) --------------------------------------------------
    // True when an assignment target does not live in this frame: a global, or a
    // field / element of a heap object reached through a pointer.
    bool targetIsOuter(const ExprPtr& target) const {
        if (!target) return false;
        switch (target->kind) {
            case ExprKind::Ident:
                return st_.locals.count(std::static_pointer_cast<IdentExpr>(target)->name) == 0;
            case ExprKind::Member: {
                auto m = std::static_pointer_cast<MemberExpr>(target);
                if (isPointerType(sema_.typeOf(m->base.get()))) return true;
                return targetIsOuter(m->base);
            }
            case ExprKind::Index: {
                auto ix = std::static_pointer_cast<IndexExpr>(target);
                if (isPointerType(sema_.typeOf(ix->base.get()))) return true;
                return targetIsOuter(ix->base);
            }
            default:
                return false;
        }
    }

    void reportEscape(const SourceLoc& loc, const std::string& local, const std::string& where) {
        error(loc, "MK3060",
              "The address of '" + local + "' does not outlive this function (" + where +
                  "). Copy the value or allocate it with 'new'.",
              "In strict mode a pointer to a local may only be used while its frame is alive.");
    }

    // ---- objects that stay alive (MKOD 1.0.6 stage 2) ----------------------
    // A binding that hands out its address or a raw byte pointer is never
    // released: the pointer may outlive the block, so the object leaks.
    void reportNotReleased(const SourceLoc& loc, const std::string& name, const std::string& why) {
        if (!reportLeaks_) return;
        error(loc, "MK3063",
              "'" + name + "' is never released: " + why +
                  ". The native backend keeps the object alive instead of risking a dangling pointer.",
              "Copy the bytes into a buffer you free yourself, or read the value through "
              "'str', 'xs[i]' and '.field' instead of a raw pointer.");
    }

    // ---- statements --------------------------------------------------------
    void block(const BlockPtr& b) {
        if (!b) return;
        for (const StmtPtr& s : b->stmts) stmt(s);
    }

    void stmt(const StmtPtr& s);

    void expr(const ExprPtr& e);

    void bindPattern(const CasePattern& pattern);

    void lambda(const std::shared_ptr<LambdaExpr>& lam);

    void call(const std::shared_ptr<CallExpr>& c);
};

void StrictChecker::stmt(const StmtPtr& s) {
    if (!s) return;
    switch (s->kind) {
        case StmtKind::Let: {
            auto l = std::static_pointer_cast<LetStmt>(s);
            expr(l->init);
            st_.locals.insert(l->name);
            st_.freed.erase(l->name);
            const std::string addr = localAddressOf(l->init, st_);
            if (addr.empty()) st_.localAddr.erase(l->name);
            else st_.localAddr[l->name] = addr;
            // MKOD 1.0.6 stage 2: the binding owns a heap object unless it is an
            // immutable binding of a string literal (that one keeps the pinned
            // literal and has nothing to release, §5.6).
            TypePtr letType;
            auto typeIt = sema_.letTypes.find(l.get());
            if (typeIt != sema_.letTypes.end()) letType = typeIt->second;
            if (!letType && l->init) letType = sema_.typeOf(l->init.get());
            const bool pinned = !l->isVar && pinnedLiteral(sema_, l->init);
            if (owningValueType(letType) && !pinned) st_.owning.insert(l->name);
            else st_.owning.erase(l->name);
            st_.moved.erase(l->name);
            break;
        }
        case StmtKind::ExprStmt:
            expr(std::static_pointer_cast<ExprStmt>(s)->expr);
            break;
        case StmtKind::Assign: {
            auto a = std::static_pointer_cast<AssignStmt>(s);
            if (a->target && a->target->kind == ExprKind::Ident) {
                const std::string name = std::static_pointer_cast<IdentExpr>(a->target)->name;
                // A compound assignment reads the old value first.
                if (a->op != Tok::Assign && st_.freed.count(name) != 0) {
                    error(a->target->loc, "MK3061", "Use of '" + name + "' after 'delete'.");
                }
                expr(a->value);
                const std::string addr = localAddressOf(a->value, st_);
                if (!addr.empty() && targetIsOuter(a->target))
                    reportEscape(a->loc, addr, "it is stored in '" + name + "'");
                st_.freed.erase(name);
                st_.moved.erase(name);
                if (addr.empty()) st_.localAddr.erase(name);
                else st_.localAddr[name] = addr;
                // MKOD 1.0.6 stage 2: the new value decides whether the binding
                // holds an object of its own.
                const TypePtr valueType = a->value ? sema_.typeOf(a->value.get()) : nullptr;
                const bool literal = pinnedLiteral(sema_, a->value);
                if (owningValueType(valueType) && !literal) st_.owning.insert(name);
                else if (!owningValueType(valueType)) st_.owning.erase(name);
                // MKOD 1.0.6 stage 2: a global is never released, so the object a
                // store puts into it lives until the program ends.
                if (targetIsOuter(a->target) && owningValueType(valueType) && !literal)
                    error(a->loc, "MK3065",
                          "The global '" + name + "' keeps its object until the program ends: a "
                          "global is never released.",
                          "Build the value in the function that uses it, or allocate it with 'new' "
                          "and release it with 'delete'.");
            } else {
                expr(a->target);
                expr(a->value);
                const std::string addr = localAddressOf(a->value, st_);
                if (!addr.empty() && targetIsOuter(a->target))
                    reportEscape(a->loc, addr, "it is stored outside this frame");
            }
            break;
        }
        case StmtKind::Return: {
            auto r = std::static_pointer_cast<ReturnStmt>(s);
            expr(r->value);
            const std::string addr = localAddressOf(r->value, st_);
            if (!addr.empty()) reportEscape(r->loc, addr, "it is returned");
            break;
        }
        case StmtKind::If: {
            auto i = std::static_pointer_cast<IfStmt>(s);
            expr(i->cond);
            const StrictState before = st_;
            std::vector<StrictState> outs;
            st_ = before;
            block(i->thenBlock);
            outs.push_back(st_);
            for (const auto& arm : i->elifs) {
                st_ = before;
                expr(arm.first);
                block(arm.second);
                outs.push_back(st_);
            }
            if (i->elseBlock) {
                st_ = before;
                block(i->elseBlock);
                outs.push_back(st_);
            } else {
                outs.push_back(before);
            }
            st_ = mergeStates(outs);
            break;
        }
        case StmtKind::While: {
            auto w = std::static_pointer_cast<WhileStmt>(s);
            expr(w->cond);
            const StrictState before = st_;
            block(w->body);
            // The body may run zero times: only what held before is certain.
            st_ = before;
            break;
        }
        case StmtKind::For: {
            auto f = std::static_pointer_cast<ForStmt>(s);
            stmt(f->init);
            expr(f->cond);
            const StrictState before = st_;
            block(f->body);
            stmt(f->step);
            st_ = before;
            break;
        }
        case StmtKind::ForIn: {
            auto f = std::static_pointer_cast<ForInStmt>(s);
            expr(f->iterable);
            const StrictState before = st_;
            st_.locals.insert(f->varName);
            st_.freed.erase(f->varName);
            st_.localAddr.erase(f->varName);
            // MKOD 1.0.6 stage 2: the loop variable holds the element of the
            // iteration (an owned copy when the element type owns an object).
            auto elemIt = sema_.forInTypes.find(f.get());
            if (elemIt != sema_.forInTypes.end() && owningValueType(elemIt->second))
                st_.owning.insert(f->varName);
            else
                st_.owning.erase(f->varName);
            block(f->body);
            st_ = before;
            break;
        }
        case StmtKind::Match: {
            auto m = std::static_pointer_cast<MatchStmt>(s);
            expr(m->value);
            const StrictState before = st_;
            std::vector<StrictState> outs;
            for (const CaseClause& clause : m->cases) {
                st_ = before;
                bindPattern(clause.pattern);
                block(clause.body);
                outs.push_back(st_);
            }
            if (m->defaultBlock) {
                st_ = before;
                block(m->defaultBlock);
                outs.push_back(st_);
            } else {
                outs.push_back(before);
            }
            st_ = mergeStates(outs);
            break;
        }
        case StmtKind::Defer: {
            // The deferred statement runs when the frame ends, so an escape in it
            // is real (MK3060) but a `delete` it makes must not hide the uses of
            // the same name in the rest of the body (`defer delete n` followed by
            // `return n.v` is the idiomatic shape).
            const StrictState before = st_;
            stmt(std::static_pointer_cast<DeferStmt>(s)->stmt);
            st_ = before;
            break;
        }
        default:
            break;
    }
}

// A `case` pattern binds its payload names as new locals.
void StrictChecker::bindPattern(const CasePattern& pattern) {
    if (!pattern.bindingName.empty()) {
        st_.locals.insert(pattern.bindingName);
        st_.freed.erase(pattern.bindingName);
        st_.localAddr.erase(pattern.bindingName);
    }
    for (const std::string& name : pattern.bindings) {
        if (name.empty()) continue;
        st_.locals.insert(name);
        st_.freed.erase(name);
        st_.localAddr.erase(name);
    }
}

void StrictChecker::expr(const ExprPtr& e) {
    if (!e) return;
    switch (e->kind) {
        case ExprKind::Ident: {
            const std::string& name = std::static_pointer_cast<IdentExpr>(e)->name;
            if (st_.freed.count(name) != 0) {
                error(e->loc, "MK3061", "Use of '" + name + "' after 'delete'.");
            }
            // MKOD 1.0.6: the object of the binding left with `move(x)`.
            if (st_.moved.count(name) != 0) {
                error(e->loc, "MK3066",
                      "Use of '" + name + "' after 'move': the binding is empty.",
                      "Assign a new value to the binding before using it again.");
            }
            break;
        }
        case ExprKind::Unary: {
            auto u = std::static_pointer_cast<UnaryExpr>(e);
            if (u->op == Tok::KwDelete && u->operand && u->operand->kind == ExprKind::Ident) {
                const std::string name = std::static_pointer_cast<IdentExpr>(u->operand)->name;
                if (st_.freed.count(name) != 0) {
                    error(e->loc, "MK3061", "'" + name + "' was already deleted.");
                }
                st_.freed.insert(name);
                st_.localAddr.erase(name);
                break;
            }
            // MKOD 1.0.6 stage 2: `&s` of a binding that owns an object keeps
            // that object alive for the whole run. MKOD 1.0.7: unless the address
            // is a direct argument of an `extern "C"` call - the runtime fills
            // that `out` parameter during the call and the binding is released
            // when its block ends (`borrowAddressArg_`).
            if (u->op == Tok::Amp) {
                const std::string name = baseName(u->operand);
                const bool borrowed = borrowAddressArg_;
                borrowAddressArg_ = false;
                if (!borrowed && !name.empty() && st_.owning.count(name) != 0)
                    reportNotReleased(e->loc, name, "its address is taken with '&'");
            }
            expr(u->operand);
            break;
        }
        case ExprKind::Binary: {
            auto b = std::static_pointer_cast<BinaryExpr>(e);
            expr(b->lhs);
            expr(b->rhs);
            break;
        }
        case ExprKind::Call:
            call(std::static_pointer_cast<CallExpr>(e));
            break;
        case ExprKind::Index: {
            auto ix = std::static_pointer_cast<IndexExpr>(e);
            expr(ix->base);
            expr(ix->index);
            break;
        }
        case ExprKind::Member:
            expr(std::static_pointer_cast<MemberExpr>(e)->base);
            break;
        case ExprKind::Cast: {
            auto cast = std::static_pointer_cast<CastExpr>(e);
            // MKOD 1.0.6 stage 2: `s as ptr u8`, `s as cstr` and `xs as ptr T`
            // hand a raw pointer into the object to the rest of the program, so
            // the binding is never released.
            const ConvKind conv = sema_.convOf(e.get());
            if (conv == ConvKind::CStr || conv == ConvKind::VoidPtr || conv == ConvKind::Data ||
                conv == ConvKind::BytePtr) {
                const std::string name = baseName(cast->expr);
                if (!name.empty() && st_.owning.count(name) != 0)
                    reportNotReleased(e->loc, name, "a raw pointer to its bytes is taken");
            }
            expr(cast->expr);
            break;
        }
        case ExprKind::StructInit: {
            auto si = std::static_pointer_cast<StructInitExpr>(e);
            for (const FieldInit& f : si->fields) expr(f.value);
            break;
        }
        case ExprKind::MatchExpr: {
            auto m = std::static_pointer_cast<MatchExpr>(e);
            expr(m->value);
            for (const auto& arm : m->cases) {
                const StrictState before = st_;
                bindPattern(arm.first);
                expr(arm.second);
                st_ = before;
            }
            expr(m->defaultExpr);
            break;
        }
        case ExprKind::Try:
            expr(std::static_pointer_cast<TryExpr>(e)->expr);
            break;
        case ExprKind::Await:   // MKOD 1.0.5 stage 8: the operand is an expression too
            expr(std::static_pointer_cast<AwaitExpr>(e)->expr);
            break;
        case ExprKind::InterpString: {
            auto is = std::static_pointer_cast<InterpStringExpr>(e);
            for (const ExprPtr& part : is->exprs) expr(part);
            break;
        }
        case ExprKind::Lambda:
            lambda(std::static_pointer_cast<LambdaExpr>(e));
            break;
        default:
            break;
    }
}

// A closure keeps its environment on the heap, so an address of a local stored
// in it outlives the frame that created it.
void StrictChecker::lambda(const std::shared_ptr<LambdaExpr>& lam) {
    const StrictState saved = st_;
    auto found = sema_.lambdaFuncs.find(lam.get());
    if (found != sema_.lambdaFuncs.end() && found->second != nullptr) {
        auto caps = sema_.lambdaCaptures.find(found->second);
        if (caps != sema_.lambdaCaptures.end()) {
            for (const CaptureInfo& cap : caps->second) {
                auto addr = st_.localAddr.find(cap.name);
                if (addr == st_.localAddr.end()) continue;
                if (!addr->second.empty())
                    reportEscape(lam->loc, addr->second, "it is captured by a closure");
                // The escape is reported once, at the closure that took it; the
                // body keeps the name but no longer points at the local.
                st_.localAddr[cap.name] = std::string();
            }
        }
    }
    block(lam->body);
    // Nothing the body declared or deleted is certain for the rest of this frame.
    st_ = saved;
}

void StrictChecker::call(const std::shared_ptr<CallExpr>& c) {
    // MKOD 1.0.6: `move(x)` empties the binding; the object lives on in the
    // result. Using the binding afterwards is MK3066.
    if (sema_.moveCalls.count(c.get()) != 0) {
        const ExprPtr& arg = c->args.empty() ? ExprPtr() : c->args[0];
        const bool simple = arg && arg->kind == ExprKind::Ident;
        const std::string name = simple ? std::static_pointer_cast<IdentExpr>(arg)->name : std::string();
        if (simple && st_.moved.count(name) != 0) {
            error(arg->loc, "MK3066",
                  "'" + name + "' was already moved: a binding can be handed over once.");
            return;
        }
        expr(arg);
        if (simple) {
            st_.moved.insert(name);
            st_.owning.erase(name);
        }
        return;
    }
    expr(c->callee);
    auto target = sema_.calls.find(c.get());
    const bool externCall = target != sema_.calls.end() &&
                            target->second.kind == CallTarget::Kind::Extern;
    for (const ExprPtr& arg : c->args) {
        // MKOD 1.0.7: `&x` passed straight to an `extern "C"` function is a borrow
        // (the runtime fills the `out` parameter during the call), so the binding
        // is released when its block ends and there is nothing to report.
        borrowAddressArg_ = externCall && arg && arg->kind == ExprKind::Unary &&
                            std::static_pointer_cast<UnaryExpr>(arg)->op == Tok::Amp;
        expr(arg);
        borrowAddressArg_ = false;
    }
    // MKOD 1.0.6 stage 2: an argument that converts to a raw pointer (`raw(s)`
    // where the parameter is `ptr u8` or `ptr char`) hands the bytes of the
    // binding to the callee, so the binding is never released.
    for (const ExprPtr& arg : c->args) {
        if (!arg) continue;
        const ConvKind conv = sema_.convOf(arg.get());
        if (conv != ConvKind::CStr && conv != ConvKind::VoidPtr && conv != ConvKind::Data &&
            conv != ConvKind::BytePtr)
            continue;
        const std::string name = baseName(arg);
        if (!name.empty() && st_.owning.count(name) != 0)
            reportNotReleased(arg->loc, name, "a raw pointer to its bytes is passed to a call");
    }
    if (target == sema_.calls.end()) return;
    // `new T{ f = &x }` puts the address into a heap object.
    if (target->second.kind == CallTarget::Kind::New) {
        for (const ExprPtr& arg : c->args) {
            if (!arg || arg->kind != ExprKind::StructInit) continue;
            for (const FieldInit& f : std::static_pointer_cast<StructInitExpr>(arg)->fields) {
                const std::string addr = localAddressOf(f.value, st_);
                if (!addr.empty())
                    reportEscape(f.value->loc, addr, "it is stored in a 'new' object");
            }
        }
        return;
    }
    // Two `ref T` parameters bound to the same variable alias each other.
    if (target->second.kind == CallTarget::Kind::Indirect) {
        // MKOD 1.0.6 stage 2: the calling statement cannot own the result of an
        // indirect (closure) call - the callee may hand back a borrowed object -
        // so a value the closure built is never released.
        const TypePtr ret = sema_.typeOf(c.get());
        if (owningValueType(ret) && reportLeaks_) {
            std::string callee = "the closure";
            const std::string calleeName = baseName(c->callee);
            if (!calleeName.empty()) callee = "'" + calleeName + "'";
            error(c->loc, "MK3064",
                  "The result of the call of " + callee + " is not released: the value an indirect "
                  "(closure) call returns is owned by nobody.",
                  "Return the value from a named function (the caller owns it then), or keep the "
                  "result inside the closure.");
        }
    }
    const FuncInfo* fn = target->second.func;
    if (fn == nullptr) return;
    std::unordered_set<std::string> borrowed;
    for (size_t i = 0; i < c->args.size() && i < fn->params.size(); ++i) {
        const TypePtr& paramType = fn->params[i].type;
        if (!paramType || paramType->kind != TypeKind::Reference) continue;
        const std::string name = baseName(c->args[i]);
        if (name.empty()) continue;
        if (!borrowed.insert(name).second) {
            error(c->args[i]->loc, "MK3062",
                  "'" + name + "' is borrowed twice by the call of '" + fn->name +
                      "': pass two different variables to two 'ref' parameters.");
        }
    }
}

void checkStrictFunction(const FuncInfo& fn, const SemaResult& sema, Diagnostics& diags) {
    if (fn.decl == nullptr || !fn.decl->body) return;
    StrictChecker checker(sema, diags, fn);
    checker.run(fn.decl->body);
}

// MKOD 1.0.6 stage 2: a global of an owning type keeps its object until the
// process ends - nothing releases a global. A global initialised with a string
// literal holds the pinned literal instead, which is not a heap object.
void checkStrictGlobalValues(const std::deque<GlobalInfo>& globals, const SemaResult& sema,
                              Diagnostics& diags) {
    for (const GlobalInfo& g : globals) {
        if (g.isExtern || g.decl == nullptr) continue;
        // The standard library is exempt, exactly like its functions.
        if (g.module != nullptr && g.module->name.rfind("std.", 0) == 0) continue;
        if (!owningValueType(g.type)) continue;
        const ExprPtr& init = g.decl->init;
        if (pinnedLiteral(sema, init)) continue;
        diags.error(g.loc, "MK3065",
                    "The global '" + g.name + "' keeps its object until the program ends: a global "
                    "is never released.",
                    "Build the value in the function that uses it, or allocate it with 'new' and "
                    "release it with 'delete'.");
    }
}

}  // namespace

// MKOD 1.0.5 stage 6: entry point used by checkFunctionBody (sema.cpp).
void Analyzer::checkStrictBody(const FuncInfo& f) {
    checkStrictFunction(f, result_, diags_);
}

// MKOD 1.0.6 stage 2: entry point for the whole program (sema.cpp, once every
// global type is resolved).
void Analyzer::checkStrictGlobals() { checkStrictGlobalValues(globalPool_, result_, diags_); }

}  // namespace mkod
