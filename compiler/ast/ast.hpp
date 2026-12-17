// ast.hpp - MKOD abstract syntax tree (MarkK 1.0)
#pragma once

#include "../lexer/token.hpp"
#include "../diagnostics/diagnostics.hpp"
#include <memory>
#include <string>
#include <vector>

namespace mkod {

struct TypeExpr;
struct Expr;
struct Stmt;
struct Block;
struct FuncDecl;
struct StructDecl;
struct EnumDecl;

using TypeExprPtr = std::shared_ptr<TypeExpr>;
using ExprPtr = std::shared_ptr<Expr>;
using StmtPtr = std::shared_ptr<Stmt>;
using BlockPtr = std::shared_ptr<Block>;
using FuncDeclPtr = std::shared_ptr<FuncDecl>;
using StructDeclPtr = std::shared_ptr<StructDecl>;
using EnumDeclPtr = std::shared_ptr<EnumDecl>;

// ---------------------------------------------------------------------------
// Source nodes
// ---------------------------------------------------------------------------
struct Node {
    SourceLoc loc;
    virtual ~Node() = default;
};

// ---------------------------------------------------------------------------
// Type expressions (syntactic)
// ---------------------------------------------------------------------------
enum class TypeExprKind { Named, Pointer, Reference, Array, Fn };

struct TypeExpr : Node {
    TypeExprKind kind = TypeExprKind::Named;
};

struct NamedTypeExpr : TypeExpr {
    NamedTypeExpr() { kind = TypeExprKind::Named; }
    std::vector<std::string> path;   // {std, io, Foo} or {i32}
};

struct PointerTypeExpr : TypeExpr {
    PointerTypeExpr() { kind = TypeExprKind::Pointer; }
    TypeExprPtr inner;
};

struct ReferenceTypeExpr : TypeExpr {
    ReferenceTypeExpr() { kind = TypeExprKind::Reference; }
    TypeExprPtr inner;
};

struct ArrayTypeExpr : TypeExpr {
    ArrayTypeExpr() { kind = TypeExprKind::Array; }
    TypeExprPtr elem;
    ExprPtr size;   // nullptr => dynamic array
};

// `fn(a: i32, b: str) -> bool` - a first class function value / callback type.
// Parameter names are optional; only the types are part of the type.
struct FnTypeExpr : TypeExpr {
    FnTypeExpr() { kind = TypeExprKind::Fn; }
    std::vector<TypeExprPtr> params;
    TypeExprPtr ret;   // may be null => void
};

// ---------------------------------------------------------------------------
// Expressions
// ---------------------------------------------------------------------------
enum class ExprKind {
    Int, Float, Bool, Char, Null,
    String, InterpString, Ident, Self,
    Unary, Binary, Call, Index, Member, Cast, StructInit
};

struct Expr : Node {
    ExprKind kind = ExprKind::Int;
};

struct IntLitExpr : Expr {
    IntLitExpr() { kind = ExprKind::Int; }
    long long value = 0;
    unsigned long long uvalue = 0;
    bool isUnsigned = false;
};

struct FloatLitExpr : Expr {
    FloatLitExpr() { kind = ExprKind::Float; }
    double value = 0.0;
};

struct BoolLitExpr : Expr {
    BoolLitExpr() { kind = ExprKind::Bool; }
    bool value = false;
};

struct CharLitExpr : Expr {
    CharLitExpr() { kind = ExprKind::Char; }
    int value = 0;
};

struct NullLitExpr : Expr {
    NullLitExpr() { kind = ExprKind::Null; }
};

struct StringLitExpr : Expr {
    StringLitExpr() { kind = ExprKind::String; }
    std::string value;
};

struct InterpStringExpr : Expr {
    InterpStringExpr() { kind = ExprKind::InterpString; }
    std::vector<std::string> text;   // literal chunks (size = exprs + 1)
    std::vector<ExprPtr> exprs;
};

struct IdentExpr : Expr {
    IdentExpr() { kind = ExprKind::Ident; }
    std::string name;
};

struct SelfExpr : Expr {
    SelfExpr() { kind = ExprKind::Self; }
};

struct UnaryExpr : Expr {
    UnaryExpr() { kind = ExprKind::Unary; }
    Tok op = Tok::Minus;
    ExprPtr operand;
};

struct BinaryExpr : Expr {
    BinaryExpr() { kind = ExprKind::Binary; }
    Tok op = Tok::Plus;
    ExprPtr lhs;
    ExprPtr rhs;
};

struct CallExpr : Expr {
    CallExpr() { kind = ExprKind::Call; }
    ExprPtr callee;
    std::vector<ExprPtr> args;
    std::vector<std::string> argNames;  // empty string => positional
};

struct IndexExpr : Expr {
    IndexExpr() { kind = ExprKind::Index; }
    ExprPtr base;
    ExprPtr index;
};

struct MemberExpr : Expr {
    MemberExpr() { kind = ExprKind::Member; }
    ExprPtr base;
    std::string name;
};

struct CastExpr : Expr {
    CastExpr() { kind = ExprKind::Cast; }
    ExprPtr expr;
    TypeExprPtr type;
};

struct FieldInit {
    std::string name;
    ExprPtr value;
};

struct StructInitExpr : Expr {
    StructInitExpr() { kind = ExprKind::StructInit; }
    std::string typeName;
    std::vector<FieldInit> fields;
};

// ---------------------------------------------------------------------------
// Statements
// ---------------------------------------------------------------------------
enum class StmtKind {
    Let, ExprStmt, Assign, If, While, For, Return, Break, Continue, Match, Block, ForIn
};

struct Stmt : Node {
    StmtKind kind = StmtKind::ExprStmt;
};

struct Block : Node {
    std::vector<StmtPtr> stmts;
};

struct LetStmt : Stmt {
    LetStmt() { kind = StmtKind::Let; }
    bool isVar = false;    // var (mutable) vs let (immutable)
    bool isConst = false;  // compile-time constant
    std::string name;
    TypeExprPtr type;
    ExprPtr init;
};

struct ExprStmt : Stmt {
    ExprStmt() { kind = StmtKind::ExprStmt; }
    ExprPtr expr;
};

struct AssignStmt : Stmt {
    AssignStmt() { kind = StmtKind::Assign; }
    ExprPtr target;
    Tok op = Tok::Assign;   // Assign or compound (+=, etc.)
    ExprPtr value;
};

struct IfStmt : Stmt {
    IfStmt() { kind = StmtKind::If; }
    ExprPtr cond;
    BlockPtr thenBlock;
    std::vector<std::pair<ExprPtr, BlockPtr>> elifs;
    BlockPtr elseBlock;   // may be null
};

struct WhileStmt : Stmt {
    WhileStmt() { kind = StmtKind::While; }
    ExprPtr cond;
    BlockPtr body;
};

struct ForStmt : Stmt {          // C-style for
    ForStmt() { kind = StmtKind::For; }
    StmtPtr init;                // may be null
    ExprPtr cond;                // may be null => true
    StmtPtr step;                // may be null
    BlockPtr body;
};

struct ForInStmt : Stmt {        // for x in iterable
    ForInStmt() { kind = StmtKind::ForIn; }
    std::string varName;
    ExprPtr iterable;
    BlockPtr body;
};

struct ReturnStmt : Stmt {
    ReturnStmt() { kind = StmtKind::Return; }
    ExprPtr value;
};

struct BreakStmt : Stmt {
    BreakStmt() { kind = StmtKind::Break; }
};

struct ContinueStmt : Stmt {
    ContinueStmt() { kind = StmtKind::Continue; }
};

enum class PatternKind { Wildcard, Literal, EnumVariant, Binding, Range };

struct CasePattern {
    PatternKind kind = PatternKind::Wildcard;
    ExprPtr literal;          // for Literal / Range (low)
    ExprPtr rangeHigh;        // for Range
    std::string enumType;     // for EnumVariant
    std::string variant;
    std::string bindingName;  // for Binding
};

struct CaseClause {
    CasePattern pattern;
    BlockPtr body;
};

struct MatchStmt : Stmt {
    MatchStmt() { kind = StmtKind::Match; }
    ExprPtr value;
    std::vector<CaseClause> cases;
    BlockPtr defaultBlock;    // may be null
};

// ---------------------------------------------------------------------------
// Declarations
// ---------------------------------------------------------------------------
struct Param {
    std::string name;
    TypeExprPtr type;
};

struct FuncDecl : Node {
    std::string name;
    std::vector<Param> params;
    TypeExprPtr retType;      // may be null => void
    BlockPtr body;            // null for extern/interface
    bool isExtern = false;
    bool isMethod = false;
    bool variadic = false;    // extern "C" printf-style function: fn f(fmt: ptr u8, ...)
    std::string externName;   // symbol name for extern "C"
    std::string ownerType;    // for methods
    bool isStatic = false;
    bool isPub = false;
};

struct FieldDecl {
    std::string name;
    TypeExprPtr type;
    bool isPub = false;
};

struct StructDecl : Node {
    std::string name;
    std::vector<FieldDecl> fields;
    std::vector<FuncDeclPtr> methods;
    bool isClass = false;
    bool isPub = false;
};

struct EnumVariantDecl {
    std::string name;
    ExprPtr value;   // may be null => implicit
};

struct EnumDecl : Node {
    std::string name;
    TypeExprPtr baseType;   // may be null => i32
    std::vector<EnumVariantDecl> variants;
    bool isPub = false;
};

struct ImportDecl : Node {
    std::vector<std::string> path;   // {std, io}
    std::string alias;               // may be empty
};

struct ExternBlock : Node {
    std::string abi;                 // "C" or "C++"
    std::string header;              // optional header to include
    std::vector<FuncDeclPtr> funcs;
    std::vector<std::string> libraries;  // linked libs
};

struct GlobalDecl : Node {
    bool isVar = false;
    bool isConst = false;
    bool isExtern = false;              // imports external global
    bool isPub = false;                 // visible to importing modules
    std::string name;
    TypeExprPtr type;
    ExprPtr init;                       // may be null
};

struct Module {
    std::string name;       // module path e.g. "std.io"
    std::string file;
    std::vector<ImportDecl> imports;
    std::vector<FuncDeclPtr> funcs;
    std::vector<StructDeclPtr> structs;
    std::vector<EnumDeclPtr> enums;
    std::vector<std::shared_ptr<GlobalDecl>> globals;
    std::vector<std::shared_ptr<ExternBlock>> externs;
};

} // namespace mkod

