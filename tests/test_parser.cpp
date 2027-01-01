// Parser unit tests (MarkK 1.0)
#include "test_common.hpp"

using namespace mkod;

namespace {

bool hasDiagCode(const Diagnostics& d, const std::string& code) {
    for (const Diagnostic& item : d.all())
        if (item.code == code) return true;
    return false;
}

std::shared_ptr<LetStmt> firstLet(const Module& m) {
    if (m.funcs.empty() || !m.funcs[0]->body) return nullptr;
    for (const StmtPtr& s : m.funcs[0]->body->stmts) {
        if (s && s->kind == StmtKind::Let) return std::static_pointer_cast<LetStmt>(s);
    }
    return nullptr;
}

ExprPtr initOf(const Module& m) {
    auto l = firstLet(m);
    return l ? l->init : nullptr;
}

std::shared_ptr<BinaryExpr> asBinary(const ExprPtr& e) {
    if (!e || e->kind != ExprKind::Binary) return nullptr;
    return std::static_pointer_cast<BinaryExpr>(e);
}

// Wraps a single expression in a function so it can be parsed.
ExprPtr parseExpr(const std::string& expr, Diagnostics& d) {
    const std::string src = "fn f():\n    let __t = " + expr + "\n";
    Module m = mkodtest::parseSource(src, d);
    return initOf(m);
}

}  // namespace

MKOD_TEST(Parser, FunctionSignatureAndBody) {
    Diagnostics d;
    Module m = mkodtest::parseSource(
        "fn add(a: i32, b: i32) -> i32:\n"
        "    return a + b\n",
        d);
    CHECK(!d.hasErrors());
    CHECK_EQ(m.funcs.size(), size_t(1));
    CHECK_STR_EQ(m.funcs[0]->name, "add");
    CHECK_EQ(m.funcs[0]->params.size(), size_t(2));
    CHECK_STR_EQ(m.funcs[0]->params[0].name, "a");
    CHECK(m.funcs[0]->params[0].type != nullptr);
    CHECK(m.funcs[0]->retType != nullptr);
    CHECK(m.funcs[0]->body != nullptr);
    CHECK_EQ(m.funcs[0]->body->stmts.size(), size_t(1));
    CHECK_EQ(m.funcs[0]->body->stmts[0]->kind, StmtKind::Return);
}

MKOD_TEST(Parser, OperatorPrecedence) {
    Diagnostics d;
    ExprPtr e = parseExpr("1 + 2 * 3", d);
    CHECK(!d.hasErrors());
    auto add = asBinary(e);
    CHECK(add != nullptr);
    CHECK_EQ(add->op, Tok::Plus);
    CHECK_EQ(add->lhs->kind, ExprKind::Int);
    auto mul = asBinary(add->rhs);
    CHECK(mul != nullptr);
    CHECK_EQ(mul->op, Tok::Star);
    CHECK_EQ(mul->lhs->kind, ExprKind::Int);
    CHECK_EQ(mul->rhs->kind, ExprKind::Int);
}

MKOD_TEST(Parser, ShiftAndBitwisePrecedence) {
    Diagnostics d;
    ExprPtr e = parseExpr("1 | 2 ^ 3 & 4 << 5", d);
    CHECK(!d.hasErrors());
    auto bitorE = asBinary(e);
    CHECK(bitorE != nullptr);
    CHECK_EQ(bitorE->op, Tok::Pipe);
    auto x = asBinary(bitorE->rhs);
    CHECK(x != nullptr);
    CHECK_EQ(x->op, Tok::Caret);
    auto a = asBinary(x->rhs);
    CHECK(a != nullptr);
    CHECK_EQ(a->op, Tok::Amp);
    auto sh = asBinary(a->rhs);
    CHECK(sh != nullptr);
    CHECK_EQ(sh->op, Tok::Shl);
}

