// Code generation unit tests (MarkK 1.0)
#include "test_common.hpp"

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
    CHECK_CONTAINS(fixture.cpp, "for (mkod::i32 i = 0; i <= ");
    CHECK_CONTAINS(fixture.cpp, "++i) {");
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