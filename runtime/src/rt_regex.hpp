// rt_regex.hpp - internal MKOD runtime helpers for the own regular expression
// engine (introduced in MKOD 1.0.2, extended in 1.0.3). Shared by rt_p2.cpp
// (the std.regex C ABI) and the tests.
//
// Supported syntax: literals, character classes and ranges, \d \w \s \b and
// their negations, anchors ^ $, \A and \z/\Z (both end-of-text; \Z does not
// look past a trailing newline), capturing and non-capturing groups,
// named groups (?<name>...) and (?P<name>...), alternation, greedy and lazy
// quantifiers * + ? {m,n}, backreferences \1..\99 and \k<name>, lookahead
// (?=...) (?!...), lookbehind (?<=...) (?<!...), inline and scoped flags
// (?imsxu) and (?imsxu:...), \xHH, \uHHHH, \u{...}, \Q...\E, POSIX classes
// ([[:alpha:]] ...), and simplified \p{...} / \P{...} properties.
//
// Matching runs on a backtracking VM with an explicit stack (no recursion on
// the input) and a configurable step limit (1 000 000 by default).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mkod_rt {

struct RegexProgram;

// Compiles `pattern`. The returned object is never null; check regexValid().
RegexProgram* regexCompile(const std::string& pattern);
// Compiles `pattern` with flags: 'i' ignore case, 'm' ^/$ match at line breaks,
// 's' dot matches newline, 'x' extended (ignore whitespace and # comments),
// 'u' UTF-8 mode ('\p{...}' and non-ASCII classes match whole code points).
// 'g' is accepted and ignored. Unknown flags fail compilation (regexError()).
RegexProgram* regexCompileEx(const std::string& pattern, const std::string& flags);
void regexFree(RegexProgram* program);
bool regexValid(const RegexProgram* program);
std::string regexError(const RegexProgram* program);
int regexErrorPos(const RegexProgram* program);
int regexGroupCount(const RegexProgram* program);
// Named groups: 1-based number for `name` (-1 when unknown), the name of
// `group` ("" when unnamed), every group name, and whether a flag is set.
int regexGroupIndex(const RegexProgram* program, const std::string& name);
std::string regexGroupName(const RegexProgram* program, int group);
std::vector<std::string> regexGroupNames(const RegexProgram* program);
bool regexHasFlag(const RegexProgram* program, char flag);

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
