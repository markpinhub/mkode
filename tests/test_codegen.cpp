// Code generation unit tests (MarkK 1.0)
#include "test_common.hpp"
#include "../compiler/modules/module_graph.hpp"

using namespace mkod;

namespace {

struct CodegenFixture {
    Diagnostics diags;
    Program program;
    SemaResult sema;
    std::string cpp;

    bool generate(const std::string& src) {
        Module mod = mkodtest::parseSource(src, diags);
        program = mkodtest::programFrom(std::move(mod));
        SemaOptions options;
        options.requireMain = true;
        sema = analyzeProgram(program, diags, options);
        if (!sema.ok || diags.hasErrors()) return false;
        CodegenOptions codegenOptions;
        codegenOptions.sourceName = "test.mkod";
        CodegenResult result = generateCpp(program, sema, codegenOptions);
        cpp = result.cpp;
        return result.ok && !cpp.empty();
    }
};

}  // namespace

MKOD_TEST(Codegen, EmitsEntryPointAndCalls) {
    CodegenFixture fixture;
    CHECK(fixture.generate(
        "fn greet() -> void:\n"
        "    return\n"
        "\n"
        "fn main() -> i32:\n"
        "    greet()\n"
        "    return 0\n"));
    CHECK_CONTAINS(fixture.cpp, "#include <mkod/runtime.hpp>");
    CHECK_CONTAINS(fixture.cpp, "void mkod_test_greet();");
    CHECK_CONTAINS(fixture.cpp, "mkod::i32 mkod_test_main()");
    CHECK_CONTAINS(fixture.cpp, "mkod_test_greet();");
    CHECK_CONTAINS(fixture.cpp, "int main(int argc, char** argv) {");
    CHECK_CONTAINS(fixture.cpp, "mk_rt_init(argc, argv);");
    CHECK_CONTAINS(fixture.cpp, "return static_cast<int>(mkod_test_main());");
}

MKOD_TEST(Codegen, EmitsStructsAndMethods) {
    CodegenFixture fixture;
    CHECK(fixture.generate(
        "struct Counter:\n"
        "    value: i32\n"
        "\n"
        "    pub fn bump(self, by: i32) -> i32:\n"
        "        self.value += by\n"
        "        return self.value\n"
        "\n"
        "fn main() -> i32:\n"
        "    var c = Counter{value = 1}\n"
        "    return c.bump(2)\n"));
    CHECK_CONTAINS(fixture.cpp, "struct mkod_test_Counter;");
    CHECK_CONTAINS(fixture.cpp, "struct mkod_test_Counter {");
    CHECK_CONTAINS(fixture.cpp, "mkod::i32 value{};");
    CHECK_CONTAINS(fixture.cpp, "mkod::i32 bump(mkod::i32 by);");
    CHECK_CONTAINS(fixture.cpp, "mkod::i32 mkod_test_Counter::bump(mkod::i32 by) {");
    CHECK_CONTAINS(fixture.cpp, "((*this)).value += by;");
    CHECK_CONTAINS(fixture.cpp, "mkod_test_Counter{1}");
    CHECK_CONTAINS(fixture.cpp, "(c).bump(2)");
}

MKOD_TEST(Codegen, EmitsRangesAndLoops) {
    CodegenFixture fixture;
    CHECK(fixture.generate(
        "fn main() -> i32:\n"
        "    var total = 0\n"
        "    for i in 0..4:\n"
        "        total += i\n"
        "    return total\n"));
    // MKOD 1.0.6: the two bounds are evaluated into temporaries, lower bound
    // first, so the evaluation order does not depend on C++ argument order.
    CHECK_CONTAINS(fixture.cpp, " = 0;");
    CHECK_CONTAINS(fixture.cpp, " = 4;");
    CHECK_CONTAINS(fixture.cpp, "for (mkod::i32 i = __mkod_lo");
    CHECK_CONTAINS(fixture.cpp, "; i <= __mkod_hi");
    CHECK_CONTAINS(fixture.cpp, "; ++i) {");
}

