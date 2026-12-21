// rt_regex.hpp - internal MKOD runtime helpers for the own regular expression
// engine (MKOD 1.0.2). Shared by rt_p2.cpp (std.regex C ABI) and the tests.
//
// The engine supports: literals, character classes and ranges, \d \w \s \b and
// their negations, anchors ^ $, capturing and non-capturing groups, alternation,
// greedy and lazy quantifiers * + ? {m,n}, and backreferences \1..\9. Matching
// runs on a backtracking VM with an explicit stack (no recursion on the input)
// and a configurable step limit (1 000 000 by default).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mkod_rt {

struct RegexProgram;

// Compiles `pattern`. The returned object is never null; check regexValid().
RegexProgram* regexCompile(const std::string& pattern);
void regexFree(RegexProgram* program);
bool regexValid(const RegexProgram* program);
std::string regexError(const RegexProgram* program);
int regexErrorPos(const RegexProgram* program);
int regexGroupCount(const RegexProgram* program);

struct RegexMatch {
    bool matched = false;
    std::vector<int> groups;  // 2 slots per group (start, end), -1 when unmatched
    size_t end = 0;
};

// Full match: the whole text must be consumed.
bool regexMatchFull(const RegexProgram* program, const std::string& text, RegexMatch& out);
// Leftmost match at or after `from`; returns the start index or -1.
int regexSearch(const RegexProgram* program, const std::string& text, size_t from,
                RegexMatch& out);

int regexFindAll(const RegexProgram* program, const std::string& text,
                 std::vector<std::string>& out);
int regexSplit(const RegexProgram* program, const std::string& text,
               std::vector<std::string>& out);
bool regexReplace(const RegexProgram* program, const std::string& text,
                  const std::string& replacement, bool all, std::string& out);

void regexSetStepLimit(int64_t limit);
void regexResetStepLimit();
int64_t regexStepLimit();
std::string regexLastError();

}  // namespace mkod_rt
