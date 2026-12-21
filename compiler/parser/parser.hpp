// parser.hpp - MKOD recursive-descent parser (MarkK 1.0)
#pragma once

#include "../lexer/token.hpp"
#include "../ast/ast.hpp"
#include "../diagnostics/diagnostics.hpp"
#include <vector>
#include <string>

namespace mkod {

class Parser {
public:
    Parser(std::vector<Token> tokens, std::string moduleName, Diagnostics& diags);

    Module parseModule();

    // Parses a single expression from the token stream (used for embedded
    // expressions inside string interpolation and for tests).
    ExprPtr parseEmbeddedExpression();

private:
    // token helpers
    const Token& cur() const;
    const Token& peek(int n) const;
    bool at(Tok t) const;
    bool checkDotDot() const;
    const Token& advance();
    bool accept(Tok t);
    bool expect(Tok t, const char* what);
    void skipToStatementEnd();
    void error(const Token& tok, const std::string& code, const std::string& msg,
               const std::string& hint = {});
    void collectNewlines();
    bool expectNewline();

    // declarations
    bool parseTopLevel();
    void parseImport();
    void parseExtern();
    void parseFnTopLevel();
    StructDeclPtr parseStruct(bool isClass);
    EnumDeclPtr parseEnum();
    std::shared_ptr<GlobalDecl> parseGlobal(bool isConst, bool isVar, bool isPub);
    FuncDeclPtr parseFn(bool isMethod);

    // types
    TypeExprPtr parseType();

    // statements
    BlockPtr parseBlock();
    StmtPtr parseStatement();
    StmtPtr parseSimpleStatement(bool consumeNl = true);
    StmtPtr parseLet(bool isVar, bool isConst, bool consumeNl = true);
    StmtPtr parseIf();
    StmtPtr parseWhile();
    StmtPtr parseFor();
    StmtPtr parseForIn(std::string varName, const SourceLoc& loc);
    StmtPtr parseMatch();
    StmtPtr parseReturn();

    // expressions
    CasePattern parseCasePattern();
    ExprPtr parseExpression();
    ExprPtr parseOr();
    ExprPtr parseAnd();
    ExprPtr parseNot();
    ExprPtr parseComparison();
    ExprPtr parseBitOr();
    ExprPtr parseBitXor();
    ExprPtr parseBitAnd();
    ExprPtr parseShift();
    ExprPtr parseAdd();
    ExprPtr parseMul();
    ExprPtr parseUnary();
    ExprPtr parsePostfix();
    ExprPtr parsePrimary();
    ExprPtr parseCastSuffix(ExprPtr base);
    ExprPtr parseNew();
    ExprPtr parseStructInit(ExprPtr base);
    void parseCallArguments(CallExpr& c);
    std::vector<std::string> parsePath();
    ExprPtr parseInterpolatedString(const Token& tok);

    std::vector<Token> toks_;
    size_t pos_ = 0;
    std::string moduleName_;
    Diagnostics& diags_;
    Module* mod_ = nullptr;
    int loopDepth_ = 0;
};

} // namespace mkod