MKOD_TEST(Parser, PostfixChain) {
    Diagnostics d;
    ExprPtr e = parseExpr("foo.bar(1)[2]", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(e->kind, ExprKind::Index);
    auto ix = std::static_pointer_cast<IndexExpr>(e);
    CHECK_EQ(ix->index->kind, ExprKind::Int);
    CHECK_EQ(ix->base->kind, ExprKind::Call);
    auto call = std::static_pointer_cast<CallExpr>(ix->base);
    CHECK_EQ(call->args.size(), size_t(1));
    CHECK_EQ(call->callee->kind, ExprKind::Member);
    auto mem = std::static_pointer_cast<MemberExpr>(call->callee);
    CHECK_STR_EQ(mem->name, "bar");
    CHECK_EQ(mem->base->kind, ExprKind::Ident);
}

MKOD_TEST(Parser, StructInitialiser) {
    Diagnostics d;
    ExprPtr e = parseExpr("Point{x = 1, y = 2}", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(e->kind, ExprKind::StructInit);
    auto si = std::static_pointer_cast<StructInitExpr>(e);
    CHECK_STR_EQ(si->typeName, "Point");
    CHECK_EQ(si->fields.size(), size_t(2));
    CHECK_STR_EQ(si->fields[0].name, "x");
    CHECK_STR_EQ(si->fields[1].name, "y");
    CHECK(si->fields[0].value != nullptr);
}

MKOD_TEST(Parser, NewExpression) {
    Diagnostics d;
    ExprPtr e = parseExpr("new Point(1, 2)", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(e->kind, ExprKind::Call);
    auto call = std::static_pointer_cast<CallExpr>(e);
    CHECK_EQ(call->callee->kind, ExprKind::Ident);
    CHECK_STR_EQ(std::static_pointer_cast<IdentExpr>(call->callee)->name, "__mkod_new");
    CHECK_EQ(call->args.size(), size_t(3));
    CHECK_EQ(call->args[0]->kind, ExprKind::Ident);
}

MKOD_TEST(Parser, CastExpression) {
    Diagnostics d;
    ExprPtr e = parseExpr("x as i32", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(e->kind, ExprKind::Cast);
    auto c = std::static_pointer_cast<CastExpr>(e);
    CHECK(c->type != nullptr);
    CHECK(c->expr != nullptr);
    CHECK_EQ(c->type->kind, TypeExprKind::Named);
}

MKOD_TEST(Parser, ArrayLiteralAndRange) {
    Diagnostics d;
    ExprPtr arr = parseExpr("[1, 2, 3]", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(arr->kind, ExprKind::Call);
    CHECK_EQ(std::static_pointer_cast<CallExpr>(arr)->args.size(), size_t(3));

    ExprPtr range = parseExpr("1..5", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(range->kind, ExprKind::Call);
    auto rcall = std::static_pointer_cast<CallExpr>(range);
    CHECK_STR_EQ(std::static_pointer_cast<IdentExpr>(rcall->callee)->name, "__mkod_range");
    CHECK_EQ(rcall->args.size(), size_t(2));
}

MKOD_TEST(Parser, InterpolatedString) {
    Diagnostics d;
    ExprPtr e = parseExpr("\"a={1 + 2}b\"", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(e->kind, ExprKind::InterpString);
    auto is = std::static_pointer_cast<InterpStringExpr>(e);
    CHECK_EQ(is->text.size(), size_t(2));
    CHECK_STR_EQ(is->text[0], "a=");
    CHECK_STR_EQ(is->text[1], "b");
    CHECK_EQ(is->exprs.size(), size_t(1));
    CHECK(is->exprs[0] != nullptr);
    CHECK_EQ(is->exprs[0]->kind, ExprKind::Binary);
}

// MKOD 1.0.5: `{{` / `}}` are always literal braces, even in a string that
// also interpolates, and a newline after a binary operator continues the
// expression.
MKOD_TEST(Parser, BracesAndLineContinuation) {
    Diagnostics d;
    ExprPtr e = parseExpr("\"a{{3}} {1 + 2}b}}\"", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(e->kind, ExprKind::InterpString);
    auto is = std::static_pointer_cast<InterpStringExpr>(e);
    CHECK_EQ(is->text.size(), size_t(2));
    CHECK_STR_EQ(is->text[0], "a{3} ");
    CHECK_STR_EQ(is->text[1], "b}");
    CHECK_EQ(is->exprs.size(), size_t(1));

    Diagnostics d2;
    Module m = mkodtest::parseSource(
        "fn f() -> i32:\n"
        "    let x = 1 +\n"
        "        2\n"
        "    return x\n",
        d2);
    CHECK(!d2.hasErrors());
    CHECK_EQ(m.funcs.size(), size_t(1));
    const auto& stmts = m.funcs[0]->body->stmts;
    CHECK_EQ(stmts.size(), size_t(2));
    auto let = std::static_pointer_cast<LetStmt>(stmts[0]);
    CHECK_EQ(let->init->kind, ExprKind::Binary);
    auto bin = std::static_pointer_cast<BinaryExpr>(let->init);
    CHECK_EQ(bin->op, Tok::Plus);
    CHECK_EQ(bin->rhs->kind, ExprKind::Int);
}

MKOD_TEST(Parser, NamedArguments) {
    Diagnostics d;
    ExprPtr e = parseExpr("f(a = 1, 2)", d);
    CHECK(!d.hasErrors());
    auto call = std::static_pointer_cast<CallExpr>(e);
    CHECK_EQ(call->args.size(), size_t(2));
    CHECK_EQ(call->argNames.size(), size_t(2));
    CHECK_STR_EQ(call->argNames[0], "a");
    CHECK_STR_EQ(call->argNames[1], "");
}

MKOD_TEST(Parser, IfElifElseAndWhile) {
    Diagnostics d;
    Module m = mkodtest::parseSource(
        "fn f(x: i32) -> i32:\n"
        "    if x > 0:\n"
        "        return 1\n"
        "    elif x == 0:\n"
        "        return 0\n"
        "    else:\n"
        "        return -1\n"
        "    while x > 0:\n"
        "        x -= 1\n"
        "    return x\n",
        d);
    CHECK(!d.hasErrors());
    const auto& stmts = m.funcs[0]->body->stmts;
    CHECK_EQ(stmts.size(), size_t(3));
    CHECK_EQ(stmts[0]->kind, StmtKind::If);
    auto ifs = std::static_pointer_cast<IfStmt>(stmts[0]);
    CHECK(ifs->cond != nullptr);
    CHECK(ifs->thenBlock != nullptr);
    CHECK_EQ(ifs->elifs.size(), size_t(1));
    CHECK(ifs->elseBlock != nullptr);
    CHECK_EQ(stmts[1]->kind, StmtKind::While);
    CHECK_EQ(stmts[2]->kind, StmtKind::Return);
}

MKOD_TEST(Parser, ForInRangeAndList) {
    Diagnostics d;
    Module m = mkodtest::parseSource(
        "fn f():\n"
        "    for i in 1..5:\n"
        "        print(i)\n"
        "    for x in xs:\n"
        "        print(x)\n",
        d);
    CHECK(!d.hasErrors());
    const auto& stmts = m.funcs[0]->body->stmts;
    CHECK_EQ(stmts.size(), size_t(2));
    auto r = std::static_pointer_cast<ForInStmt>(stmts[0]);
    CHECK_STR_EQ(r->varName, "i");
    CHECK_EQ(r->kind, StmtKind::ForIn);
    CHECK(r->iterable->kind == ExprKind::Call);
    CHECK_EQ(std::static_pointer_cast<CallExpr>(r->iterable)->args.size(), size_t(2));
    auto l = std::static_pointer_cast<ForInStmt>(stmts[1]);
    CHECK_STR_EQ(l->varName, "x");
    CHECK_EQ(l->iterable->kind, ExprKind::Ident);
}

MKOD_TEST(Parser, MatchWithPatterns) {
    Diagnostics d;
    Module m = mkodtest::parseSource(
        "fn f(x: i32) -> i32:\n"
        "    match x:\n"
        "        case 1:\n"
        "            return 1\n"
        "        case 2..3:\n"
        "            return 2\n"
        "        case _:\n"
        "            return 0\n"
        "        default:\n"
        "            return -1\n",
        d);
    CHECK(!d.hasErrors());
    auto ms = std::static_pointer_cast<MatchStmt>(m.funcs[0]->body->stmts[0]);
    CHECK_EQ(ms->kind, StmtKind::Match);
    CHECK(ms->value != nullptr);
    CHECK_EQ(ms->cases.size(), size_t(3));
    CHECK_EQ(ms->cases[0].pattern.kind, PatternKind::Literal);
    CHECK_EQ(ms->cases[1].pattern.kind, PatternKind::Range);
    CHECK(ms->cases[1].pattern.rangeHigh != nullptr);
    CHECK_EQ(ms->cases[2].pattern.kind, PatternKind::Wildcard);
    CHECK(ms->defaultBlock != nullptr);
}

MKOD_TEST(Parser, LoopControlStatements) {
    Diagnostics d;
    Module m = mkodtest::parseSource(
        "fn f() -> i32:\n"
        "    for i in 1..5:\n"
        "        if i == 3:\n"
        "            continue\n"
        "        if i == 4:\n"
        "            break\n"
        "    return 0\n",
        d);
    CHECK(!d.hasErrors());
    auto forS = std::static_pointer_cast<ForInStmt>(m.funcs[0]->body->stmts[0]);
    CHECK_EQ(forS->kind, StmtKind::ForIn);
    CHECK_EQ(forS->body->stmts[0]->kind, StmtKind::If);
    auto firstIf = std::static_pointer_cast<IfStmt>(forS->body->stmts[0]);
    CHECK_EQ(firstIf->thenBlock->stmts[0]->kind, StmtKind::Continue);
    auto secondIf = std::static_pointer_cast<IfStmt>(forS->body->stmts[1]);
    CHECK_EQ(secondIf->thenBlock->stmts[0]->kind, StmtKind::Break);
}


MKOD_TEST(Parser, LogicalAndComparison) {
    Diagnostics d;
    ExprPtr e = parseExpr("a < b and not c or d", d);
    CHECK(!d.hasErrors());
    auto orE = asBinary(e);
    CHECK(orE != nullptr);
    CHECK_EQ(orE->op, Tok::KwOr);
    auto andE = asBinary(orE->lhs);
    CHECK(andE != nullptr);
    CHECK_EQ(andE->op, Tok::KwAnd);
    auto lt = asBinary(andE->lhs);
    CHECK(lt != nullptr);
    CHECK_EQ(lt->op, Tok::Lt);
    CHECK_EQ(andE->rhs->kind, ExprKind::Unary);
    CHECK_EQ(orE->rhs->kind, ExprKind::Ident);
}

MKOD_TEST(Parser, Declarations) {
    Diagnostics d;
    Module m = mkodtest::parseSource(
        "import std.io as io\n"
        "import std.math\n"
        "\n"
        "pub const VERSION: i32 = 1\n"
        "\n"
        "pub struct Point:\n"
        "    x: i32\n"
        "    y: i32\n"
        "\n"
        "    pub fn len(self) -> i32:\n"
        "        return 0\n"
        "\n"
        "class Counter:\n"
        "    value: i32\n"
        "\n"
        "    fn incr(self):\n"
        "        self.value += 1\n"
        "\n"
        "enum Color:\n"
        "    Red\n"
        "    Green = 5\n"
        "\n"
        "extern \"C\":\n"
        "    include \"stdio.h\"\n"
        "    link \"user32\"\n"
        "    fn puts(s: ptr u8) -> i32\n"
        "\n"
        "fn main() -> i32:\n"
        "    return 0\n",
        d);
    CHECK(!d.hasErrors());

    CHECK_EQ(m.imports.size(), size_t(2));
    CHECK_EQ(m.imports[0].path.size(), size_t(2));
    CHECK_STR_EQ(m.imports[0].path[0], "std");
    CHECK_STR_EQ(m.imports[0].path[1], "io");
    CHECK_STR_EQ(m.imports[0].alias, "io");
    CHECK(m.imports[1].alias.empty());

    CHECK_EQ(m.globals.size(), size_t(1));
    CHECK_STR_EQ(m.globals[0]->name, "VERSION");
    CHECK(m.globals[0]->isConst);
    CHECK(!m.globals[0]->isVar);
    CHECK_EQ(m.globals[0]->type->kind, TypeExprKind::Named);
    CHECK_STR_EQ(std::static_pointer_cast<NamedTypeExpr>(m.globals[0]->type)->path[0], "i32");

    CHECK_EQ(m.structs.size(), size_t(2));
    CHECK_STR_EQ(m.structs[0]->name, "Point");
    CHECK(m.structs[0]->isPub);
    CHECK(!m.structs[0]->isClass);
    CHECK_EQ(m.structs[0]->fields.size(), size_t(2));
    CHECK_EQ(m.structs[0]->methods.size(), size_t(1));
    CHECK_STR_EQ(m.structs[0]->methods[0]->name, "len");
    CHECK(m.structs[1]->isClass);
    CHECK_EQ(m.structs[1]->methods.size(), size_t(1));
    CHECK_EQ(m.structs[1]->methods[0]->params.size(), size_t(1));
    CHECK_STR_EQ(m.structs[1]->methods[0]->params[0].name, "self");

    CHECK_EQ(m.enums.size(), size_t(1));
    CHECK_STR_EQ(m.enums[0]->name, "Color");
    CHECK_EQ(m.enums[0]->variants.size(), size_t(2));
    CHECK_STR_EQ(m.enums[0]->variants[0].name, "Red");
    CHECK(m.enums[0]->variants[0].value == nullptr);
    CHECK(m.enums[0]->variants[1].value != nullptr);

    CHECK_EQ(m.externs.size(), size_t(1));
    CHECK_STR_EQ(m.externs[0]->abi, "C");
    CHECK_STR_EQ(m.externs[0]->header, "stdio.h");
    CHECK_EQ(m.externs[0]->libraries.size(), size_t(1));
    CHECK_STR_EQ(m.externs[0]->libraries[0], "user32");
    CHECK_EQ(m.externs[0]->funcs.size(), size_t(1));
    CHECK(m.externs[0]->funcs[0]->isExtern);
    CHECK(m.externs[0]->funcs[0]->body == nullptr);

    CHECK_EQ(m.funcs.size(), size_t(1));
    CHECK_STR_EQ(m.funcs[0]->name, "main");
}

MKOD_TEST(Parser, NestedTypesAndArrays) {
    Diagnostics d;
    ExprPtr e = parseExpr("new Box(1, 2.5, xs, flag, 'a')", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(e->kind, ExprKind::Call);
    auto call = std::static_pointer_cast<CallExpr>(e);
    CHECK_EQ(call->args.size(), size_t(6));  // type name + 5 arguments
    CHECK_EQ(call->args[0]->kind, ExprKind::Ident);
    CHECK_EQ(call->args[1]->kind, ExprKind::Int);
    CHECK_EQ(call->args[2]->kind, ExprKind::Float);

    ExprPtr idx = parseExpr("m[0][\"k\"]", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(idx->kind, ExprKind::Index);
    CHECK_EQ(std::static_pointer_cast<IndexExpr>(idx)->index->kind, ExprKind::String);

    ExprPtr chain = parseExpr("p.x.y", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(chain->kind, ExprKind::Member);
    CHECK_STR_EQ(std::static_pointer_cast<MemberExpr>(chain)->name, "y");
    CHECK_EQ(std::static_pointer_cast<MemberExpr>(chain)->base->kind, ExprKind::Member);
}

MKOD_TEST(Parser, ErrorFunctionName) {
    Diagnostics d;
    mkodtest::parseSource("fn 123():\n    return 0\n", d);
    CHECK(hasDiagCode(d, "MK2012"));
    // Error recovery must always make progress. The malformed header leaves a
    // stray 'indent'/'dedent' pair at top level: each one is reported exactly
    // once, so the diagnostic list stays tiny. A recovery loop that fails to
    // consume tokens would emit MK2003 millions of times and hang the driver.
    CHECK(hasDiagCode(d, "MK2003"));
    CHECK_EQ(d.errorCount(), 3);
}

MKOD_TEST(Parser, ErrorTopLevelStatement) {
    Diagnostics d;
    mkodtest::parseSource("x = 1\n", d);
    CHECK(hasDiagCode(d, "MK2003"));
}

MKOD_TEST(Parser, ErrorConstWithoutInitialiser) {
    Diagnostics d;
    mkodtest::parseSource("const MAX: i32\n", d);
    CHECK(hasDiagCode(d, "MK2022"));
}

MKOD_TEST(Parser, ErrorLoopControlOutsideLoop) {
    Diagnostics d;
    mkodtest::parseSource("fn f():\n    break\n    continue\n", d);
    CHECK(hasDiagCode(d, "MK3001"));
    CHECK(hasDiagCode(d, "MK3002"));
}

MKOD_TEST(Parser, ErrorExclusiveRange) {
    Diagnostics d;
    ExprPtr e = parseExpr("1..=5", d);
    CHECK(hasDiagCode(d, "MK2037"));
    CHECK(e != nullptr);
}

MKOD_TEST(Parser, ErrorInconsistentIndentation) {
    Diagnostics d;
    mkodtest::parseSource(
        "fn f():\n"
        "    if x:\n"
        "        y = 1\n"
        "      z = 2\n",
        d);
    CHECK(d.hasErrors());
    CHECK(hasDiagCode(d, "MK1002"));
}

// MKOD 1.0.5 stage 3(b): enum variants with a payload and payload patterns.
MKOD_TEST(Parser, EnumVariantPayloads) {
    Diagnostics d;
    Module mod = mkodtest::parseSource(
        "enum Shape:\n"
        "    Point\n"
        "    Circle(f64)\n"
        "    Rect(w: f64, h: f64)\n",
        d);
    CHECK(!d.hasErrors());
    CHECK_EQ(mod.enums.size(), size_t(1));
    const EnumDecl& e = *mod.enums[0];
    CHECK_EQ(e.variants.size(), size_t(3));
    CHECK(e.variants[0].payload.empty());
    CHECK_EQ(e.variants[1].payload.size(), size_t(1));
    CHECK_EQ(e.variants[2].payload.size(), size_t(2));
    CHECK_EQ(e.variants[2].payloadNames.size(), size_t(2));
    CHECK_STR_EQ(e.variants[2].payloadNames[0], "w");
    CHECK_STR_EQ(e.variants[2].payloadNames[1], "h");
}

MKOD_TEST(Parser, PayloadPatterns) {
    Diagnostics d;
    mkodtest::parseSource(
        "fn f(s: Shape) -> i32:\n"
        "    match s:\n"
        "        case Shape.Point:\n"
        "            return 0\n"
        "        case Shape.Rect(w, _):\n"
        "            return 1\n"
        "        case Circle(r):\n"
        "            return 2\n",
        d);
    CHECK(!d.hasErrors());
}

MKOD_TEST(Parser, ErrorPayloadPatternBinding) {
    Diagnostics d;
    mkodtest::parseSource(
        "fn f(s: Shape) -> i32:\n"
        "    match s:\n"
        "        case Circle(2):\n"
        "            return 0\n"
        "        default:\n"
        "            return 1\n",
        d);
    CHECK(hasDiagCode(d, "MK2041"));
}

MKOD_TEST(Parser, LambdaExpressions) {
    // MKOD 1.0.5 stage 5: both lambda forms are stored as a block body, so the
    // analyzer and the backends only ever see a function body.
    Diagnostics d;
    Module mod = mkodtest::parseSource(
        "fn main() -> i32:\n"
        "    let add = fn(a: i32, b: i32) -> i32: a + b\n"
        "    let log = fn(s: str):\n"
        "        print_line(s)\n"
        "    return add(1, 2)\n",
        d);
    CHECK(!d.hasErrors());
    const auto& stmts = mod.funcs[0]->body->stmts;
    CHECK_EQ(stmts.size(), size_t(3));

    auto add = std::static_pointer_cast<LetStmt>(stmts[0]);
    CHECK(add->init && add->init->kind == ExprKind::Lambda);
    auto addLam = std::static_pointer_cast<LambdaExpr>(add->init);
    CHECK_EQ(addLam->params.size(), size_t(2));
    CHECK_STR_EQ(addLam->params[0].name, "a");
    CHECK(addLam->retType != nullptr);
    CHECK(addLam->body && addLam->body->stmts.size() == 1);
    CHECK(addLam->body->stmts[0]->kind == StmtKind::Return);

    auto log = std::static_pointer_cast<LetStmt>(stmts[1]);
    auto logLam = std::static_pointer_cast<LambdaExpr>(log->init);
    CHECK_EQ(logLam->params.size(), size_t(1));
    CHECK(logLam->retType == nullptr);   // no `-> T`: a procedure
    CHECK(logLam->body && logLam->body->stmts.size() == 1);
}

MKOD_TEST(Parser, ErrorLambdaSyntax) {
    Diagnostics d;
    mkodtest::parseSource(
        "fn main() -> i32:\n"
        "    let bad = fn(1: i32) -> i32: 2\n"
        "    return 0\n",
        d);
    CHECK(hasDiagCode(d, "MK2013"));
}

