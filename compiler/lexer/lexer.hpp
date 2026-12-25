// lexer.hpp - MKOD lexer (MarkK 1.0)
#pragma once

#include "token.hpp"
#include "../diagnostics/diagnostics.hpp"
#include <string>
#include <vector>

namespace mkod {

// Tokenizes a single MKOD source file, producing a flat token stream with
// explicit Newline / Indent / Dedent tokens (indentation-based syntax).
class Lexer {
public:
    Lexer(std::string source, std::string filename, Diagnostics& diags);

    // Runs to completion. Returns the token vector (always terminated by End).
    std::vector<Token> run();

private:
    char peek(int ahead = 0) const;
    char advance();
    bool atEnd() const;
    void emit(Tok type, int line, int col);
    void emitIdentOrKeyword(int line, int col);
    void emitNumber(int line, int col);
    void emitString(int line, int col);
    void emitChar(int line, int col);
    void handleLineStart();
    SourceLoc locAt(int line, int col) const;

    std::string src_;
    std::string file_;
    Diagnostics& diags_;
    size_t pos_ = 0;
    int line_ = 1;
    int col_ = 1;
    std::vector<Token> out_;
    std::vector<int> indentStack_;
    bool atLineStart_ = true;
    bool lineHasToken_ = false;
    int errorCountSeen_ = 0;
};

} // namespace mkod
