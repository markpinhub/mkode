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
    // MKOD 1.0.5 stage 8: does this token start the operand of `await`?
    static bool startsAwaitOperand(Tok type);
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
    InterfaceDeclPtr parseInterface();
    ImplDeclPtr parseImpl();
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
    ExprPtr parseMatchExpr();   // MKOD 1.0.5 stage 3: match as an expression
    ExprPtr parseLambda();      // MKOD 1.0.5 stage 5: `fn(x: i32) -> i32: x * 2`
    // MKOD 1.0.5 stage 5: an expression whose own block consumed the dedent that
    // ends the statement (`match`, and a lambda with an indented body).
    static bool endsWithOwnBlock(const ExprPtr& e);
    StmtPtr parseReturn();

    // expressions
    CasePattern parseCasePattern();
    void parsePatternBindings(CasePattern& p);   // MKOD 1.0.5 stage 3(b)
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