MKOD_TEST(Codegen, EmitsEnumsAndMatch) {
    CodegenFixture fixture;
    CHECK(fixture.generate(
        "enum Color: i32\n"
        "    Red\n"
        "    Green = 5\n"
        "\n"
        "fn code(c: Color) -> i32:\n"
        "    match c:\n"
        "        case Color.Red:\n"
        "            return 1\n"
        "        case Color.Green:\n"
        "            return 5\n"
        "\n"
        "fn main() -> i32:\n"
        "    return code(Color.Green)\n"));
    CHECK_CONTAINS(fixture.cpp, "enum class mkod_test_Color : mkod::i32 {");
    CHECK_CONTAINS(fixture.cpp, "Red = 0,");
    CHECK_CONTAINS(fixture.cpp, "Green = 5");
    CHECK_CONTAINS(fixture.cpp, "mkod_test_Color::Red");
    CHECK_CONTAINS(fixture.cpp, "mkod_test_Color::Green");
    CHECK_CONTAINS(fixture.cpp, "code(mkod_test_Color::Green)");
}

MKOD_TEST(Codegen, EmitsStringInterpolation) {
    CodegenFixture fixture;
    CHECK(fixture.generate(
        "fn main() -> i32:\n"
        "    let total = 7\n"
        "    let text = \"total={total}\"\n"
        "    return 0\n"));
    CHECK_CONTAINS(fixture.cpp, "mkod::str(\"total=\")");
    CHECK_CONTAINS(fixture.cpp, "mkod::toString(total)");
}

MKOD_TEST(Codegen, EmitsExternDeclarations) {
    CodegenFixture fixture;
    CHECK(fixture.generate(
        "extern \"C\":\n"
        "    include \"stdio.h\"\n"
        "    link \"user32\"\n"
        "    fn printf(format: ptr u8, ...) -> i32\n"
        "\n"
        "fn main() -> i32:\n"
        "    printf(\"hi\\n\")\n"
        "    return 0\n"));
    CHECK_CONTAINS(fixture.cpp, "#include <stdio.h>");
    CHECK_CONTAINS(fixture.cpp, "#pragma comment(lib, \"user32.lib\")");
    CHECK_CONTAINS(fixture.cpp, "extern \"C\" mkod::i32 printf(const char* format, ...);");
    CHECK_CONTAINS(fixture.cpp, "printf((mkod::str(\"hi\\n\")).c_str());");
}

MKOD_TEST(Codegen, ManglesKeywordNames) {
    CodegenFixture fixture;
    CHECK(fixture.generate(
        "fn main() -> i32:\n"
        "    let auto = 1\n"
        "    let index = auto\n"
        "    return index\n"));
    CHECK_CONTAINS(fixture.cpp, "mk_auto");
    CHECK_CONTAINS(fixture.cpp, "mk_index");
}

MKOD_TEST(Codegen, EmitsCheckedIntegerArithmetic) {
    CodegenFixture fixture;
    CHECK(fixture.generate(
        "fn main() -> i32:\n"
        "    let a = 7\n"
        "    let b = 2\n"
        "    return a / b + a % b\n"));
    // MKOD 1.0.2: the checks carry the MKOD source location and function name
    // so a panic prints `  at <file>:<line>:<col> in fn <name>`.
    CHECK_CONTAINS(fixture.cpp, "mkod::checkedDiv(a, b, \"test.mkod\", 4, 12, \"main\")");
    CHECK_CONTAINS(fixture.cpp, "mkod::checkedMod(a, b, \"test.mkod\", 4, 20, \"main\")");
}

