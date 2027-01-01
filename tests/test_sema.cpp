// Semantic analysis unit tests (MarkK 1.0)
#include "test_common.hpp"

using namespace mkod;

namespace {

struct Analyzed {
    Diagnostics diags;
    Program program;
    SemaResult sema;
};

// Parses and analyses `src` with the given options, keeping the AST alive.
bool analyzeWith(const std::string& src, Analyzed& out, const SemaOptions& opts) {
    Module mod = mkodtest::parseSource(src, out.diags);
    out.program = mkodtest::programFrom(std::move(mod));
    out.sema = analyzeProgram(out.program, out.diags, opts);
    return out.sema.ok && !out.diags.hasErrors();
}

// Parses and analyses `src`, keeping the AST alive for the assertions.
bool analyze(const std::string& src, Analyzed& out) {
    return analyzeWith(src, out, SemaOptions{});
}

// MKOD 1.0.5 stage 6: same as analyze() with the ownership / borrow checks on.
bool analyzeStrict(const std::string& src, Analyzed& out) {
    SemaOptions opts;
    opts.strict = true;
    return analyzeWith(src, out, opts);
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

// MKOD 1.0.5 stage 3(b): enums that carry data.
MKOD_TEST(Sema, AcceptsPayloadEnums) {
    Analyzed a;
    CHECK(analyze(
        "enum Shape:\n"
        "    Point\n"
        "    Circle(f64)\n"
        "    Rect(w: f64, h: f64)\n"
        "fn area(s: Shape) -> f64:\n"
        "    return match s:\n"
        "        case Shape.Point: 0.0\n"
        "        case Shape.Circle(r): 3.0 * r * r\n"
        "        case Shape.Rect(w, h): w * h\n"
        "fn f() -> f64:\n"
        "    let a = Shape.Circle(2.0)\n"
        "    let b = Shape.Rect(1.0, 2.0)\n"
        "    return area(a) + area(b)\n",
        a));
    // A bare `Variant(r)` pattern takes the enum from the matched value, and
    // `_` ignores a payload value.
    Analyzed b;
    CHECK(analyze(
        "enum Shape:\n"
        "    Point\n"
        "    Circle(f64)\n"
        "fn is_circle(s: Shape) -> bool:\n"
        "    return match s:\n"
        "        case Circle(_): true\n"
        "        case Shape.Point: false\n",
        b));
}

MKOD_TEST(Sema, RejectsPayloadEnumMisuse) {
    // A payload variant needs its values.
    Analyzed arity;
    CHECK(!analyze(
        "enum Shape:\n"
        "    Point\n"
        "    Circle(f64)\n"
        "fn f() -> i32:\n"
        "    let a = Shape.Circle(1.0, 2.0)\n"
        "    return 0\n",
        arity));
    CHECK(mkodtest::hasDiag(arity.diags, "MK3047"));

    // ... and a payloadless variant takes none.
    Analyzed noPayload;
    CHECK(!analyze(
        "enum Shape:\n"
        "    Point\n"
        "    Circle(f64)\n"
        "fn f() -> i32:\n"
        "    let a = Shape.Point(1)\n"
        "    return 0\n",
        noPayload));
    CHECK(mkodtest::hasDiag(noPayload.diags, "MK3047"));

    // A payload pattern must bind every value of the variant.
    Analyzed bindings;
    CHECK(!analyze(
        "enum Shape:\n"
        "    Point\n"
        "    Rect(w: f64, h: f64)\n"
        "fn area(s: Shape) -> f64:\n"
        "    return match s:\n"
        "        case Shape.Point: 0.0\n"
        "        case Shape.Rect(w): w\n",
        bindings));
    CHECK(mkodtest::hasDiag(bindings.diags, "MK3048"));

    // An enum with data has no '==', 'is' or 'as'.
    Analyzed eq;
    CHECK(!analyze(
        "enum Shape:\n"
        "    Point\n"
        "    Circle(f64)\n"
        "fn f(s: Shape) -> bool:\n"
        "    return s == Shape.Circle(1.0)\n",
        eq));
    CHECK(mkodtest::hasDiag(eq.diags, "MK3049"));

    Analyzed is;
    CHECK(!analyze(
        "enum Shape:\n"
        "    Point\n"
        "    Circle(f64)\n"
        "fn f(s: Shape) -> bool:\n"
        "    return s is Shape.Circle\n",
        is));
    CHECK(mkodtest::hasDiag(is.diags, "MK3049"));

    Analyzed cast;
    CHECK(!analyze(
        "enum Shape:\n"
        "    Point\n"
        "    Circle(f64)\n"
        "fn f(s: Shape) -> i32:\n"
        "    return s as i32\n",
        cast));
    CHECK(mkodtest::hasDiag(cast.diags, "MK3049"));

    // Exhaustiveness counts the payload variants too.
    Analyzed exhaustive;
    CHECK(!analyze(
        "enum Shape:\n"
        "    Point\n"
        "    Circle(f64)\n"
        "fn area(s: Shape) -> f64:\n"
        "    return match s:\n"
        "        case Shape.Point: 0.0\n",
        exhaustive));
    CHECK(mkodtest::hasDiag(exhaustive.diags, "MK3026"));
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

// MKOD 1.0.5: overloads - one name, several parameter lists, the best match
// wins by argument type; identical signatures and unmatched calls are errors.
MKOD_TEST(Sema, ResolvesOverloads) {
    Analyzed a;
    CHECK(analyze(
        "fn pick(x: i32) -> i32:\n"
        "    return 1\n"
        "fn pick(x: str) -> i32:\n"
        "    return 2\n"
        "fn pick(x: i32, y: i32) -> i32:\n"
        "    return 3\n"
        "fn main() -> i32:\n"
        "    return pick(1) + pick(\"a\") + pick(1, 2)\n",
        a));
    const Module& mod = *a.program.root;
    CHECK_EQ(mod.funcs.size(), size_t(4));

    Analyzed dup;
    CHECK(!analyze(
        "fn pick(x: i32) -> i32:\n"
        "    return 1\n"
        "fn pick(y: i32) -> i32:\n"
        "    return 2\n"
        "fn main() -> i32:\n"
        "    return pick(1)\n",
        dup));
    CHECK(mkodtest::hasDiag(dup.diags, "MK3014"));

    Analyzed bad;
    CHECK(!analyze(
        "fn pick(x: str) -> i32:\n"
        "    return 1\n"
        "fn pick(x: i32) -> i32:\n"
        "    return 2\n"
        "fn main() -> i32:\n"
        "    let xs = [1, 2]\n"
        "    return pick(xs)\n",
        bad));
    CHECK(mkodtest::hasDiag(bad.diags, "MK3012"));
}

// MKOD 1.0.5 stage 3: `match` as an expression.
MKOD_TEST(Sema, ChecksMatchExpressions) {
    Analyzed a;
    CHECK(analyze(
        "fn name_of(code: i32) -> str:\n"
        "    return match code:\n"
        "        case 1: \"one\"\n"
        "        case 2: \"two\"\n"
        "        default: \"many\"\n"
        "fn main() -> i32:\n"
        "    let s = name_of(1)\n"
        "    let n = match 3:\n"
        "        case 1: 10\n"
        "        default: 20\n"
        "    return n\n",
        a));
    const Module& mod = *a.program.root;
    CHECK_EQ(mod.funcs.size(), size_t(2));

    // The arms must agree on one type.
    Analyzed bad;
    CHECK(!analyze(
        "fn main() -> i32:\n"
        "    let x = match 1:\n"
        "        case 1: 10\n"
        "        default: \"many\"\n"
        "    return x\n",
        bad));
    CHECK(mkodtest::hasDiag(bad.diags, "MK3006"));

    // An enum match expression must be exhaustive.
    Analyzed partial;
    CHECK(!analyze(
        "enum Color:\n"
        "    Red = 1\n"
        "    Blue = 2\n"
        "fn main() -> i32:\n"
        "    let c = Color.Red\n"
        "    let x = match c:\n"
        "        case Color.Red: 1\n"
        "    return x\n",
        partial));
    CHECK(mkodtest::hasDiag(partial.diags, "MK3026"));
}

// MKOD 1.0.5 stage 2: interfaces, impl blocks and dynamic dispatch.
MKOD_TEST(Sema, ChecksInterfaceImpls) {
    Analyzed a;
    CHECK(analyze(
        "interface Shape:\n"
        "    fn area(self) -> f64\n"
        "struct Circle:\n"
        "    r: f64\n"
        "impl Shape for Circle:\n"
        "    fn area(self) -> f64:\n"
        "        return self.r\n"
        "fn measure(s: Shape) -> f64:\n"
        "    return s.area()\n"
        "fn main() -> i32:\n"
        "    let c = Circle{r = 2.0}\n"
        "    let s: Shape = c\n"
        "    return measure(s) as i32\n",
        a));
    CHECK_EQ(a.sema.interfaces.size(), size_t(1));
    CHECK_EQ(a.sema.impls.size(), size_t(1));
    CHECK(a.sema.impls[0]->tag > 0);

    // A missing interface method is MK3036.
    Analyzed missing;
    CHECK(!analyze(
        "interface Shape:\n"
        "    fn area(self) -> f64\n"
        "    fn name(self) -> str\n"
        "struct Circle:\n"
        "    r: f64\n"
        "impl Shape for Circle:\n"
        "    fn area(self) -> f64:\n"
        "        return self.r\n"
        "fn main() -> i32:\n"
        "    return 0\n",
        missing));
    CHECK(mkodtest::hasDiag(missing.diags, "MK3036"));

    // A wrong signature is MK3038.
    Analyzed wrongSig;
    CHECK(!analyze(
        "interface Shape:\n"
        "    fn area(self) -> f64\n"
        "struct Circle:\n"
        "    r: f64\n"
        "impl Shape for Circle:\n"
        "    fn area(self) -> i32:\n"
        "        return 1\n"
        "fn main() -> i32:\n"
        "    return 0\n",
        wrongSig));
    CHECK(mkodtest::hasDiag(wrongSig.diags, "MK3038"));

    // An unknown interface is MK3039, a non-struct type is MK3040.
    Analyzed unknown;
    CHECK(!analyze(
        "struct Circle:\n"
        "    r: f64\n"
        "impl Nope for Circle:\n"
        "    fn area(self) -> f64:\n"
        "        return self.r\n"
        "fn main() -> i32:\n"
        "    return 0\n",
        unknown));
    CHECK(mkodtest::hasDiag(unknown.diags, "MK3039"));

    Analyzed notStruct;
    CHECK(!analyze(
        "interface Shape:\n"
        "    fn area(self) -> f64\n"
        "impl Shape for i32:\n"
        "    fn area(self) -> f64:\n"
        "        return 1.0\n"
        "fn main() -> i32:\n"
        "    return 0\n",
        notStruct));
    CHECK(mkodtest::hasDiag(notStruct.diags, "MK3040"));

    // A struct that does not implement the interface cannot be converted.
    Analyzed noImpl;
    CHECK(!analyze(
        "interface Shape:\n"
        "    fn area(self) -> f64\n"
        "struct Circle:\n"
        "    r: f64\n"
        "fn main() -> i32:\n"
        "    let c = Circle{r = 1.0}\n"
        "    let s: Shape = c\n"
        "    return 0\n",
        noImpl));
    CHECK(mkodtest::hasDiag(noImpl.diags, "MK3006"));
}

// MKOD 1.0.5 stage 1: generic functions are monomorphized per call site.
MKOD_TEST(Sema, MonomorphizesGenericFunctions) {
    Analyzed a;
    CHECK(analyze(
        "fn max_of<T>(a: T, b: T) -> T:\n"
        "    if a > b:\n"
        "        return a\n"
        "    return b\n"
        "fn main() -> i32:\n"
        "    let i = max_of(1, 2)\n"
        "    let f = max_of(1.5, 2.5)\n"
        "    let s = max_of(\"a\", \"b\")\n"
        "    return i\n",
        a));
    const Module& mod = *a.program.root;
    // template + three instances + main
    CHECK_EQ(mod.funcs.size(), size_t(5));
    int instances = 0;
    for (const FuncDeclPtr& fd : mod.funcs) {
        if (fd->name != "max_of") continue;
        auto it = a.sema.funcByDecl.find(fd.get());
        CHECK(it != a.sema.funcByDecl.end());
        if (it->second->isGeneric) continue;
        ++instances;
        CHECK(it->second->emitName.find("__g__") != std::string::npos);
        CHECK(!it->second->ret || it->second->ret->kind != TypeKind::TypeParam);
    }
    CHECK_EQ(instances, 3);

    // A type parameter that no argument mentions cannot be inferred.
    Analyzed bad;
    CHECK(!analyze(
        "fn make<T>() -> i32:\n"
        "    return 1\n"
        "fn main() -> i32:\n"
        "    return make()\n",
        bad));
    CHECK(mkodtest::hasDiag(bad.diags, "MK3019"));

    // A generic function is not a first class value.
    Analyzed value;
    CHECK(!analyze(
        "fn identity<T>(x: T) -> T:\n"
        "    return x\n"
        "fn main() -> i32:\n"
        "    let f = identity\n"
        "    return 0\n",
        value));
    CHECK(mkodtest::hasDiag(value.diags, "MK3020"));

    // A generic function cannot share its name with another declaration.
    Analyzed clash;
    CHECK(!analyze(
        "fn pick<T>(x: T) -> T:\n"
        "    return x\n"
        "fn pick(x: i32) -> i32:\n"
        "    return x\n"
        "fn main() -> i32:\n"
        "    return pick(1)\n",
        clash));
    CHECK(mkodtest::hasDiag(clash.diags, "MK3014"));
}

// MKOD 1.0.5: enum <-> number casts (enum -> integer value, integer -> checked enum).
MKOD_TEST(Sema, ChecksEnumNumberCasts) {
    Analyzed a;
    CHECK(analyze(
        "enum Color:\n"
        "    Red = 1\n"
        "    Green = 2\n"
        "fn main() -> i32:\n"
        "    let c = Color.Green\n"
        "    let n = c as i32\n"
        "    let back = n as Color\n"
        "    return back as i32\n",
        a));

    Analyzed bad;
    CHECK(!analyze(
        "enum Color:\n"
        "    Red = 1\n"
        "fn main() -> i32:\n"
        "    let c = 1.5 as Color\n"
        "    return c as i32\n",
        bad));
    CHECK(mkodtest::hasDiag(bad.diags, "MK3022"));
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

// MKOD 1.0.5 stage 4: `defer`.
MKOD_TEST(Sema, ChecksDefer) {
    Analyzed a;
    CHECK(analyze(
        "fn bump(x: i32) -> i32:\n"
        "    return x\n"
        "fn work() -> i32:\n"
        "    var n = 0\n"
        "    defer n += 1\n"
        "    if n == 0:\n"
        "        defer bump(n)\n"
        "        return 1\n"
        "    return n\n"
        "fn main() -> i32:\n"
        "    return work()\n",
        a));
    // `defer` is contextual: it is still a valid identifier elsewhere.
    Analyzed named;
    CHECK(analyze(
        "fn main() -> i32:\n"
        "    let defer = 3\n"
        "    return defer\n",
        named));

    // A deferred statement is type checked where it appears.
    Analyzed badType;
    CHECK(!analyze(
        "fn main() -> i32:\n"
        "    defer nope(1)\n"
        "    return 0\n",
        badType));
    CHECK(mkodtest::hasDiag(badType.diags, "MK3003"));
}

// MKOD 1.0.5 stage 4: Option<T>, Result<T, E> and `?`.
MKOD_TEST(Sema, ChecksOptionResult) {
    Analyzed a;
    CHECK(analyze(
        "fn find(xs: [i32], needle: i32) -> Option<i32>:\n"
        "    for x in xs:\n"
        "        if x == needle:\n"
        "            return Some(x)\n"
        "    return None\n"
        "fn parse(text: str) -> Result<i32, str>:\n"
        "    if !text.is_int():\n"
        "        return Err(\"nan\")\n"
        "    return Ok(text.to_i32())\n"
        "fn sum(a: str, b: str) -> Result<i32, str>:\n"
        "    let x = parse(a)?\n"
        "    let y = parse(b)?\n"
        "    return Ok(x + y)\n"
        "fn first(xs: [i32]) -> Option<i32>:\n"
        "    let v = find(xs, 1)?\n"
        "    return Some(v)\n"
        "fn main() -> i32:\n"
        "    let o: Option<i32> = None\n"
        "    let n = o.unwrap_or(0)\n"
        "    let r: Result<i32, str> = Ok(1)\n"
        "    return n + r.unwrap()\n",
        a));

    // `?` needs the enclosing function to return the same family.
    Analyzed noOption;
    CHECK(!analyze(
        "fn f(o: Option<i32>) -> i32:\n"
        "    return o?\n",
        noOption));
    CHECK(mkodtest::hasDiag(noOption.diags, "MK3043"));

    // The Result error type has to match.
    Analyzed badErr;
    CHECK(!analyze(
        "fn g(r: Result<i32, i32>) -> Result<i32, str>:\n"
        "    let v = r?\n"
        "    return Ok(v)\n",
        badErr));
    CHECK(mkodtest::hasDiag(badErr.diags, "MK3044"));

    // `?` on something that is not an Option / Result.
    Analyzed badOperand;
    CHECK(!analyze(
        "fn h(n: i32) -> Option<i32>:\n"
        "    let v = n?\n"
        "    return Some(v)\n",
        badOperand));
    CHECK(mkodtest::hasDiag(badOperand.diags, "MK3042"));

    // Option takes one type argument, Result two.
    Analyzed badGeneric;
    CHECK(!analyze(
        "fn f(x: Option<i32, str>) -> i32:\n"
        "    return 0\n",
        badGeneric));
    CHECK(mkodtest::hasDiag(badGeneric.diags, "MK3045"));
}

MKOD_TEST(Sema, ChecksClosures) {
    Analyzed a;
    CHECK(analyze(
        "fn apply(f: fn(i32) -> i32, x: i32) -> i32:\n"
        "    return f(x)\n"
        "fn make_adder(n: i32) -> fn(i32) -> i32:\n"
        "    return fn(x: i32) -> i32: x + n\n"
        "fn main() -> i32:\n"
        "    let inc = fn(x: i32) -> i32: x + 1\n"
        "    let add2 = make_adder(2)\n"
        "    let fs: [fn(i32) -> i32] = [inc, add2]\n"
        "    return apply(fs[0], 41) + fs[1](1)\n",
        a));

    // A lambda body is checked like any other body: an unknown name is an error.
    Analyzed unknown;
    CHECK(!analyze(
        "fn main() -> i32:\n"
        "    let f = fn(x: i32) -> i32: x + missing\n"
        "    return f(1)\n",
        unknown));
    CHECK(mkodtest::hasDiag(unknown.diags, "MK3003"));

    // A closure does not convert to a different function type.
    Analyzed mismatch;
    CHECK(!analyze(
        "fn takes(f: fn(i32) -> i32) -> i32:\n"
        "    return f(1)\n"
        "fn main() -> i32:\n"
        "    let g = fn(x: i64) -> i32: 0\n"
        "    return takes(g)\n",
        mismatch));
    CHECK(mkodtest::hasDiag(mismatch.diags, "MK3012"));
}

MKOD_TEST(Sema, RejectsLambdaInExternFunctionPointer) {
    // MKOD 1.0.5 stage 5: an extern "C" parameter of function type takes a plain
    // code address, so a lambda (a closure) cannot be passed to it.
    Analyzed a;
    CHECK(!analyze(
        "extern \"C\":\n"
        "    fn mk_thread_spawn(entry: fn(argument: ptr) -> i32, argument: ptr) -> ptr\n"
        "fn worker(argument: ptr) -> i32:\n"
        "    return 0\n"
        "fn main() -> i32:\n"
        "    let h = mk_thread_spawn(fn(argument: ptr) -> i32: 0, null)\n"
        "    let ok = mk_thread_spawn(worker, null)\n"
        "    return 0\n",
        a));
    CHECK(mkodtest::hasDiag(a.diags, "MK3050"));
}

MKOD_TEST(Sema, ChecksStrictOwnership) {
    // MKOD 1.0.5 stage 6: `--strict` rejects the address of a local escaping the
    // function (MK3060). The same sources stay valid without the option.
    const std::string returnAddr =
        "fn bad() -> ptr i32:\n"
        "    let x = 1\n"
        "    return &x\n"
        "fn main() -> i32:\n"
        "    return 0\n";
    Analyzed ret;
    CHECK(!analyzeStrict(returnAddr, ret));
    CHECK(mkodtest::hasDiag(ret.diags, "MK3060"));
    Analyzed retLax;
    CHECK(analyze(returnAddr, retLax));

    // Storing the address in a global outlives the frame too.
    const std::string storeGlobal =
        "var g: ptr i32 = null\n"
        "fn bad():\n"
        "    let x = 1\n"
        "    g = &x\n"
        "fn main() -> i32:\n"
        "    return 0\n";
    Analyzed glob;
    CHECK(!analyzeStrict(storeGlobal, glob));
    CHECK(mkodtest::hasDiag(glob.diags, "MK3060"));

    // ... and so does putting it into a heap object.
    const std::string storeHeap =
        "struct Holder:\n"
        "    p: ptr i32\n"
        "fn bad() -> i32:\n"
        "    let x = 1\n"
        "    let h = new Holder{ p = &x }\n"
        "    if h == null:\n"
        "        return 1\n"
        "    delete h\n"
        "    return 0\n"
        "fn main() -> i32:\n"
        "    return 0\n";
    Analyzed heap;
    CHECK(!analyzeStrict(storeHeap, heap));
    CHECK(mkodtest::hasDiag(heap.diags, "MK3060"));

    // A closure keeps its environment on the heap, so capturing the address of a
    // local leaks it; the escape is reported once, not on every use.
    const std::string captureAddr =
        "fn bad() -> i32:\n"
        "    let x = 1\n"
        "    let p = &x\n"
        "    let f = fn() -> ptr i32: p\n"
        "    let q = f()\n"
        "    if q == null:\n"
        "        return 1\n"
        "    return 0\n"
        "fn main() -> i32:\n"
        "    return 0\n";
    Analyzed cap;
    CHECK(!analyzeStrict(captureAddr, cap));
    CHECK(mkodtest::hasDiag(cap.diags, "MK3060"));
    int escapes = 0;
    for (const Diagnostic& item : cap.diags.all()) {
        if (item.code == "MK3060") ++escapes;
    }
    CHECK(escapes == 1);

    // MK3061: a value used after `delete`, and a second `delete`.
    Analyzed used;
    CHECK(!analyzeStrict(
        "struct Node:\n"
        "    v: i32\n"
        "fn bad() -> i32:\n"
        "    let n = new Node{ v = 1 }\n"
        "    if n == null:\n"
        "        return 1\n"
        "    delete n\n"
        "    return n.v\n"
        "fn main() -> i32:\n"
        "    return 0\n",
        used));
    CHECK(mkodtest::hasDiag(used.diags, "MK3061"));

    Analyzed twice;
    CHECK(!analyzeStrict(
        "struct Node:\n"
        "    v: i32\n"
        "fn bad() -> i32:\n"
        "    let n = new Node{ v = 1 }\n"
        "    if n == null:\n"
        "        return 1\n"
        "    delete n\n"
        "    delete n\n"
        "    return 0\n"
        "fn main() -> i32:\n"
        "    return 0\n",
        twice));
    CHECK(mkodtest::hasDiag(twice.diags, "MK3061"));

    // A branch that only sometimes deletes leaves the name usable afterwards ...
    Analyzed maybe;
    CHECK(analyzeStrict(
        "struct Node:\n"
        "    v: i32\n"
        "fn ok(flag: bool) -> i32:\n"
        "    let n = new Node{ v = 1 }\n"
        "    if n == null:\n"
        "        return 1\n"
        "    if flag:\n"
        "        delete n\n"
        "    return n.v\n"
        "fn main() -> i32:\n"
        "    return 0\n",
        maybe));
    // ... and a reassignment after `delete` makes it usable again.
    Analyzed revived;
    CHECK(analyzeStrict(
        "struct Node:\n"
        "    v: i32\n"
        "fn ok() -> i32:\n"
        "    var n = new Node{ v = 1 }\n"
        "    if n == null:\n"
        "        return 1\n"
        "    delete n\n"
        "    n = new Node{ v = 2 }\n"
        "    return n.v\n"
        "fn main() -> i32:\n"
        "    return 0\n",
        revived));

    // `defer delete n` runs when the frame ends, so the body may still read `n`.
    Analyzed deferred;
    CHECK(analyzeStrict(
        "struct Node:\n"
        "    v: i32\n"
        "fn f() -> i32:\n"
        "    let n = new Node{ v = 1 }\n"
        "    if n == null:\n"
        "        return 1\n"
        "    defer delete n\n"
        "    return n.v\n"
        "fn main() -> i32:\n"
        "    return f()\n",
        deferred));

    // MK3062: one call borrowing the same variable twice.
    const std::string borrowTwice =
        "fn merge(a: ref i32, b: ref i32) -> i32:\n"
        "    let t: i32 = a\n"
        "    let u: i32 = b\n"
        "    return t + u\n"
        "fn bad(x: ref i32) -> i32:\n"
        "    return merge(x, x)\n"
        "fn main() -> i32:\n"
        "    return 0\n";
    Analyzed twiceRef;
    CHECK(!analyzeStrict(borrowTwice, twiceRef));
    CHECK(mkodtest::hasDiag(twiceRef.diags, "MK3062"));
    Analyzed twiceRefLax;
    CHECK(analyze(borrowTwice, twiceRefLax));

    // Two different variables are fine, and so is a function with only one `ref`.
    Analyzed distinct;
    CHECK(analyzeStrict(
        "fn merge(a: ref i32, b: ref i32) -> i32:\n"
        "    let t: i32 = a\n"
        "    let u: i32 = b\n"
        "    return t + u\n"
        "fn ok(x: ref i32, y: ref i32) -> i32:\n"
        "    return merge(x, y)\n"
        "fn main() -> i32:\n"
        "    return 0\n",
        distinct));

    // MKOD 1.0.6 stage 2: MK3063 - a binding that owns an object hands out its
    // address, so the native backend never releases it.
    const std::string leakAddress =
        "fn take(p: ptr str) -> i32:\n"
        "    if p == null:\n"
        "        return 0\n"
        "    return 1\n"
        "fn bad() -> i32:\n"
        "    let s = \"a\" + \"b\"\n"
        "    return take(&s)\n"
        "fn main() -> i32:\n"
        "    return 0\n";
    Analyzed addrLeak;
    CHECK(!analyzeStrict(leakAddress, addrLeak));
    CHECK(mkodtest::hasDiag(addrLeak.diags, "MK3063"));
    Analyzed addrLeakLax;
    CHECK(analyze(leakAddress, addrLeakLax));

    // ... and so does a raw byte pointer handed to a call.
    Analyzed rawLeak;
    CHECK(!analyzeStrict(
        "fn raw(p: ptr u8) -> i32:\n"
        "    if p == null:\n"
        "        return 0\n"
        "    return 1\n"
        "fn bad() -> i32:\n"
        "    let s = \"c\" + \"d\"\n"
        "    return raw(s)\n"
        "fn main() -> i32:\n"
        "    return 0\n",
        rawLeak));
    CHECK(mkodtest::hasDiag(rawLeak.diags, "MK3063"));

    // A pinned literal has no heap object to keep alive, and `&x` of a number is
    // not an owning binding.
    Analyzed noLeak;
    CHECK(analyzeStrict(
        "fn peek(p: ptr i32) -> i32:\n"
        "    if p == null:\n"
        "        return 0\n"
        "    return *p\n"
        "fn ok() -> i32:\n"
        "    let s = \"literal\"\n"
        "    var x = 1\n"
        "    let n = peek(&x)\n"
        "    return s.len() + n\n"
        "fn main() -> i32:\n"
        "    return ok()\n",
        noLeak));

    // MK3064: the result of an indirect (closure) call is owned by nobody.
    Analyzed closureLeak;
    CHECK(!analyzeStrict(
        "fn bad() -> i32:\n"
        "    let f = fn() -> str: \"x\" + \"y\"\n"
        "    let s = f()\n"
        "    return s.len()\n"
        "fn main() -> i32:\n"
        "    return 0\n",
        closureLeak));
    CHECK(mkodtest::hasDiag(closureLeak.diags, "MK3064"));

    // A closure that returns a number owns nothing, so it stays clean.
    Analyzed closureNumber;
    CHECK(analyzeStrict(
        "fn ok() -> i32:\n"
        "    let f = fn() -> i32: 2 + 3\n"
        "    return f()\n"
        "fn main() -> i32:\n"
        "    return ok()\n",
        closureNumber));

    // MK3065: a global of an owning type lives until the process ends.
    const std::string globalLeak =
        "var names: [str]\n"
        "fn main() -> i32:\n"
        "    names.push(\"a\")\n"
        "    return names.len()\n";
    Analyzed globLeak;
    CHECK(!analyzeStrict(globalLeak, globLeak));
    CHECK(mkodtest::hasDiag(globLeak.diags, "MK3065"));
    Analyzed globLeakLax;
    CHECK(analyze(globalLeak, globLeakLax));

    // A global that holds a pinned string literal allocates nothing.
    Analyzed literalGlobal;
    CHECK(analyzeStrict(
        "var label: str = \"ready\"\n"
        "fn main() -> i32:\n"
        "    return label.len()\n",
        literalGlobal));
}
// MKOD 1.0.5 stage 8: `async fn` and `await`.
//
// Tasks are eager, so a call to an async function already holds its value and
// `await` takes it: the type of `await expr` is the type of the operand. `await`
// is allowed in an `async fn` and in `main`; elsewhere it is MK3070. Awaiting a
// function that returns nothing is MK3071, and `main` cannot be async (MK4008).
MKOD_TEST(Sema, ChecksAsyncAwait) {
    Analyzed a;
    CHECK(analyze(
        "struct Job:\n"
        "    left: i32\n"
        "    async fn run(self, by: i32) -> i32:\n"
        "        return self.left + by\n"
        "async fn add(x: i32, y: i32) -> i32:\n"
        "    return x + y\n"
        "async fn twice(x: i32) -> i32:\n"
        "    let first = await add(x, x)\n"
        "    return await add(first, 1)\n"
        "async fn report(text: str):\n"
        "    let _copy = text\n"
        "fn main() -> i32:\n"
        "    let total = await twice(4)\n"
        "    var job = Job{left = 1}\n"
        "    let done = await job.run(total)\n"
        "    report(\"ok\")\n"
        "    return done\n",
        a));
    const Module& mod = *a.program.root;
    bool sawAsync = false;
    for (const FuncDeclPtr& fd : mod.funcs) {
        if (fd && fd->name == "twice" && fd->isAsync) sawAsync = true;
    }
    CHECK(sawAsync);
}

MKOD_TEST(Sema, RejectsAwaitOutsideAsync) {
    // `await` in a plain function is MK3070; in `main` it is accepted.
    Analyzed bad;
    CHECK(!analyze(
        "async fn value() -> i32:\n"
        "    return 1\n"
        "fn helper() -> i32:\n"
        "    return await value()\n"
        "fn main() -> i32:\n"
        "    return await value()\n",
        bad));
    CHECK(mkodtest::hasDiag(bad.diags, "MK3070"));

    // awaiting a function that returns nothing is MK3071
    Analyzed empty;
    CHECK(!analyze(
        "async fn nothing():\n"
        "    let _x = 1\n"
        "fn main() -> i32:\n"
        "    let v = await nothing()\n"
        "    return 0\n",
        empty));
    CHECK(mkodtest::hasDiag(empty.diags, "MK3071"));

    // `main` cannot be an async function (the entry point check runs when the
    // program needs an entry point)
    Analyzed asyncMain;
    SemaOptions withMain;
    withMain.requireMain = true;
    CHECK(!analyzeWith(
        "async fn main() -> i32:\n"
        "    return 0\n",
        asyncMain, withMain));
    CHECK(mkodtest::hasDiag(asyncMain.diags, "MK4008"));
}
