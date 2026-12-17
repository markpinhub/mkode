// Lexer unit tests (MarkK 1.0)
#include "test_common.hpp"

using namespace mkod;

namespace {

bool hasDiagCode(const Diagnostics& d, const std::string& code) {
    for (const Diagnostic& item : d.all())
        if (item.code == code) return true;
    return false;
}

int countType(const std::vector<Token>& toks, Tok t) {
    int n = 0;
    for (const Token& tok : toks) if (tok.type == t) n++;
    return n;
}

}  // namespace

MKOD_TEST(Lexer, SimpleStatement) {
    Diagnostics d;
    std::vector<Token> t = mkodtest::lexSource("x = 1\n", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(t.size(), size_t(5));
    CHECK_EQ(t[0].type, Tok::Ident);
    CHECK_STR_EQ(t[0].text, "x");
    CHECK_EQ(t[1].type, Tok::Assign);
    CHECK_EQ(t[2].type, Tok::IntLit);
    CHECK_EQ(t[2].intValue, 1LL);
    CHECK_EQ(t[3].type, Tok::Newline);
    CHECK_EQ(t[4].type, Tok::End);
}

MKOD_TEST(Lexer, Keywords) {
    Diagnostics d;
    std::vector<Token> t = mkodtest::lexSource("fn let var const as is and or not\n", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(t[0].type, Tok::KwFn);
    CHECK_EQ(t[1].type, Tok::KwLet);
    CHECK_EQ(t[2].type, Tok::KwVar);
    CHECK_EQ(t[3].type, Tok::KwConst);
    CHECK_EQ(t[4].type, Tok::KwAs);
    CHECK_EQ(t[5].type, Tok::KwIs);
    CHECK_EQ(t[6].type, Tok::KwAnd);
    CHECK_EQ(t[7].type, Tok::KwOr);
    CHECK_EQ(t[8].type, Tok::KwNot);
}

MKOD_TEST(Lexer, NumberLiterals) {
    Diagnostics d;
    std::vector<Token> t = mkodtest::lexSource("0xFF 0b1010 0o17 1_000 1.5 2e3 10u64\n", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(t[0].type, Tok::IntLit);
    CHECK_EQ(t[0].intValue, 255LL);
    CHECK_EQ(t[1].intValue, 10LL);
    CHECK_EQ(t[2].intValue, 15LL);
    CHECK_EQ(t[3].intValue, 1000LL);
    CHECK_EQ(t[4].type, Tok::FloatLit);
    CHECK(t[4].floatValue == 1.5);
    CHECK_EQ(t[5].type, Tok::FloatLit);
    CHECK(t[5].floatValue == 2000.0);
    CHECK_EQ(t[6].type, Tok::IntLit);
    CHECK_EQ(t[6].intValue, 10LL);
    CHECK(t[6].isUnsigned);
}

MKOD_TEST(Lexer, StringAndInterpolation) {
    Diagnostics d;
    std::vector<Token> t = mkodtest::lexSource("\"hi\\n\" \"a={b}\" \"{{x}}\"\n", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(t[0].type, Tok::StringLit);
    CHECK_STR_EQ(t[0].text, "hi\n");
    CHECK(!t[0].hasInterp);
    CHECK_EQ(t[1].type, Tok::StringLit);
    CHECK_STR_EQ(t[1].text, "a={b}");
    CHECK(t[1].hasInterp);
    CHECK_EQ(t[2].type, Tok::StringLit);
    CHECK_STR_EQ(t[2].text, "{x}");
    CHECK(!t[2].hasInterp);
}

MKOD_TEST(Lexer, IndentDedent) {
    Diagnostics d;
    std::vector<Token> t = mkodtest::lexSource("if x:\n    y\nz\n", d);
    CHECK(!d.hasErrors());
    CHECK_STR_EQ(mkodtest::tokensToString(t),
                 "if x : newline indent y newline dedent z newline <end of file>");
    CHECK_EQ(countType(t, Tok::Indent), 1);
    CHECK_EQ(countType(t, Tok::Dedent), 1);
}

MKOD_TEST(Lexer, NestedIndentAndComments) {
    Diagnostics d;
    const std::string src =
        "fn f():\n"
        "    // comment\n"
        "    if x:\n"
        "        y\n"
        "    return 0\n";
    std::vector<Token> t = mkodtest::lexSource(src, d);
    CHECK(!d.hasErrors());
    CHECK_EQ(countType(t, Tok::Indent), 2);
    CHECK_EQ(countType(t, Tok::Dedent), 2);
    CHECK_EQ(t.back().type, Tok::End);
}

MKOD_TEST(Lexer, OperatorsLongestMatch) {
    Diagnostics d;
    std::vector<Token> t = mkodtest::lexSource("a <<= b a == b a -> b a => a::b a..b\n", d);
    CHECK(!d.hasErrors());
    CHECK_STR_EQ(mkodtest::tokensToString(t),
                 "a <<= b a == b a -> b a => a :: b a .. b newline <end of file>");
    CHECK_EQ(t[1].type, Tok::ShlEq);
    CHECK_EQ(t[4].type, Tok::EqEq);
    CHECK_EQ(t[7].type, Tok::Arrow);
}

MKOD_TEST(Lexer, RangeLexemes) {
    Diagnostics d;
    std::vector<Token> t = mkodtest::lexSource("1..10 1..=10\n", d);
    CHECK(!d.hasErrors());
    CHECK_EQ(t[1].type, Tok::Dot);
    CHECK_STR_EQ(t[1].text, "..");
    CHECK_EQ(t[4].type, Tok::Dot);
    CHECK_STR_EQ(t[4].text, "..=");
}

MKOD_TEST(Lexer, UnterminatedStringReportsError) {
    Diagnostics d;
    mkodtest::lexSource("x = \"abc\n", d);
    CHECK(hasDiagCode(d, "MK1003"));
    CHECK(d.hasErrors());
}

MKOD_TEST(Lexer, UnknownCharacterReportsError) {
    Diagnostics d;
    mkodtest::lexSource("x = $\n", d);
    CHECK(hasDiagCode(d, "MK1001"));
}

MKOD_TEST(Lexer, TabIndentationWarns) {
    Diagnostics d;
    mkodtest::lexSource("fn f():\n\treturn 0\n", d);
    CHECK(!d.hasErrors());
    CHECK(hasDiagCode(d, "MK1006"));
}

MKOD_TEST(Lexer, TokenNamesAreStable) {
    CHECK_STR_EQ(std::string(tokName(Tok::KwFn)), "fn");
    CHECK_STR_EQ(std::string(tokName(Tok::KwReturn)), "return");
    CHECK_STR_EQ(std::string(tokName(Tok::Indent)), "indent");
    CHECK_STR_EQ(std::string(tokName(Tok::End)), "end of file");
    CHECK_STR_EQ(std::string(tokName(Tok::Plus)), "'+'");
    Diagnostics d;
    std::vector<Token> t = mkodtest::lexSource("a + b\n", d);
    CHECK(!d.hasErrors());
    CHECK_STR_EQ(mkodtest::tokensToString(t), "a + b newline <end of file>");
}
