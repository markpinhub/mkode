// Semantic analysis unit tests (MarkK 1.0)
#include "test_common.hpp"

using namespace mkod;

namespace {

struct Analyzed {
    Diagnostics diags;
    Program program;
    SemaResult sema;
};

// Parses and analyses `src`, keeping the AST alive for the assertions.
bool analyze(const std::string& src, Analyzed& out) {
    Module mod = mkodtest::parseSource(src, out.diags);
    out.program = mkodtest::programFrom(std::move(mod));
    out.sema = analyzeProgram(out.program, out.diags, SemaOptions{});
    return out.sema.ok && !out.diags.hasErrors();
}

}  // namespace

MKOD_TEST(Sema, InfersLetTypes) {
    Analyzed a;
    CHECK(analyze(
        "fn f() -> i32:\n"
        "    let count = 41 + 1\n"
        "    let ratio = 1.5\n"
        "    let flag = true\n"
        "    let text = \"hi\"\n"
        "    return count\n",
        a));
    const Module& mod = *a.program.root;
    const auto& stmts = mod.funcs[0]->body->stmts;
    CHECK_EQ(stmts.size(), size_t(5));
    auto count = std::static_pointer_cast<LetStmt>(stmts[0]);
    CHECK(a.sema.letTypes.count(count.get()) == 1);
    CHECK_STR_EQ(typeToString(a.sema.letTypes[count.get()]), "i32");
    auto ratio = std::static_pointer_cast<LetStmt>(stmts[1]);
    CHECK_STR_EQ(typeToString(a.sema.letTypes[ratio.get()]), "f64");
    auto flag = std::static_pointer_cast<LetStmt>(stmts[2]);
    CHECK_STR_EQ(typeToString(a.sema.letTypes[flag.get()]), "bool");
    auto text = std::static_pointer_cast<LetStmt>(stmts[3]);
    CHECK_STR_EQ(typeToString(a.sema.letTypes[text.get()]), "str");
}

