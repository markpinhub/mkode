// test_common.hpp - tiny self-contained test harness for MKOD unit tests.
#pragma once

#include "lexer/lexer.hpp"
#include "lexer/token.hpp"
#include "parser/parser.hpp"
#include "ast/ast.hpp"
#include "diagnostics/diagnostics.hpp"
#include "modules/program.hpp"
#include "sema/sema.hpp"
#include "codegen/codegen.hpp"

#include <chrono>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace mkodtest {

using namespace mkod;

struct TestCase {
    std::string suite;
    std::string name;
    std::function<void()> fn;
};

struct Registry {
    std::vector<TestCase> cases;
    int failures = 0;
    int checks = 0;
    std::string current;
};

inline Registry& registry() {
    static Registry r;
    return r;
}

inline void registerTest(const std::string& suite, const std::string& name,
                         std::function<void()> fn) {
    registry().cases.push_back(TestCase{suite, name, std::move(fn)});
}

inline void fail(const char* file, int line, const std::string& message) {
    Registry& r = registry();
    ++r.failures;
    std::cerr << "  FAIL " << r.current << "\n"
              << "    at " << file << ":" << line << "\n"
              << "    " << message << "\n";
}

inline int runAll() {
    Registry& r = registry();
    std::string lastSuite;
    std::cout << "running " << r.cases.size() << " test(s)\n";
    for (const TestCase& c : r.cases) {
        if (c.suite != lastSuite) {
            std::cout << "[" << c.suite << "]\n";
            lastSuite = c.suite;
        }
        r.current = c.suite + "." + c.name;
        int before = r.failures;
        auto start = std::chrono::steady_clock::now();
        try {
            c.fn();
        } catch (const std::exception& e) {
            fail("<test>", 0, std::string("unexpected exception: ") + e.what());
        } catch (...) {
            fail("<test>", 0, "unexpected exception");
        }
        long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count();
        std::cout << (r.failures == before ? "  ok   " : "  FAIL ") << c.name;
        if (ms >= 1) std::cout << "  [" << ms << " ms]";
        std::cout << "\n"
                  << std::flush;
    }
    std::cout << (r.failures == 0 ? "all tests passed" : "TESTS FAILED") << " ("
              << r.checks << " checks, " << r.failures << " failures)\n";
    return r.failures == 0 ? 0 : 1;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
inline std::vector<Token> lexSource(const std::string& src, Diagnostics& diags,
                                    const std::string& file = "test.mkod") {
    Lexer lexer(src, file, diags);
    return lexer.run();
}

inline Module parseSource(const std::string& src, Diagnostics& diags,
                          const std::string& moduleName = "test") {
    std::vector<Token> toks = lexSource(src, diags);
    Parser parser(std::move(toks), moduleName, diags);
    return parser.parseModule();
}

inline std::string tokensToString(const std::vector<Token>& toks) {
    std::ostringstream ss;
    for (size_t i = 0; i < toks.size(); ++i) {
        if (i) ss << " ";
        if (toks[i].text.empty()) ss << "<" << tokName(toks[i].type) << ">";
        else ss << toks[i].text;
    }
    return ss.str();
}

// Wraps a single module into a Program so it can be analysed.
inline Program programFrom(Module&& mod) {
    Program program;
    program.modules.push_back(std::make_unique<Module>(std::move(mod)));
    program.root = program.modules.front().get();
    return program;
}

// Lexes, parses and type-checks a single-module source string.
inline SemaResult analyzeSource(const std::string& src, Diagnostics& diags,
                                const std::string& moduleName = "test") {
    Module mod = parseSource(src, diags, moduleName);
    Program program = programFrom(std::move(mod));
    return analyzeProgram(program, diags, SemaOptions{});
}

inline bool hasDiag(const Diagnostics& diags, const std::string& code) {
    for (const Diagnostic& item : diags.all()) {
        if (item.code == code) return true;
    }
    return false;
}

inline bool hasErrorMessage(const Diagnostics& diags, const std::string& needle) {
    for (const Diagnostic& item : diags.all()) {
        if (item.message.find(needle) != std::string::npos) return true;
    }
    return false;
}

}  // namespace mkodtest

// ---------------------------------------------------------------------------
// Assertion macros
// ---------------------------------------------------------------------------
#define MKOD_TEST(suite, name)                                                          \
    static void suite##_##name##_impl();                                                \
    namespace {                                                                         \
    struct suite##_##name##_registrar {                                                 \
        suite##_##name##_registrar() {                                                  \
            ::mkodtest::registerTest(#suite, #name, suite##_##name##_impl);             \
        }                                                                               \
    } suite##_##name##_registrar_instance;                                              \
    }                                                                                   \
    static void suite##_##name##_impl()

#define CHECK(cond)                                                                     \
    do {                                                                                \
        ++::mkodtest::registry().checks;                                                \
        if (!(cond)) ::mkodtest::fail(__FILE__, __LINE__, "CHECK failed: " #cond);      \
    } while (0)

#define CHECK_EQ(actual, expected)                                                      \
    do {                                                                                \
        ++::mkodtest::registry().checks;                                                \
        auto _a = (actual);                                                             \
        auto _e = (expected);                                                           \
        if (!(_a == _e)) {                                                              \
            ::mkodtest::fail(__FILE__, __LINE__, "CHECK_EQ failed: " #actual            \
                                                 " == " #expected);                     \
        }                                                                               \
    } while (0)

#define CHECK_STR_EQ(actual, expected)                                                  \
    do {                                                                                \
        ++::mkodtest::registry().checks;                                                \
        std::string _a = (actual);                                                      \
        std::string _e = (expected);                                                    \
        if (_a != _e) {                                                                 \
            ::mkodtest::fail(__FILE__, __LINE__,                                        \
                             std::string("CHECK_STR_EQ failed\n      actual:   [") +    \
                                 _a + "]\n      expected: [" + _e + "]");               \
        }                                                                               \
    } while (0)

#define CHECK_CONTAINS(haystack, needle)                                                \
    do {                                                                                \
        ++::mkodtest::registry().checks;                                                \
        std::string _h = (haystack);                                                    \
        std::string _n = (needle);                                                      \
        if (_h.find(_n) == std::string::npos)                                           \
            ::mkodtest::fail(__FILE__, __LINE__,                                        \
                             std::string("CHECK_CONTAINS failed\n      haystack: [") +  \
                                 _h + "]\n      needle:   [" + _n + "]");               \
    } while (0)