MKOD_TEST(Codegen, EmitsGlobalsAndConstants) {
    CodegenFixture fixture;
    CHECK(fixture.generate(
        "const PI: f64 = 3.141592653589793\n"
        "var counter: i32 = 0\n"
        "\n"
        "fn main() -> i32:\n"
        "    counter += 1\n"
        "    return counter\n"));
    CHECK_CONTAINS(fixture.cpp, "extern const mkod::f64 mkod_test_PI;");
    CHECK_CONTAINS(fixture.cpp, "const mkod::f64 mkod_test_PI = 3.14159");
    CHECK_CONTAINS(fixture.cpp, "mkod::i32 mkod_test_counter = 0;");
    CHECK_CONTAINS(fixture.cpp, "mkod_test_counter += 1;");
}
// MKOD 1.0.5 stage 7: separate compilation. `generateCppUnit` emits the shared
// declarations plus the definitions of one module only, so every module can be
// compiled to its own object file; the entry point and the interface
// dispatchers belong to the root module's unit.
MKOD_TEST(Codegen, EmitsPerModuleUnits) {
    CodegenFixture fixture;
    CHECK(fixture.generate(
        "struct Counter:\n"
        "    value: i32\n"
        "\n"
        "    pub fn bump(self, by: i32) -> i32:\n"
        "        self.value += by\n"
        "        return self.value\n"
        "\n"
        "fn main() -> i32:\n"
        "    var c = Counter{value = 1}\n"
        "    return c.bump(2)\n"));
    CodegenOptions options;
    options.sourceName = "test.mkod";
    const std::string rootName = fixture.sema.rootModule->mod->name;
    CodegenResult rootUnit = generateCppUnit(fixture.program, fixture.sema, options, rootName);
    CHECK_CONTAINS(rootUnit.cpp, "Translation unit of module");
    CHECK_CONTAINS(rootUnit.cpp, "mkod_test_Counter::bump(mkod::i32 by) {");
    CHECK_CONTAINS(rootUnit.cpp, "int main(int argc, char** argv) {");
    CHECK_CONTAINS(rootUnit.cpp, "mkod_test_main()");

    // A unit of another module carries the shared declarations and prototypes,
    // but none of the root module definitions and no entry point.
    CodegenResult otherUnit = generateCppUnit(fixture.program, fixture.sema, options, "other.module");
    CHECK_CONTAINS(otherUnit.cpp, "struct mkod_test_Counter;");
    CHECK_CONTAINS(otherUnit.cpp, "mkod::i32 bump(mkod::i32 by);");
    CHECK(otherUnit.cpp.find("mkod_test_Counter::bump") == std::string::npos);
    CHECK(otherUnit.cpp.find("int main(") == std::string::npos);
    CHECK(otherUnit.cpp.find("mkod_test_main() {") == std::string::npos);
}

// MKOD 1.0.5 stage 7: the fingerprint of a module covers its own source and the
// dependency closure, and the context (compiler version, backend, flags) is part
// of every fingerprint.
MKOD_TEST(Codegen, ModuleGraphFingerprints)
{
    Diagnostics diags;
    Module mod = mkodtest::parseSource(
        "fn main() -> i32:\n"
        "    return 0\n", diags);
    Program program = mkodtest::programFrom(std::move(mod));
    SemaOptions semaOptions;
    semaOptions.requireMain = true;
    SemaResult sema = analyzeProgram(program, diags, semaOptions);
    CHECK(sema.ok);

    ModuleGraph first = buildModuleGraph(program, "mkod1.0.5|release");
    CHECK_EQ(static_cast<int>(first.nodes.size()), 1);
    CHECK(!first.nodes[0].fingerprint.empty());
    CHECK(first.find(first.nodes[0].name) != nullptr);
    ModuleGraph again = buildModuleGraph(program, "mkod1.0.5|release");
    CHECK_STR_EQ(again.programKey, first.programKey);
    CHECK_STR_EQ(again.nodes[0].fingerprint, first.nodes[0].fingerprint);
    ModuleGraph debugBuild = buildModuleGraph(program, "mkod1.0.5|debug");
    CHECK(debugBuild.nodes[0].fingerprint != first.nodes[0].fingerprint);
    CHECK(debugBuild.programKey != first.programKey);
}
