// lexer.cpp - MKOD lexer implementation (MarkK 1.0)
#include "lexer.hpp"

#include <cctype>
#include <cstdlib>
#include <unordered_map>

namespace mkod {

const char* tokName(Tok t) {
    switch (t) {
        case Tok::End: return "end of file";
        case Tok::Newline: return "newline";
        case Tok::Indent: return "indent";
        case Tok::Dedent: return "dedent";
        case Tok::Ident: return "identifier";
        case Tok::IntLit: return "integer literal";
        case Tok::FloatLit: return "float literal";
        case Tok::StringLit: return "string literal";
        case Tok::CharLit: return "character literal";
        case Tok::KwImport: return "import";
        case Tok::KwAs: return "as";
        case Tok::KwFrom: return "from";
        case Tok::KwFn: return "fn";
        case Tok::KwLet: return "let";
        case Tok::KwVar: return "var";
        case Tok::KwConst: return "const";
        case Tok::KwStruct: return "struct";
        case Tok::KwClass: return "class";
        case Tok::KwEnum: return "enum";
        case Tok::KwInterface: return "interface";
        case Tok::KwImpl: return "impl";
        case Tok::KwExtern: return "extern";
        case Tok::KwReturn: return "return";
        case Tok::KwIf: return "if";
        case Tok::KwElif: return "elif";
        case Tok::KwElse: return "else";
        case Tok::KwWhile: return "while";
        case Tok::KwFor: return "for";
        case Tok::KwIn: return "in";
        case Tok::KwMatch: return "match";
        case Tok::KwCase: return "case";
        case Tok::KwDefault: return "default";
        case Tok::KwBreak: return "break";
        case Tok::KwContinue: return "continue";
        case Tok::KwTrue: return "true";
        case Tok::KwFalse: return "false";
        case Tok::KwNull: return "null";
        case Tok::KwAnd: return "and";
        case Tok::KwOr: return "or";
        case Tok::KwNot: return "not";
        case Tok::KwIs: return "is";
        case Tok::KwVoid: return "void";
        case Tok::KwPub: return "pub";
        case Tok::KwSelf: return "self";
        case Tok::KwNew: return "new";
        case Tok::KwDelete: return "delete";
        case Tok::LParen: return "'('";
        case Tok::RParen: return "')'";
        case Tok::LBracket: return "'['";
        case Tok::RBracket: return "']'";
        case Tok::LBrace: return "'{'";
        case Tok::RBrace: return "'}'";
        case Tok::Comma: return "','";
        case Tok::Colon: return "':'";
        case Tok::Semicolon: return "';'";
        case Tok::Dot: return "'.'";
        case Tok::Arrow: return "'->'";
        case Tok::ThinArrow: return "'=>'";
        case Tok::DoubleColon: return "'::'";
        case Tok::Assign: return "'='";
        case Tok::Plus: return "'+'";
        case Tok::Minus: return "'-'";
        case Tok::Star: return "'*'";
        case Tok::Slash: return "'/'";
        case Tok::Percent: return "'%'";
        case Tok::Amp: return "'&'";
        case Tok::Pipe: return "'|'";
        case Tok::Caret: return "'^'";
        case Tok::Tilde: return "'~'";
        case Tok::AmpAmp: return "'&&'";
        case Tok::PipePipe: return "'||'";
        case Tok::Bang: return "'!'";
        case Tok::EqEq: return "'=='";
        case Tok::NotEq: return "'!='";
        case Tok::Lt: return "'<'";
        case Tok::Le: return "'<='";
        case Tok::Gt: return "'>'";
        case Tok::Ge: return "'>='";
        default: return "token";
    }
}

bool isKeyword(const std::string& s, Tok& out) {
    static const std::unordered_map<std::string, Tok> kw = {
        {"import", Tok::KwImport}, {"as", Tok::KwAs}, {"from", Tok::KwFrom},
        {"fn", Tok::KwFn}, {"let", Tok::KwLet}, {"var", Tok::KwVar}, {"const", Tok::KwConst},
        {"struct", Tok::KwStruct}, {"class", Tok::KwClass}, {"enum", Tok::KwEnum},
        {"interface", Tok::KwInterface}, {"impl", Tok::KwImpl},
        {"extern", Tok::KwExtern}, {"return", Tok::KwReturn},
        {"if", Tok::KwIf}, {"elif", Tok::KwElif}, {"else", Tok::KwElse},
        {"while", Tok::KwWhile}, {"for", Tok::KwFor}, {"in", Tok::KwIn},
        {"match", Tok::KwMatch}, {"case", Tok::KwCase}, {"default", Tok::KwDefault},
        {"break", Tok::KwBreak}, {"continue", Tok::KwContinue},
        {"true", Tok::KwTrue}, {"false", Tok::KwFalse}, {"null", Tok::KwNull},
        {"and", Tok::KwAnd}, {"or", Tok::KwOr}, {"not", Tok::KwNot},
        {"is", Tok::KwIs}, {"void", Tok::KwVoid}, {"pub", Tok::KwPub},
        {"self", Tok::KwSelf}, {"new", Tok::KwNew}, {"delete", Tok::KwDelete},
    };
    auto it = kw.find(s);
    if (it == kw.end()) return false;
    out = it->second;
    return true;
}

bool continuesLine(Tok t) {
    switch (t) {
        case Tok::Plus: case Tok::Minus: case Tok::Star: case Tok::Slash: case Tok::Percent:
        case Tok::Amp: case Tok::Pipe: case Tok::Caret: case Tok::Shl: case Tok::Shr:
        case Tok::AmpAmp: case Tok::PipePipe: case Tok::KwAnd: case Tok::KwOr: case Tok::KwIs:
        case Tok::EqEq: case Tok::NotEq: case Tok::Lt: case Tok::Le: case Tok::Gt: case Tok::Ge:
        case Tok::Assign: case Tok::PlusEq: case Tok::MinusEq: case Tok::StarEq: case Tok::SlashEq:
        case Tok::PercentEq: case Tok::AmpEq: case Tok::PipeEq: case Tok::CaretEq:
        case Tok::ShlEq: case Tok::ShrEq:
        case Tok::Comma: case Tok::Arrow: case Tok::Dot:
            return true;
        // MKOD 1.0.5 stage 4: `?` is now a postfix operator (`value?`), so a
        // line ending with it is a complete statement, not a continuation.
        default:
            return false;
    }
}

Lexer::Lexer(std::string source, std::string filename, Diagnostics& diags)
    : src_(std::move(source)), file_(std::move(filename)), diags_(diags) {
    indentStack_.push_back(0);
}

char Lexer::peek(int ahead) const {
    size_t p = pos_ + static_cast<size_t>(ahead);
    if (p >= src_.size()) return '\0';
    return src_[p];
}

char Lexer::advance() {
    char c = src_[pos_++];
    if (c == '\n') {
        line_++;
        col_ = 1;
    } else {
        col_++;
    }
    return c;
}

bool Lexer::atEnd() const { return pos_ >= src_.size(); }

SourceLoc Lexer::locAt(int line, int col) const { return SourceLoc{file_, line, col}; }

void Lexer::emit(Tok type, int line, int col) {
    Token t;
    t.type = type;
    t.text = tokName(type);
    t.file = file_;
    t.line = line;
    t.column = col;
    out_.push_back(std::move(t));
    lineHasToken_ = true;
}

void Lexer::handleLineStart() {
    int width = 0;
    int startLine = line_;
    bool sawTab = false;
    while (true) {
        char c = peek();
        if (c == ' ') { width++; advance(); }
        else if (c == '\t') { width += 4; sawTab = true; advance(); }
        else break;
    }
    if (sawTab) {
        diags_.warn(locAt(startLine, 1), "MK1006", "Tab character used for indentation; expanded to 4 spaces.");
    }
    // Blank line or line comment only: ignore for indentation purposes.
    if (peek() == '\n' || peek() == '\r' || atEnd()) {
        if (!atEnd()) advance();  // consume newline (\r handled below)
        if (peek() == '\n') advance();
        atLineStart_ = true;
        return;
    }
    if (peek() == '/' && peek(1) == '/') {
        while (!atEnd() && peek() != '\n') advance();
        if (!atEnd()) advance();
        atLineStart_ = true;
        return;
    }
    atLineStart_ = false;
    if (continuation_) {
        // Continuation of the previous line's expression (a newline right after
        // a binary operator): the indentation stack stays untouched so the
        // continuation neither opens nor closes a block.
        return;
    }

    int cur = indentStack_.back();
    if (width > cur) {
        indentStack_.push_back(width);
        emit(Tok::Indent, line_, 1);
    } else if (width < cur) {
        while (indentStack_.size() > 1 && indentStack_.back() > width) {
            indentStack_.pop_back();
            emit(Tok::Dedent, line_, 1);
        }
        if (indentStack_.back() != width) {
            diags_.error(locAt(line_, 1), "MK1002",
                         "Inconsistent indentation: this line does not align with any enclosing block.");
        }
    }
}

void Lexer::emitIdentOrKeyword(int line, int col) {
    size_t start = pos_;
    while (!atEnd()) {
        char c = peek();
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') advance();
        else break;
    }
    std::string text = src_.substr(start, pos_ - start);
    Tok kw;
    Token t;
    t.file = file_;
    t.line = line;
    t.column = col;
    if (isKeyword(text, kw)) {
        t.type = kw;
        t.text = text;
    } else {
        t.type = Tok::Ident;
        t.text = text;
    }
    out_.push_back(std::move(t));
    lineHasToken_ = true;
}

void Lexer::emitNumber(int line, int col) {
    Token t;
    t.file = file_;
    t.line = line;
    t.column = col;
    std::string digits;
    auto readDigits = [&](bool (*pred)(char)) {
        while (!atEnd()) {
            char c = peek();
            if (c == '_') { advance(); continue; }
            if (pred(c)) { digits.push_back(c); advance(); }
            else break;
        }
    };
    auto isHex = [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; };
    auto isBin = [](char c) { return c == '0' || c == '1'; };
    auto isOct = [](char c) { return c >= '0' && c <= '7'; };
    auto isDec = [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; };

    if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
        advance(); advance();
        readDigits(isHex);
        t.type = Tok::IntLit;
        t.uintValue = std::strtoull(digits.c_str(), nullptr, 16);
        t.intValue = static_cast<long long>(t.uintValue);
    } else if (peek() == '0' && (peek(1) == 'b' || peek(1) == 'B')) {
        advance(); advance();
        readDigits(isBin);
        t.type = Tok::IntLit;
        t.uintValue = std::strtoull(digits.c_str(), nullptr, 2);
        t.intValue = static_cast<long long>(t.uintValue);
    } else if (peek() == '0' && (peek(1) == 'o' || peek(1) == 'O')) {
        advance(); advance();
        readDigits(isOct);
        t.type = Tok::IntLit;
        t.uintValue = std::strtoull(digits.c_str(), nullptr, 8);
        t.intValue = static_cast<long long>(t.uintValue);
    } else {
        readDigits(isDec);
        bool isFloat = false;
        if (peek() == '.' && std::isdigit(static_cast<unsigned char>(peek(1)))) {
            isFloat = true;
            digits.push_back('.');
            advance();
            readDigits(isDec);
        }
        if (peek() == 'e' || peek() == 'E') {
            isFloat = true;
            digits.push_back('e');
            advance();
            if (peek() == '+' || peek() == '-') { digits.push_back(peek()); advance(); }
            readDigits(isDec);
        }
        if (isFloat) {
            t.type = Tok::FloatLit;
            t.isFloat = true;
            t.floatValue = std::strtod(digits.c_str(), nullptr);
        } else {
            t.type = Tok::IntLit;
            t.uintValue = std::strtoull(digits.c_str(), nullptr, 10);
            t.intValue = static_cast<long long>(t.uintValue);
        }
    }
    // Optional unsigned suffix (u8/u16/u32/u64) - otherwise ignored.
    if (peek() == 'u' || peek() == 'U') {
        std::string suf;
        while (!atEnd() && (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_')) {
            suf.push_back(peek());
            advance();
        }
        if (!suf.empty() && (suf[0] == 'u' || suf[0] == 'U')) t.isUnsigned = true;
    }
    t.text = t.isFloat ? std::string("float") : std::string("int");
    out_.push_back(std::move(t));
    lineHasToken_ = true;
}

void Lexer::emitString(int line, int col) {
    advance();  // opening quote
    std::string buf;
    bool interp = false;
    while (!atEnd() && peek() != '"') {
        char c = peek();
        if (c == '\n') break;
        if (c == '\\') {
            advance();
            char e = advance();
            switch (e) {
                case 'n': buf.push_back('\n'); break;
                case 't': buf.push_back('\t'); break;
                case 'r': buf.push_back('\r'); break;
                case '\\': buf.push_back('\\'); break;
                case '"': buf.push_back('"'); break;
                case '\'': buf.push_back('\''); break;
                case '0': buf.push_back('\0'); break;
                case 'x': {
                    std::string hex;
                    for (int i = 0; i < 2 && std::isxdigit(static_cast<unsigned char>(peek())); i++)
                        hex.push_back(advance());
                    buf.push_back(static_cast<char>(std::strtol(hex.c_str(), nullptr, 16)));
                    break;
                }
                default: buf.push_back(e); break;
            }
            continue;
        }
        if (c == '{' && peek(1) == '{') {
            // MKOD 1.0.5: `{{` always produces a literal brace. A sentinel keeps
            // it apart from a real interpolation start; the parser turns it back
            // into '{' (so "a{{3}}" is the regex a{3} and "{x}{{y}}" interpolates
            // only x).
            buf.push_back('\x01');
            advance(); advance();
            continue;
        }
        if (c == '}' && peek(1) == '}') {
            buf.push_back('\x02');
            advance(); advance();
            continue;
        }
        if (c == '{') { interp = true; buf.push_back('{'); advance(); continue; }
        buf.push_back(c);
        advance();
    }
    if (atEnd() || peek() != '"') {
        diags_.error(locAt(line, col), "MK1003", "Unterminated string literal.");
    } else {
        advance();  // closing quote
    }
    Token t;
    t.type = Tok::StringLit;
    if (!interp) {
        // No interpolation in this literal: the sentinels are plain braces again,
        // so the token text is exactly what the source meant ("{{x}}" -> "{x}").
        for (char& ch : buf) {
            if (ch == '\x01') ch = '{';
            else if (ch == '\x02') ch = '}';
        }
    }
    t.text = buf;
    t.file = file_;
    t.line = line;
    t.column = col;
    t.hasInterp = interp;
    out_.push_back(std::move(t));
    lineHasToken_ = true;
}

void Lexer::emitChar(int line, int col) {
    advance();  // opening quote
    int value = 0;
    int count = 0;
    while (!atEnd() && peek() != '\'' && peek() != '\n') {
        char c = peek();
        if (c == '\\') {
            advance();
            char e = advance();
            switch (e) {
                case 'n': value = '\n'; break;
                case 't': value = '\t'; break;
                case 'r': value = '\r'; break;
                case '\\': value = '\\'; break;
                case '\'': value = '\''; break;
                case '0': value = '\0'; break;
                default: value = e; break;
            }
            count++;
            continue;
        }
        value = static_cast<unsigned char>(c);
        advance();
        count++;
    }
    if (atEnd() || peek() != '\'') {
        diags_.error(locAt(line, col), "MK1004", "Unterminated character literal.");
    } else {
        advance();
    }
    if (count != 1) {
        diags_.error(locAt(line, col), "MK1005", "Character literal must contain exactly one character.");
    }
    Token t;
    t.type = Tok::CharLit;
    t.intValue = value;
    t.text = std::string(1, static_cast<char>(value));
    t.file = file_;
    t.line = line;
    t.column = col;
    out_.push_back(std::move(t));
    lineHasToken_ = true;
}

std::vector<Token> Lexer::run() {
    // Skip a UTF-8 byte order mark: MKOD sources are UTF-8 and editors such as
    // Windows PowerShell add a BOM when they rewrite a file.
    if (src_.size() >= 3 && static_cast<unsigned char>(src_[0]) == 0xEF &&
        static_cast<unsigned char>(src_[1]) == 0xBB &&
        static_cast<unsigned char>(src_[2]) == 0xBF) {
        pos_ = 3;
    }
    int parenDepth = 0;
    while (!atEnd()) {
        if (atLineStart_ && parenDepth == 0) {
            handleLineStart();
            continue;
        }
        char c = peek();
        if (c == '\r') { advance(); continue; }
        if (c == '\n') {
            int l = line_, cl = col_;
            advance();
            if (parenDepth == 0) {
                // MKOD 1.0.5: a line that ends with a binary operator, '=',
                // ',', '?' or '->' continues on the next line (the indentation
                // of the continuation line is ignored).
                if (lineHasToken_ && !out_.empty() && continuesLine(out_.back().type)) {
                    continuation_ = true;
                } else if (lineHasToken_) {
                    emit(Tok::Newline, l, cl);
                    continuation_ = false;
                }
                lineHasToken_ = false;
                atLineStart_ = true;
            }
            continue;
        }
        if (c == ' ' || c == '\t') { advance(); continue; }
        if (c == '/' && peek(1) == '/') {
            while (!atEnd() && peek() != '\n') advance();
            continue;
        }
        if (c == '/' && peek(1) == '*') {
            advance(); advance();
            while (!atEnd() && !(peek() == '*' && peek(1) == '/')) {
                if (peek() == '\n') { advance(); lineHasToken_ = false; atLineStart_ = true; }
                else advance();
            }
            if (!atEnd()) { advance(); advance(); }
            continue;
        }
        int l = line_, cl = col_;
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            emitIdentOrKeyword(l, cl);
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c))) {
            emitNumber(l, cl);
            continue;
        }
        if (c == '"') { emitString(l, cl); continue; }
        if (c == '\'') { emitChar(l, cl); continue; }

        char c2 = peek(1);
        Tok type = Tok::End;
        int len = 1;
        switch (c) {
            case '(': type = Tok::LParen; parenDepth++; break;
            case ')': type = Tok::RParen; if (parenDepth > 0) parenDepth--; break;
            case '[': type = Tok::LBracket; parenDepth++; break;
            case ']': type = Tok::RBracket; if (parenDepth > 0) parenDepth--; break;
            case '{': type = Tok::LBrace; break;
            case '}': type = Tok::RBrace; break;
            case ',': type = Tok::Comma; break;
            case ';': type = Tok::Semicolon; break;
            case '?': type = Tok::Question; break;
            case '@': type = Tok::At; break;
            case '~': type = Tok::Tilde; break;
            case ':': if (c2 == ':') { type = Tok::DoubleColon; len = 2; } else type = Tok::Colon; break;
            case '.':
                // '..' (inclusive range), '..=' (exclusive range) and '...'
                // (variadic marker) are lexed as a single Dot token carrying
                // their text; the parser inspects the text.
                if (c2 == '.') {
                    if (peek(2) == '=') len = 3;      // '..='
                    else if (peek(2) == '.') len = 3; // '...'
                    else len = 2;                     // '..'
                }
                type = Tok::Dot;
                break;
            case '=':
                if (c2 == '=') { type = Tok::EqEq; len = 2; }
                else if (c2 == '>') { type = Tok::ThinArrow; len = 2; }
                else type = Tok::Assign;
                break;
            case '!':
                if (c2 == '=') { type = Tok::NotEq; len = 2; } else type = Tok::Bang;
                break;
            case '<':
                if (c2 == '=') { type = Tok::Le; len = 2; }
                else if (c2 == '<') {
                    if (peek(2) == '=') { type = Tok::ShlEq; len = 3; }
                    else { type = Tok::Shl; len = 2; }
                } else type = Tok::Lt;
                break;
            case '>':
                if (c2 == '=') { type = Tok::Ge; len = 2; }
                else if (c2 == '>') {
                    if (peek(2) == '=') { type = Tok::ShrEq; len = 3; }
                    else { type = Tok::Shr; len = 2; }
                } else type = Tok::Gt;
                break;
            case '+': if (c2 == '=') { type = Tok::PlusEq; len = 2; } else type = Tok::Plus; break;
            case '-':
                if (c2 == '=') { type = Tok::MinusEq; len = 2; }
                else if (c2 == '>') { type = Tok::Arrow; len = 2; }
                else type = Tok::Minus;
                break;
            case '*': if (c2 == '=') { type = Tok::StarEq; len = 2; } else type = Tok::Star; break;
            case '/': if (c2 == '=') { type = Tok::SlashEq; len = 2; } else type = Tok::Slash; break;
            case '%': if (c2 == '=') { type = Tok::PercentEq; len = 2; } else type = Tok::Percent; break;
            case '&':
                if (c2 == '&') { type = Tok::AmpAmp; len = 2; }
                else if (c2 == '=') { type = Tok::AmpEq; len = 2; }
                else type = Tok::Amp;
                break;
            case '|':
                if (c2 == '|') { type = Tok::PipePipe; len = 2; }
                else if (c2 == '=') { type = Tok::PipeEq; len = 2; }
                else type = Tok::Pipe;
                break;
            case '^': if (c2 == '=') { type = Tok::CaretEq; len = 2; } else type = Tok::Caret; break;
            default: break;
        }
        if (type == Tok::End) {
            diags_.error(locAt(l, cl), "MK1001",
                         std::string("Unexpected character '") + c + "' in source.");
            advance();
            continue;
        }
        Token t;
        t.type = type;
        t.text = src_.substr(pos_, static_cast<size_t>(len));
        t.file = file_;
        t.line = l;
        t.column = cl;
        out_.push_back(std::move(t));
        lineHasToken_ = true;
        for (int i = 0; i < len; i++) advance();
    }

    if (lineHasToken_) emit(Tok::Newline, line_, col_);
    while (indentStack_.size() > 1) {
        indentStack_.pop_back();
        emit(Tok::Dedent, line_, col_);
    }
    Token endT;
    endT.type = Tok::End;
    endT.file = file_;
    endT.line = line_;
    endT.column = col_;
    out_.push_back(std::move(endT));
    return out_;
}

} // namespace mkod
