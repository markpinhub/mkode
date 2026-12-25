// token.hpp - MKOD token definitions (MarkK 1.0)
#pragma once

#include <string>
#include <cstdint>

namespace mkod {

enum class Tok {
    End,
    Newline,
    Indent,
    Dedent,

    Ident,
    IntLit,
    FloatLit,
    StringLit,
    CharLit,

    // keywords
    KwImport, KwAs, KwFrom,
    KwFn, KwLet, KwVar, KwConst,
    KwStruct, KwClass, KwEnum, KwInterface, KwImpl,
    KwExtern, KwReturn,
    KwIf, KwElif, KwElse,
    KwWhile, KwFor, KwIn,
    KwMatch, KwCase, KwDefault,
    KwBreak, KwContinue,
    KwTrue, KwFalse, KwNull,
    KwAnd, KwOr, KwNot,
    KwIs, KwVoid, KwPub, KwSelf, KwNew, KwDelete,

    // punctuation / operators
    LParen, RParen, LBracket, RBracket, LBrace, RBrace,
    Comma, Colon, Semicolon, Dot, Arrow, ThinArrow, DoubleColon, Question,
    Assign,           // =
    Plus, Minus, Star, Slash, Percent, Amp, Pipe, Caret, Tilde,
    AmpAmp, PipePipe, Bang,
    EqEq, NotEq, Lt, Le, Gt, Ge,
    Shl, Shr,
    PlusEq, MinusEq, StarEq, SlashEq, PercentEq,
    AmpEq, PipeEq, CaretEq, ShlEq, ShrEq,
    At, Hash
};

struct Token {
    Tok type = Tok::End;
    std::string text;     // lexeme text / identifier / raw string contents
    std::string file;
    int line = 1;
    int column = 1;

    // Literal payloads
    long long intValue = 0;
    unsigned long long uintValue = 0;
    double floatValue = 0.0;
    bool isFloat = false;
    bool isUnsigned = false;
    bool hasInterp = false; // string literal containing {..} templates
};

const char* tokName(Tok t);
bool isKeyword(const std::string& s, Tok& out);

} // namespace mkod
