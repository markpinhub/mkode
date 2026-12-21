// parser.cpp - MKOD recursive-descent parser (MarkK 1.0)
#include "parser.hpp"

#include "../lexer/lexer.hpp"

#include <cctype>
#include <unordered_set>

namespace mkod {

Parser::Parser(std::vector<Token> tokens, std::string moduleName, Diagnostics& diags)
    : toks_(std::move(tokens)), moduleName_(std::move(moduleName)), diags_(diags) {}

const Token& Parser::cur() const { return toks_[pos_]; }
const Token& Parser::peek(int n) const {
    size_t p = pos_ + static_cast<size_t>(n);
    if (p >= toks_.size()) return toks_.back();
    return toks_[p];
}
bool Parser::at(Tok t) const { return cur().type == t; }
bool Parser::checkDotDot() const {
    return cur().type == Tok::Dot && (cur().text == ".." || cur().text == "..=");
}
const Token& Parser::advance() {
    const Token& t = toks_[pos_];
    if (pos_ + 1 < toks_.size()) pos_++;
    return t;
}
bool Parser::accept(Tok t) {
    if (at(t)) { advance(); return true; }
    return false;
}
bool Parser::expect(Tok t, const char* what) {
    if (at(t)) { advance(); return true; }
    error(cur(), "MK2001",
          std::string("Expected ") + what + " but found '" +
              (cur().text.empty() ? tokName(cur().type) : cur().text) + "'.");
    return false;
}
void Parser::error(const Token& tok, const std::string& code, const std::string& msg,
                   const std::string& hint) {
    diags_.error(SourceLoc{tok.file, tok.line, tok.column}, code, msg, hint);
}
void Parser::collectNewlines() {
    while (at(Tok::Newline)) advance();
}
bool Parser::expectNewline() {
    if (at(Tok::Newline)) { collectNewlines(); return true; }
    if (at(Tok::End) || at(Tok::Dedent)) return true;
    error(cur(), "MK2002", "Expected end of statement (newline).");
    return false;
}
void Parser::skipToStatementEnd() {
    int guard = 0;
    while (!at(Tok::End) && !at(Tok::Dedent) && !at(Tok::Newline)) {
        advance();
        if (++guard > 100000) break;
    }
    collectNewlines();
}

Module Parser::parseModule() {
    Module mod;
    mod.name = moduleName_;
    mod.file = toks_.empty() ? std::string() : toks_.front().file;
    mod_ = &mod;
    collectNewlines();
    int guard = 0;
    while (!at(Tok::End)) {
        size_t before = pos_;
        bool ok = parseTopLevel();
        if (!ok) skipToStatementEnd();
        collectNewlines();
        // Error recovery must always make progress: if a top-level construct
        // could not be parsed and no token was consumed (e.g. the stream sits
        // on a stray 'dedent'), consume one token so the loop cannot spin.
        if (pos_ == before && !at(Tok::End)) {
            advance();
            collectNewlines();
        }
        if (++guard > 2000000) break;
    }
    return mod;
}

bool Parser::parseTopLevel() {
    const Token& t = cur();
    bool isPub = false;
    if (at(Tok::KwPub)) { isPub = true; advance(); }
    switch (cur().type) {
        case Tok::KwImport: parseImport(); return true;
        case Tok::KwExtern: parseExtern(); return true;
        case Tok::KwStruct: {
            auto sd = parseStruct(false);
            if (sd) sd->isPub = isPub;
            return true;
        }
        case Tok::KwClass: {
            auto sd = parseStruct(true);
            if (sd) sd->isPub = isPub;
            return true;
        }
        case Tok::KwEnum: {
            auto ed = parseEnum();
            if (ed) ed->isPub = isPub;
            return true;
        }
        case Tok::KwFn:
            parseFnTopLevel();
            if (!mod_->funcs.empty()) mod_->funcs.back()->isPub = isPub;
            return true;
        case Tok::KwConst: parseGlobal(true, false, isPub); expectNewline(); return true;
        case Tok::KwVar: parseGlobal(false, true, isPub); expectNewline(); return true;
        case Tok::KwLet: parseGlobal(false, false, isPub); expectNewline(); return true;
        case Tok::KwInterface:
            error(cur(), "MK2011", "Interfaces are not part of MKOD 1.0 (planned for a future version).");
            return false;
        case Tok::KwImpl:
            error(cur(), "MK2011", "'impl' blocks are not part of MKOD 1.0.");
            return false;
        default:
            error(t, "MK2003",
                  std::string("Unexpected token '") +
                      (t.text.empty() ? tokName(t.type) : t.text) +
                      "' at top level; expected a declaration (import, fn, struct, enum, const, var, extern).");
            return false;
    }
}

void Parser::parseImport() {
    const Token& kw = cur();
    advance();  // import
    ImportDecl imp;
    imp.loc = SourceLoc{kw.file, kw.line, kw.column};
    imp.path = parsePath();
    if (imp.path.empty()) {
        error(cur(), "MK2004", "Expected a module path after 'import'.");
        return;
    }
    if (accept(Tok::KwAs)) {
        if (at(Tok::Ident)) imp.alias = advance().text;
        else error(cur(), "MK2005", "Expected alias name after 'as'.");
    }
    mod_->imports.push_back(std::move(imp));
    expectNewline();
}

std::vector<std::string> Parser::parsePath() {
    std::vector<std::string> path;
    if (!at(Tok::Ident)) return path;
    path.push_back(advance().text);
    while (at(Tok::Dot) && peek(1).type == Tok::Ident) {
        advance();  // dot
        path.push_back(advance().text);
    }
    return path;
}

void Parser::parseExtern() {
    const Token& kw = cur();
    advance();  // extern
    ExternBlock block;
    block.loc = SourceLoc{kw.file, kw.line, kw.column};
    if (!at(Tok::StringLit)) {
        error(cur(), "MK2006", "Expected ABI string (\"C\" or \"C++\") after 'extern'.");
        return;
    }
    block.abi = advance().text;
    // New in 1.0.1: `extern "<dll>":` declares functions imported from a
    // specific DLL without C headers (for example `extern "kernel32.dll":`).
    // It is additive: the historical `extern "C": include ... link ...` form
    // keeps working unchanged.
    if (block.abi != "C" && block.abi != "C++" && block.abi != "c" && block.abi != "c++") {
        std::string library = block.abi;
        if (library.size() > 4) {
            std::string tail = library.substr(library.size() - 4);
            for (char& c : tail) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (tail == ".dll") library = library.substr(0, library.size() - 4);
        }
        if (!library.empty()) block.libraries.push_back(library);
    }
    if (at(Tok::Colon)) advance();
    else { error(cur(), "MK2007", "Expected ':' after extern ABI string."); return; }
    if (at(Tok::Newline)) {
        collectNewlines();
        if (!expect(Tok::Indent, "an indented extern block")) return;
        while (!at(Tok::Dedent) && !at(Tok::End)) {
            if (at(Tok::Ident) && cur().text == "include") {
                advance();
                if (at(Tok::StringLit)) block.header = advance().text;
                else error(cur(), "MK2008", "Expected header name string after 'include'.");
                expectNewline();
                continue;
            }
            if (at(Tok::Ident) && cur().text == "link") {
                advance();
                while (at(Tok::StringLit)) block.libraries.push_back(advance().text);
                expectNewline();
                continue;
            }
            if (at(Tok::KwFn)) {
                auto f = parseFn(false);
                if (f) {
                    f->isExtern = true;
                    f->externName = f->name;
                    f->externAbi = block.abi;
                    // Foreign declarations are the module's ABI surface: they are
                    // visible to importers, like any other `pub` declaration.
                    f->isPub = true;
                    block.funcs.push_back(f);
                }
                continue;
            }
            error(cur(), "MK2009", "Expected 'fn', 'include' or 'link' inside extern block.");
            skipToStatementEnd();
        }
        expect(Tok::Dedent, "end of extern block");
    } else {
        error(cur(), "MK2010", "An extern block must be followed by an indented block of declarations.");
        skipToStatementEnd();
        return;
    }
    mod_->externs.push_back(std::make_shared<ExternBlock>(std::move(block)));
}

void Parser::parseFnTopLevel() {
    auto f = parseFn(false);
    if (f) mod_->funcs.push_back(std::move(f));
}

FuncDeclPtr Parser::parseFn(bool isMethod) {
    const Token& kw = cur();
    if (!expect(Tok::KwFn, "'fn'")) return nullptr;
    auto fn = std::make_shared<FuncDecl>();
    fn->loc = SourceLoc{kw.file, kw.line, kw.column};
    fn->isMethod = isMethod;
    if (!at(Tok::Ident)) {
        error(cur(), "MK2012", "Expected function name after 'fn'.");
        skipToStatementEnd();
        return nullptr;
    }
    fn->name = advance().text;
    if (!expect(Tok::LParen, "'('")) { skipToStatementEnd(); return nullptr; }
    if (!at(Tok::RParen)) {
        while (true) {
            Param p;
            if (at(Tok::Dot) && cur().text == "...") {
                // Variadic tail of an extern "C" declaration: fn printf(fmt: ptr u8, ...)
                advance();
                fn->variadic = true;
                break;
            }
            if (at(Tok::KwSelf)) {
                advance();
                p.name = "self";
            } else if (at(Tok::Ident)) {
                p.name = advance().text;
                if (!expect(Tok::Colon, "':' in parameter")) { skipToStatementEnd(); return nullptr; }
                p.type = parseType();
            } else {
                error(cur(), "MK2013", "Expected parameter name in function declaration.");
                skipToStatementEnd();
                return nullptr;
            }
            fn->params.push_back(std::move(p));
            if (accept(Tok::Comma)) continue;
            break;
        }
    }
    expect(Tok::RParen, "')'");
    if (accept(Tok::Arrow)) {
        fn->retType = parseType();
    }
    if (at(Tok::Colon)) {
        advance();  // ':'
        fn->body = parseBlock();
        return fn;
    }
    // A declaration without a body (extern / interface style function).
    if (at(Tok::Newline) || at(Tok::Dedent) || at(Tok::End)) {
        fn->body = nullptr;
        expectNewline();
        return fn;
    }
    error(cur(), "MK2014", "Expected ':' before function body.");
    skipToStatementEnd();
    return nullptr;
}

StructDeclPtr Parser::parseStruct(bool isClass) {
    const Token& kw = cur();
    advance();  // struct / class
    auto sd = std::make_shared<StructDecl>();
    sd->loc = SourceLoc{kw.file, kw.line, kw.column};
    sd->isClass = isClass;
    if (!at(Tok::Ident)) {
        error(cur(), "MK2015", std::string("Expected ") + (isClass ? "class" : "struct") + " name.");
        skipToStatementEnd();
        return nullptr;
    }
    sd->name = advance().text;
    if (!expect(Tok::Colon, "':' after type name")) { skipToStatementEnd(); return nullptr; }
    if (at(Tok::Newline)) {
        collectNewlines();
        if (!expect(Tok::Indent, "an indented type body")) return sd;
        while (!at(Tok::Dedent) && !at(Tok::End)) {
            bool pub = accept(Tok::KwPub);
            if (at(Tok::KwFn)) {
                auto m = parseFn(true);
                if (m) { m->ownerType = sd->name; m->isPub = pub; sd->methods.push_back(std::move(m)); }
                continue;
            }
            if (at(Tok::Ident)) {
                FieldDecl f;
                f.name = advance().text;
                f.isPub = pub;
                if (!expect(Tok::Colon, "':' after field name")) { skipToStatementEnd(); continue; }
                f.type = parseType();
                sd->fields.push_back(std::move(f));
                expectNewline();
                continue;
            }
            error(cur(), "MK2016", "Expected a field or method inside type body.");
            skipToStatementEnd();
        }
        expect(Tok::Dedent, "end of type body");
    } else {
        error(cur(), "MK2017", "A type body must be indented on the following lines.");
        skipToStatementEnd();
    }
    mod_->structs.push_back(sd);
    return sd;
}

EnumDeclPtr Parser::parseEnum() {
    const Token& kw = cur();
    advance();  // enum
    auto ed = std::make_shared<EnumDecl>();
    ed->loc = SourceLoc{kw.file, kw.line, kw.column};
    if (!at(Tok::Ident)) {
        error(cur(), "MK2018", "Expected enum name.");
        skipToStatementEnd();
        return nullptr;
    }
    ed->name = advance().text;
    if (!expect(Tok::Colon, "':' after enum name")) { skipToStatementEnd(); return nullptr; }
    if (at(Tok::Ident) || at(Tok::KwVoid)) ed->baseType = parseType();
    if (at(Tok::Newline)) {
        collectNewlines();
        if (!expect(Tok::Indent, "indented enum variants")) return ed;
        while (!at(Tok::Dedent) && !at(Tok::End)) {
            if (at(Tok::Ident)) {
                EnumVariantDecl v;
                v.name = advance().text;
                if (accept(Tok::Assign)) v.value = parseExpression();
                ed->variants.push_back(std::move(v));
                expectNewline();
                continue;
            }
            error(cur(), "MK2019", "Expected an enum variant name.");
            skipToStatementEnd();
        }
        expect(Tok::Dedent, "end of enum body");
    } else {
        error(cur(), "MK2020", "Enum variants must be indented on following lines.");
        skipToStatementEnd();
    }
    mod_->enums.push_back(ed);
    return ed;
}

std::shared_ptr<GlobalDecl> Parser::parseGlobal(bool isConst, bool isVar, bool isPub) {
    const Token& kw = cur();
    advance();
    auto g = std::make_shared<GlobalDecl>();
    g->loc = SourceLoc{kw.file, kw.line, kw.column};
    g->isConst = isConst;
    g->isVar = isVar;
    g->isPub = isPub;
    if (!at(Tok::Ident)) {
        error(cur(), "MK2021", "Expected variable name.");
        return g;
    }
    g->name = advance().text;
    if (accept(Tok::Colon)) g->type = parseType();
    if (accept(Tok::Assign)) g->init = parseExpression();
    else if (!isVar) {
        error(cur(), "MK2022", "A constant must be initialised.");
    }
    mod_->globals.push_back(g);
    return g;
}

TypeExprPtr Parser::parseType() {
    if (at(Tok::Ident) && cur().text == "ptr") {
        const Token& t = cur();
        advance();
        auto p = std::make_shared<PointerTypeExpr>();
        p->loc = SourceLoc{t.file, t.line, t.column};
        // `ptr` with no element type is the opaque `void*` handle type used for
        // Windows / Vulkan / Direct3D handles. It is written bare: `ptr`.
        if (at(Tok::Ident) || at(Tok::LBracket) || at(Tok::KwVoid) || at(Tok::KwFn)) {
            p->inner = parseType();
        }
        return p;
    }
    if (at(Tok::Ident) && cur().text == "ref") {
        const Token& t = cur();
        advance();
        auto r = std::make_shared<ReferenceTypeExpr>();
        r->loc = SourceLoc{t.file, t.line, t.column};
        r->inner = parseType();
        return r;
    }
    if (at(Tok::KwFn)) {
        // fn(a: i32, b: str) -> bool
        const Token& t = cur();
        advance();
        auto f = std::make_shared<FnTypeExpr>();
        f->loc = SourceLoc{t.file, t.line, t.column};
        if (!expect(Tok::LParen, "'(' in function type")) return f;
        if (!at(Tok::RParen)) {
            while (true) {
                // Optional parameter name: `fn(x: i32) -> i32` / `fn(i32) -> i32`.
                if (at(Tok::Ident) && peek(1).type == Tok::Colon) {
                    advance();  // parameter name
                    advance();  // ':'
                }
                f->params.push_back(parseType());
                if (accept(Tok::Comma)) continue;
                break;
            }
        }
        expect(Tok::RParen, "')' in function type");
        if (accept(Tok::Arrow)) f->ret = parseType();
        return f;
    }
    if (at(Tok::LBracket)) {
        const Token& t = cur();
        advance();
        auto a = std::make_shared<ArrayTypeExpr>();
        a->loc = SourceLoc{t.file, t.line, t.column};
        a->elem = parseType();
        if (accept(Tok::Semicolon)) a->size = parseExpression();
        expect(Tok::RBracket, "']' in array type");
        return a;
    }
    auto n = std::make_shared<NamedTypeExpr>();
    n->loc = SourceLoc{cur().file, cur().line, cur().column};
    if (at(Tok::KwVoid)) { advance(); n->path.push_back("void"); return n; }
    n->path = parsePath();
    if (n->path.empty()) error(cur(), "MK2023", "Expected a type name.");
    return n;
}

// ---------------------------------------------------------------------------
// Statements
// ---------------------------------------------------------------------------

BlockPtr Parser::parseBlock() {
    auto blk = std::make_shared<Block>();
    blk->loc = SourceLoc{cur().file, cur().line, cur().column};
    if (at(Tok::Newline)) {
        collectNewlines();
        if (!expect(Tok::Indent, "an indented block")) return blk;
        while (!at(Tok::Dedent) && !at(Tok::End)) {
            auto s = parseStatement();
            if (s) blk->stmts.push_back(std::move(s));
            else skipToStatementEnd();
            collectNewlines();
        }
        expect(Tok::Dedent, "end of block");
    } else if (!at(Tok::Dedent) && !at(Tok::End)) {
        // inline single-statement block:  if x: return 0
        auto s = parseStatement();
        if (s) blk->stmts.push_back(std::move(s));
    }
    return blk;
}

StmtPtr Parser::parseStatement() {
    const Token& t = cur();
    switch (t.type) {
        case Tok::KwLet: return parseLet(false, false, true);
        case Tok::KwVar: return parseLet(true, false, true);
        case Tok::KwConst: return parseLet(false, true, true);
        case Tok::KwIf: return parseIf();
        case Tok::KwWhile: return parseWhile();
        case Tok::KwFor: return parseFor();
        case Tok::KwMatch: return parseMatch();
        case Tok::KwReturn: return parseReturn();
        case Tok::KwBreak: {
            advance();
            auto s = std::make_shared<BreakStmt>();
            s->loc = SourceLoc{t.file, t.line, t.column};
            if (loopDepth_ == 0)
                diags_.error(s->loc, "MK3001", "'break' used outside of a loop.",
                             "break is only valid inside while/for.");
            expectNewline();
            return s;
        }
        case Tok::KwContinue: {
            advance();
            auto s = std::make_shared<ContinueStmt>();
            s->loc = SourceLoc{t.file, t.line, t.column};
            if (loopDepth_ == 0)
                diags_.error(s->loc, "MK3002", "'continue' used outside of a loop.",
                             "continue is only valid inside while/for.");
            expectNewline();
            return s;
        }
        default:
            return parseSimpleStatement(true);
    }
}

StmtPtr Parser::parseSimpleStatement(bool consumeNl) {
    const Token& start = cur();
    SourceLoc loc{start.file, start.line, start.column};
    ExprPtr e = parseExpression();
    if (!e) {
        if (consumeNl) expectNewline();
        return nullptr;
    }
    bool isAssignOp = false;
    switch (cur().type) {
        case Tok::Assign: case Tok::PlusEq: case Tok::MinusEq: case Tok::StarEq:
        case Tok::SlashEq: case Tok::PercentEq: case Tok::AmpEq: case Tok::PipeEq:
        case Tok::CaretEq: case Tok::ShlEq: case Tok::ShrEq:
            isAssignOp = true;
            break;
        default: break;
    }
    if (isAssignOp) {
        Tok op = advance().type;
        ExprPtr value = parseExpression();
        auto a = std::make_shared<AssignStmt>();
        a->loc = loc;
        a->target = e;
        a->op = op;
        a->value = value;
        if (consumeNl) expectNewline();
        return a;
    }
    auto s = std::make_shared<ExprStmt>();
    s->loc = loc;
    s->expr = e;
    if (consumeNl) expectNewline();
    return s;
}

StmtPtr Parser::parseLet(bool isVar, bool isConst, bool consumeNl) {
    const Token& kw = cur();
    advance();  // let / var / const
    auto l = std::make_shared<LetStmt>();
    l->loc = SourceLoc{kw.file, kw.line, kw.column};
    l->isVar = isVar;
    l->isConst = isConst;
    if (!at(Tok::Ident)) {
        error(cur(), "MK2024", "Expected variable name.");
        if (consumeNl) expectNewline();
        return l;
    }
    l->name = advance().text;
    if (accept(Tok::Colon)) l->type = parseType();
    if (accept(Tok::Assign)) l->init = parseExpression();
    else if (isConst)
        error(cur(), "MK2022", "A constant must be initialised.", "'const NAME: T = value'");
    if (consumeNl) expectNewline();
    return l;
}

StmtPtr Parser::parseIf() {
    const Token& kw = cur();
    advance();  // if
    auto s = std::make_shared<IfStmt>();
    s->loc = SourceLoc{kw.file, kw.line, kw.column};
    s->cond = parseExpression();
    if (!expect(Tok::Colon, "':' after if condition")) return s;
    s->thenBlock = parseBlock();
    while (at(Tok::KwElif)) {
        advance();
        ExprPtr c = parseExpression();
        if (!expect(Tok::Colon, "':' after 'elif' condition")) return s;
        BlockPtr b = parseBlock();
        s->elifs.emplace_back(c, b);
    }
    if (at(Tok::KwElse)) {
        advance();
        if (!expect(Tok::Colon, "':' after 'else'")) return s;
        s->elseBlock = parseBlock();
    }
    return s;
}

StmtPtr Parser::parseWhile() {
    const Token& kw = cur();
    advance();  // while
    auto s = std::make_shared<WhileStmt>();
    s->loc = SourceLoc{kw.file, kw.line, kw.column};
    s->cond = parseExpression();
    if (!expect(Tok::Colon, "':' after while condition")) return s;
    loopDepth_++;
    s->body = parseBlock();
    loopDepth_--;
    return s;
}

StmtPtr Parser::parseFor() {
    const Token& kw = cur();
    advance();  // for
    if (at(Tok::Ident) && peek(1).type == Tok::KwIn) {
        std::string v = advance().text;
        return parseForIn(v, SourceLoc{kw.file, kw.line, kw.column});
    }
    auto s = std::make_shared<ForStmt>();
    s->loc = SourceLoc{kw.file, kw.line, kw.column};
    // initialiser
    if (at(Tok::Semicolon)) {
        advance();
    } else {
        if (at(Tok::KwLet)) s->init = parseLet(false, false, false);
        else if (at(Tok::KwVar)) s->init = parseLet(true, false, false);
        else if (at(Tok::KwConst)) s->init = parseLet(false, true, false);
        else s->init = parseSimpleStatement(false);
        expect(Tok::Semicolon, "';' after for-loop initialiser");
    }
    if (!at(Tok::Semicolon)) s->cond = parseExpression();
    expect(Tok::Semicolon, "';' after for-loop condition");
    if (!at(Tok::Colon)) s->step = parseSimpleStatement(false);
    if (!expect(Tok::Colon, "':' before for-loop body")) return s;
    loopDepth_++;
    s->body = parseBlock();
    loopDepth_--;
    return s;
}

StmtPtr Parser::parseForIn(std::string varName, const SourceLoc& loc) {
    if (!expect(Tok::KwIn, "'in'")) return nullptr;
    auto s = std::make_shared<ForInStmt>();
    s->loc = loc;
    s->varName = std::move(varName);
    s->iterable = parseExpression();
    if (!expect(Tok::Colon, "':' before loop body")) return s;
    loopDepth_++;
    s->body = parseBlock();
    loopDepth_--;
    return s;
}

CasePattern Parser::parseCasePattern() {
    CasePattern p;
    if (at(Tok::Ident) && cur().text == "_") {
        advance();
        p.kind = PatternKind::Wildcard;
        return p;
    }
    if (at(Tok::Ident)) {
        if (peek(1).type == Tok::Dot && peek(2).type == Tok::Ident) {
            p.kind = PatternKind::EnumVariant;
            p.enumType = advance().text;
            advance();  // dot
            p.variant = advance().text;
            return p;
        }
        p.kind = PatternKind::Binding;
        p.bindingName = advance().text;
        return p;
    }
    ExprPtr low = parseOr();
    if (checkDotDot()) {
        if (cur().text == "..=")
            error(cur(), "MK2037",
                  "Exclusive range patterns ('..=') are not supported in MKOD 1.0; use '..'.");
        advance();
        p.kind = PatternKind::Range;
        p.literal = low;
        p.rangeHigh = parseOr();
        return p;
    }
    p.kind = PatternKind::Literal;
    p.literal = low;
    return p;
}

StmtPtr Parser::parseMatch() {
    const Token& kw = cur();
    advance();  // match
    auto s = std::make_shared<MatchStmt>();
    s->loc = SourceLoc{kw.file, kw.line, kw.column};
    s->value = parseExpression();
    if (!expect(Tok::Colon, "':' after match value")) return s;
    if (!at(Tok::Newline)) {
        error(cur(), "MK2029", "The body of 'match' must be indented on following lines.");
        skipToStatementEnd();
        return s;
    }
    collectNewlines();
    if (!expect(Tok::Indent, "indented match block")) return s;
    while (!at(Tok::Dedent) && !at(Tok::End)) {
        if (at(Tok::KwCase)) {
            advance();
            CaseClause cl;
            cl.pattern = parseCasePattern();
            if (!expect(Tok::Colon, "':' after case pattern")) { skipToStatementEnd(); continue; }
            cl.body = parseBlock();
            s->cases.push_back(std::move(cl));
        } else if (at(Tok::KwDefault) || at(Tok::KwElse)) {
            advance();
            if (!expect(Tok::Colon, "':' after 'default'")) { skipToStatementEnd(); continue; }
            s->defaultBlock = parseBlock();
        } else {
            error(cur(), "MK2032", "Expected 'case' or 'default' inside 'match'.");
            skipToStatementEnd();
        }
        collectNewlines();
    }
    expect(Tok::Dedent, "end of match block");
    return s;
}

StmtPtr Parser::parseReturn() {
    const Token& kw = cur();
    advance();  // return
    auto s = std::make_shared<ReturnStmt>();
    s->loc = SourceLoc{kw.file, kw.line, kw.column};
    if (!at(Tok::Newline) && !at(Tok::Dedent) && !at(Tok::End) && !at(Tok::Semicolon))
        s->value = parseExpression();
    accept(Tok::Semicolon);
    expectNewline();
    return s;
}

// ---------------------------------------------------------------------------
// Expressions
// ---------------------------------------------------------------------------

namespace {

ExprPtr mkBinary(Tok op, ExprPtr a, ExprPtr b) {
    auto e = std::make_shared<BinaryExpr>();
    if (a) e->loc = a->loc;
    e->op = op;
    e->lhs = a;
    e->rhs = b;
    return e;
}

ExprPtr mkIdent(const std::string& name, const SourceLoc& loc) {
    auto e = std::make_shared<IdentExpr>();
    e->loc = loc;
    e->name = name;
    return e;
}

ExprPtr mkCall(const std::string& helper, std::vector<ExprPtr> args, const SourceLoc& loc) {
    auto c = std::make_shared<CallExpr>();
    c->loc = loc;
    c->callee = mkIdent(helper, loc);
    c->args = std::move(args);
    c->argNames.assign(c->args.size(), std::string());
    return c;
}

std::string typeNameToString(const TypeExprPtr& ty) {
    if (!ty) return "void";
    switch (ty->kind) {
        case TypeExprKind::Named: {
            auto nt = std::static_pointer_cast<NamedTypeExpr>(ty);
            std::string s;
            for (size_t i = 0; i < nt->path.size(); i++) {
                if (i) s += ".";
                s += nt->path[i];
            }
            return s;
        }
        case TypeExprKind::Pointer:
            return "ptr " + typeNameToString(std::static_pointer_cast<PointerTypeExpr>(ty)->inner);
        case TypeExprKind::Reference:
            return "ref " + typeNameToString(std::static_pointer_cast<ReferenceTypeExpr>(ty)->inner);
        case TypeExprKind::Array: {
            auto at = std::static_pointer_cast<ArrayTypeExpr>(ty);
            return "[" + typeNameToString(at->elem) + "]";
        }
    }
    return "?";
}

}  // namespace

ExprPtr Parser::parseExpression() {
    ExprPtr e = parseOr();
    if (checkDotDot()) {
        if (cur().text == "..=")
            error(cur(), "MK2037",
                  "Exclusive ranges ('..=') are not supported in MKOD 1.0; use '..'.");
        advance();
        ExprPtr hi = parseOr();
        SourceLoc loc = e ? e->loc : SourceLoc{};
        return mkCall("__mkod_range", {e, hi}, loc);
    }
    return e;
}

ExprPtr Parser::parseEmbeddedExpression() {
    collectNewlines();
    ExprPtr e = parseExpression();
    return e;
}

ExprPtr Parser::parseOr() {
    ExprPtr e = parseAnd();
    while (at(Tok::KwOr) || at(Tok::PipePipe)) {
        Tok op = advance().type;
        e = mkBinary(op, e, parseAnd());
    }
    return e;
}

ExprPtr Parser::parseAnd() {
    ExprPtr e = parseNot();
    while (at(Tok::KwAnd) || at(Tok::AmpAmp)) {
        Tok op = advance().type;
        e = mkBinary(op, e, parseNot());
    }
    return e;
}

ExprPtr Parser::parseNot() {
    if (at(Tok::KwNot)) {
        const Token& t = cur();
        advance();
        auto u = std::make_shared<UnaryExpr>();
        u->loc = SourceLoc{t.file, t.line, t.column};
        u->op = Tok::KwNot;
        u->operand = parseNot();
        return u;
    }
    return parseComparison();
}

ExprPtr Parser::parseComparison() {
    ExprPtr e = parseBitOr();
    while (true) {
        Tok op = cur().type;
        if (op != Tok::EqEq && op != Tok::NotEq && op != Tok::Lt && op != Tok::Le &&
            op != Tok::Gt && op != Tok::Ge && op != Tok::KwIs)
            break;
        advance();
        e = mkBinary(op, e, parseBitOr());
    }
    return e;
}

ExprPtr Parser::parseBitOr() {
    ExprPtr e = parseBitXor();
    while (at(Tok::Pipe)) { advance(); e = mkBinary(Tok::Pipe, e, parseBitXor()); }
    return e;
}

ExprPtr Parser::parseBitXor() {
    ExprPtr e = parseBitAnd();
    while (at(Tok::Caret)) { advance(); e = mkBinary(Tok::Caret, e, parseBitAnd()); }
    return e;
}

ExprPtr Parser::parseBitAnd() {
    ExprPtr e = parseShift();
    while (at(Tok::Amp)) { advance(); e = mkBinary(Tok::Amp, e, parseShift()); }
    return e;
}

ExprPtr Parser::parseShift() {
    ExprPtr e = parseAdd();
    while (at(Tok::Shl) || at(Tok::Shr)) {
        Tok op = advance().type;
        e = mkBinary(op, e, parseAdd());
    }
    return e;
}

ExprPtr Parser::parseAdd() {
    ExprPtr e = parseMul();
    while (at(Tok::Plus) || at(Tok::Minus)) {
        Tok op = advance().type;
        e = mkBinary(op, e, parseMul());
    }
    return e;
}

ExprPtr Parser::parseMul() {
    ExprPtr e = parseUnary();
    while (at(Tok::Star) || at(Tok::Slash) || at(Tok::Percent)) {
        Tok op = advance().type;
        e = mkBinary(op, e, parseUnary());
    }
    return e;
}

ExprPtr Parser::parseUnary() {
    const Token& t = cur();
    switch (t.type) {
        case Tok::Minus:
        case Tok::Plus:
        case Tok::Bang:
        case Tok::Tilde:
        case Tok::Star:
        case Tok::Amp:
        case Tok::KwDelete: {
            Tok op = t.type;
            advance();
            auto u = std::make_shared<UnaryExpr>();
            u->loc = SourceLoc{t.file, t.line, t.column};
            u->op = op;
            u->operand = parseUnary();
            return u;
        }
        case Tok::KwNew:
            return parseNew();
        default:
            return parsePostfix();
    }
}

ExprPtr Parser::parsePostfix() {
    ExprPtr base = parsePrimary();
    while (base) {
        if (at(Tok::LParen)) {
            advance();
            auto c = std::make_shared<CallExpr>();
            c->loc = base->loc;
            c->callee = base;
            parseCallArguments(*c);
            expect(Tok::RParen, "')'");
            base = c;
            continue;
        }
        if (at(Tok::LBracket)) {
            advance();
            auto ix = std::make_shared<IndexExpr>();
            ix->loc = base->loc;
            ix->base = base;
            ix->index = parseExpression();
            expect(Tok::RBracket, "']'");
            base = ix;
            continue;
        }
        if (checkDotDot()) break;  // range operator handled by parseExpression
        if (at(Tok::Dot)) {
            advance();
            if (!at(Tok::Ident)) {
                error(cur(), "MK2034", "Expected a member name after '.'.");
                break;
            }
            auto m = std::make_shared<MemberExpr>();
            m->loc = base->loc;
            m->base = base;
            m->name = advance().text;
            base = m;
            continue;
        }
        if (at(Tok::LBrace)) {
            bool typeLike = base->kind == ExprKind::Member;
            if (base->kind == ExprKind::Ident) {
                auto id = std::static_pointer_cast<IdentExpr>(base);
                typeLike = !id->name.empty() &&
                           std::isupper(static_cast<unsigned char>(id->name[0])) != 0;
            }
            if (typeLike) {
                base = parseStructInit(base);
                continue;
            }
        }
        break;
    }
    if (base) base = parseCastSuffix(base);
    return base;
}

namespace {

// Builds the dotted name of an identifier / member-access chain (Foo.Bar.baz).
std::string memberPath(const ExprPtr& e) {
    if (!e) return std::string();
    if (e->kind == ExprKind::Ident) return std::static_pointer_cast<IdentExpr>(e)->name;
    if (e->kind == ExprKind::Member) {
        auto m = std::static_pointer_cast<MemberExpr>(e);
        std::string base = memberPath(m->base);
        return base.empty() ? m->name : base + "." + m->name;
    }
    return std::string();
}

}  // namespace

ExprPtr Parser::parseCastSuffix(ExprPtr base) {
    while (at(Tok::KwAs)) {
        advance();
        auto c = std::make_shared<CastExpr>();
        c->loc = base->loc;
        c->expr = base;
        c->type = parseType();
        base = c;
    }
    return base;
}

void Parser::parseCallArguments(CallExpr& c) {
    if (at(Tok::RParen)) return;
    while (true) {
        if (at(Tok::Ident) && peek(1).type == Tok::Assign) {
            c.argNames.push_back(advance().text);
            advance();  // '='
            c.args.push_back(parseExpression());
        } else {
            c.argNames.push_back(std::string());
            c.args.push_back(parseExpression());
        }
        if (accept(Tok::Comma)) {
            if (at(Tok::RParen)) break;
            continue;
        }
        break;
    }
}

ExprPtr Parser::parseNew() {
    const Token& t = cur();
    advance();  // new
    SourceLoc loc{t.file, t.line, t.column};
    TypeExprPtr ty = parseType();
    std::string tn = typeNameToString(ty);
    std::vector<ExprPtr> args;
    if (at(Tok::LBrace)) {
        args.push_back(parseStructInit(mkIdent(tn, loc)));
    } else {
        args.push_back(mkIdent(tn, loc));
        if (at(Tok::LParen)) {
            advance();
            if (!at(Tok::RParen)) {
                while (true) {
                    args.push_back(parseExpression());
                    if (accept(Tok::Comma)) {
                        if (at(Tok::RParen)) break;
                        continue;
                    }
                    break;
                }
            }
            expect(Tok::RParen, "')'");
        }
    }
    return mkCall("__mkod_new", std::move(args), loc);
}

ExprPtr Parser::parseStructInit(ExprPtr base) {
    auto si = std::make_shared<StructInitExpr>();
    si->loc = base->loc;
    si->typeName = memberPath(base);
    if (!expect(Tok::LBrace, "'{'")) return si;
    if (!at(Tok::RBrace)) {
        while (true) {
            FieldInit f;
            if (at(Tok::Ident)) {
                f.name = advance().text;
                if (accept(Tok::Assign)) f.value = parseExpression();
                else error(cur(), "MK2035", "Expected '=' after field name in struct initialiser.");
            } else {
                error(cur(), "MK2036", "Expected a field name in struct initialiser.");
                break;
            }
            si->fields.push_back(std::move(f));
            if (accept(Tok::Comma)) {
                if (at(Tok::RBrace)) break;
                continue;
            }
            break;
        }
    }
    expect(Tok::RBrace, "'}'");
    return si;
}

ExprPtr Parser::parsePrimary() {
    const Token& t = cur();
    SourceLoc loc{t.file, t.line, t.column};
    switch (t.type) {
        case Tok::IntLit: {
            advance();
            auto e = std::make_shared<IntLitExpr>();
            e->loc = loc;
            e->value = t.intValue;
            e->uvalue = t.uintValue;
            e->isUnsigned = t.isUnsigned;
            return e;
        }
        case Tok::FloatLit: {
            advance();
            auto e = std::make_shared<FloatLitExpr>();
            e->loc = loc;
            e->value = t.floatValue;
            return e;
        }
        case Tok::CharLit: {
            advance();
            auto e = std::make_shared<CharLitExpr>();
            e->loc = loc;
            e->value = static_cast<int>(t.intValue);
            return e;
        }
        case Tok::StringLit: {
            if (t.hasInterp) return parseInterpolatedString(t);
            advance();
            auto e = std::make_shared<StringLitExpr>();
            e->loc = loc;
            e->value = t.text;
            return e;
        }
        case Tok::KwTrue:
        case Tok::KwFalse: {
            advance();
            auto e = std::make_shared<BoolLitExpr>();
            e->loc = loc;
            e->value = (t.type == Tok::KwTrue);
            return e;
        }
        case Tok::KwNull: {
            advance();
            auto e = std::make_shared<NullLitExpr>();
            e->loc = loc;
            return e;
        }
        case Tok::KwSelf: {
            advance();
            auto e = std::make_shared<SelfExpr>();
            e->loc = loc;
            return e;
        }
        case Tok::LParen: {
            advance();
            ExprPtr e = parseExpression();
            expect(Tok::RParen, "')'");
            return e;
        }
        case Tok::LBracket: {
            advance();
            std::vector<ExprPtr> items;
            if (!at(Tok::RBracket)) {
                while (true) {
                    items.push_back(parseExpression());
                    if (accept(Tok::Comma)) {
                        if (at(Tok::RBracket)) break;
                        continue;
                    }
                    break;
                }
            }
            expect(Tok::RBracket, "']'");
            return mkCall("__mkod_array", std::move(items), loc);
        }
        case Tok::Ident: {
            advance();
            return mkIdent(t.text, loc);
        }
        default:
            error(t, "MK2033", std::string("Expected an expression, found '") +
                                 (t.text.empty() ? tokName(t.type) : t.text) + "'.");
            if (!at(Tok::End) && !at(Tok::Newline) && !at(Tok::Dedent)) advance();
            return nullptr;
    }
}

ExprPtr Parser::parseInterpolatedString(const Token& tok) {
    advance();  // consume the string token
    auto e = std::make_shared<InterpStringExpr>();
    e->loc = SourceLoc{tok.file, tok.line, tok.column};
    const std::string& s = tok.text;
    std::string literal;
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '{') {
            size_t j = s.find('}', i + 1);
            if (j == std::string::npos) {
                literal.push_back(s[i]);
                i++;
                continue;
            }
            std::string sub = s.substr(i + 1, j - i - 1);
            e->text.push_back(literal);
            literal.clear();
            Lexer lx(sub, tok.file, diags_);
            std::vector<Token> subToks = lx.run();
            for (auto& st : subToks) {
                st.file = tok.file;
                st.line = tok.line;
                st.column = tok.column;
            }
            Parser inner(std::move(subToks), moduleName_, diags_);
            ExprPtr ex = inner.parseEmbeddedExpression();
            e->exprs.push_back(ex ? ex : mkIdent("<error>", e->loc));
            i = j + 1;
        } else {
            literal.push_back(s[i]);
            i++;
        }
    }
    e->text.push_back(literal);
    return e;
}

} // namespace mkod