MKOD_TEST(Sema, ReportsUnknownIdentifier) {
    Analyzed a;
    CHECK(!analyze("fn f() -> i32:\n    return missing\n", a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3003"));
    CHECK(mkodtest::hasErrorMessage(a.diags, "missing"));
}

MKOD_TEST(Sema, RejectsAssignmentToLet) {
    Analyzed a;
    CHECK(!analyze(
        "fn f() -> i32:\n"
        "    let x = 1\n"
        "    x = 2\n"
        "    return x\n",
        a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3005"));
}

MKOD_TEST(Sema, AllowsAssignmentToVar) {
    Analyzed a;
    CHECK(analyze(
        "fn f() -> i32:\n"
        "    var x = 1\n"
        "    x = 2\n"
        "    x += 3\n"
        "    return x\n",
        a));
}

MKOD_TEST(Sema, ReportsTypeMismatch) {
    Analyzed a;
    CHECK(!analyze(
        "fn f() -> i32:\n"
        "    let x: i32 = \"text\"\n"
        "    return 0\n",
        a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3006"));
    CHECK(mkodtest::hasErrorMessage(a.diags, "expected 'i32'"));
}

MKOD_TEST(Sema, AllowsNumericConversions) {
    Analyzed a;
    CHECK(analyze(
        "fn f() -> i32:\n"
        "    let x: f64 = 3\n"
        "    let y: i64 = 7\n"
        "    return (x as i32) + (y as i32)\n",
        a));
}

MKOD_TEST(Sema, ChecksConditionType) {
    Analyzed a;
    CHECK(!analyze("fn f():\n    if 1:\n        return\n", a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3007"));
}

MKOD_TEST(Sema, ChecksArgumentCount) {
    Analyzed a;
    CHECK(!analyze(
        "fn add(a: i32, b: i32) -> i32:\n"
        "    return a + b\n"
        "fn f() -> i32:\n"
        "    return add(1)\n",
        a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3011"));
    CHECK(mkodtest::hasErrorMessage(a.diags, "expects 2 argument(s)"));
}

MKOD_TEST(Sema, ChecksStructInitialisers) {
    Analyzed a;
    CHECK(!analyze(
        "struct Point:\n"
        "    x: i32\n"
        "    y: i32\n"
        "fn f() -> i32:\n"
        "    let p = Point{x = 1}\n"
        "    return p.x\n",
        a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3009"));

    Analyzed b;
    CHECK(!analyze(
        "struct Point:\n"
        "    x: i32\n"
        "fn f() -> i32:\n"
        "    let p = Point{x = 1, z = 2}\n"
        "    return 0\n",
        b));
    CHECK(mkodtest::hasDiag(b.diags, "MK3008"));
}

MKOD_TEST(Sema, ResolvesFieldsAndMethods) {
    Analyzed a;
    CHECK(analyze(
        "struct Counter:\n"
        "    value: i32\n"
        "\n"
        "    pub fn bump(self, by: i32) -> i32:\n"
        "        self.value += by\n"
        "        return self.value\n"
        "\n"
        "fn f() -> i32:\n"
        "    var c = Counter{value = 1}\n"
        "    return c.bump(2)\n",
        a));
    const Module& mod = *a.program.root;
    auto callStmt = std::static_pointer_cast<ExprStmt>(mod.funcs[0]->body->stmts[1]);
    auto call = std::static_pointer_cast<CallExpr>(callStmt->expr);
    CHECK(call != nullptr);
    CHECK(a.sema.calls.count(call.get()) == 1);
    CHECK(a.sema.calls[call.get()].kind == CallTarget::Kind::Method);
}

MKOD_TEST(Sema, ChecksReturnValues) {
    Analyzed a;
    CHECK(!analyze(
        "fn f() -> i32:\n"
        "    return\n",
        a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3013"));

    Analyzed b;
    CHECK(!analyze(
        "fn f() -> i32:\n"
        "    return \"text\"\n",
        b));
    CHECK(mkodtest::hasDiag(b.diags, "MK3013"));
}

MKOD_TEST(Sema, DetectsDuplicateDeclarations) {
    Analyzed a;
    CHECK(!analyze(
        "fn f() -> i32:\n"
        "    let x = 1\n"
        "    let x = 2\n"
        "    return x\n",
        a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3014"));
}

MKOD_TEST(Sema, ChecksMatchExhaustiveness) {
    Analyzed a;
    CHECK(!analyze(
        "enum Color:\n"
        "    Red\n"
        "    Green\n"
        "fn f(c: Color) -> i32:\n"
        "    match c:\n"
        "        case Color.Red:\n"
        "            return 1\n",
        a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3026"));

    Analyzed b;
    CHECK(analyze(
        "enum Color:\n"
        "    Red\n"
        "    Green\n"
        "fn f(c: Color) -> i32:\n"
        "    match c:\n"
        "        case Color.Red:\n"
        "            return 1\n"
        "        case Color.Green:\n"
        "            return 2\n",
        b));
}

MKOD_TEST(Sema, ChecksEnumPatterns) {
    Analyzed a;
    CHECK(!analyze(
        "enum Color:\n"
        "    Red\n"
        "fn f(c: Color) -> i32:\n"
        "    match c:\n"
        "        case Color.Blue:\n"
        "            return 1\n",
        a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3016"));
}

MKOD_TEST(Sema, ChecksArgumentTypes) {
    Analyzed a;
    CHECK(!analyze(
        "fn add(a: i32, b: i32) -> i32:\n"
        "    return a + b\n"
        "fn f() -> i32:\n"
        "    return add(1, \"two\")\n",
        a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3012"));
}

MKOD_TEST(Sema, ChecksForIn) {
    Analyzed a;
    CHECK(analyze(
        "fn f():\n"
        "    for i in 1..3:\n"
        "        let x = i\n",
        a));
    const Module& mod = *a.program.root;
    auto loop = std::static_pointer_cast<ForInStmt>(mod.funcs[0]->body->stmts[0]);
    CHECK(a.sema.forInTypes.count(loop.get()) == 1);
    CHECK_STR_EQ(typeToString(a.sema.forInTypes[loop.get()]), "i32");

    Analyzed b;
    CHECK(!analyze("fn f():\n    for x in 42:\n        return\n", b));
    CHECK(mkodtest::hasDiag(b.diags, "MK3032"));
}

MKOD_TEST(Sema, ChecksIndexing) {
    Analyzed a;
    CHECK(analyze(
        "fn f() -> i32:\n"
        "    let xs = [1, 2, 3]\n"
        "    return xs[0]\n",
        a));

    Analyzed b;
    CHECK(!analyze("fn f() -> i32:\n    return 5[0]\n", b));
    CHECK(mkodtest::hasDiag(b.diags, "MK3010"));
}

MKOD_TEST(Sema, ChecksStringInterpolation) {
    Analyzed a;
    CHECK(!analyze(
        "struct Point:\n"
        "    x: i32\n"
        "fn f() -> i32:\n"
        "    let p = Point{x = 1}\n"
        "    let text = \"point: {p}\"\n"
        "    return 0\n",
        a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3024"));
}

MKOD_TEST(Sema, AllowsInterpolationOfScalars) {
    Analyzed a;
    CHECK(analyze(
        "fn f() -> i32:\n"
        "    let total = 7\n"
        "    let ratio = 0.5\n"
        "    let text = \"total={total} ratio={ratio}\"\n"
        "    return 0\n",
        a));
}

MKOD_TEST(Sema, RequiresMainForBuilds) {
    Diagnostics diags;
    Module mod = mkodtest::parseSource("fn helper() -> i32:\n    return 0\n", diags);
    Program program = mkodtest::programFrom(std::move(mod));
    SemaOptions options;
    options.requireMain = true;
    SemaResult sema = analyzeProgram(program, diags, options);
    CHECK(!sema.ok);
    CHECK(mkodtest::hasDiag(diags, "MK4005"));

    Diagnostics diags2;
    Module good = mkodtest::parseSource("fn main() -> i32:\n    return 0\n", diags2);
    Program program2 = mkodtest::programFrom(std::move(good));
    SemaResult sema2 = analyzeProgram(program2, diags2, options);
    CHECK(sema2.ok);
    CHECK(sema2.mainFunc != nullptr);
}

MKOD_TEST(Sema, ChecksMainSignature) {
    Diagnostics diags;
    Module mod = mkodtest::parseSource("fn main(a: i32) -> i32:\n    return a\n", diags);
    Program program = mkodtest::programFrom(std::move(mod));
    SemaOptions options;
    options.requireMain = true;
    analyzeProgram(program, diags, options);
    CHECK(mkodtest::hasDiag(diags, "MK4008"));
}

MKOD_TEST(Sema, ChecksExternVariadicCalls) {
    Analyzed a;
    CHECK(analyze(
        "extern \"C\":\n"
        "    include \"stdio.h\"\n"
        "    fn printf(format: ptr u8, ...) -> i32\n"
        "\n"
        "fn f() -> i32:\n"
        "    printf(\"%d %s\", 1, \"two\")\n"
        "    return 0\n",
        a));
    const Module& mod = *a.program.root;
    auto callStmt = std::static_pointer_cast<ExprStmt>(mod.funcs[0]->body->stmts[0]);
    auto call = std::static_pointer_cast<CallExpr>(callStmt->expr);
    CHECK(a.sema.calls.count(call.get()) == 1);
    CHECK(a.sema.calls[call.get()].kind == CallTarget::Kind::Extern);
    CHECK(a.sema.convOf(call->args[0].get()) == ConvKind::CStr);
}