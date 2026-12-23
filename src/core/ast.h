// Abstract syntax tree. The parser builds it; the checker fills in the fields
// marked "set by checker", which turns it into the typed AST.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/source.h"
#include "core/types.h"

namespace wc {

struct TypeExpr {
  enum class Kind { Int, Float, Bool, Named, Array };
  Kind kind = Kind::Int;
  Span span;
  std::string name;                  // Named.
  std::unique_ptr<TypeExpr> element; // Array.
  std::uint32_t length = 0;          // Array.
};
using TypeExprPtr = std::unique_ptr<TypeExpr>;

enum class UnaryOp { Neg, Not };
enum class BinaryOp { Add, Sub, Mul, Div, Rem, Eq, Ne, Lt, Le, Gt, Ge, And, Or };

inline const char *spelling(UnaryOp op) {
  return op == UnaryOp::Neg ? "-" : "!";
}

inline const char *spelling(BinaryOp op) {
  switch (op) {
  case BinaryOp::Add: return "+";
  case BinaryOp::Sub: return "-";
  case BinaryOp::Mul: return "*";
  case BinaryOp::Div: return "/";
  case BinaryOp::Rem: return "%";
  case BinaryOp::Eq: return "==";
  case BinaryOp::Ne: return "!=";
  case BinaryOp::Lt: return "<";
  case BinaryOp::Le: return "<=";
  case BinaryOp::Gt: return ">";
  case BinaryOp::Ge: return ">=";
  case BinaryOp::And: return "&&";
  case BinaryOp::Or: return "||";
  }
  return "?";
}

enum class ExprKind {
  IntLit,
  FloatLit,
  BoolLit,
  Var,
  Unary,
  Binary,
  Call,
  Convert,
  Index,
  Field,
  ArrayLit,
  ArrayRepeat,
  StructLit,
};

struct Expr {
  Expr(ExprKind k, Span s) : kind(k), span(s), opOffset(s.begin) {}
  virtual ~Expr() = default;

  ExprKind kind;
  Span span;
  // Where a trap raised by this node is reported: the operator of a Binary, the
  // '[' of an Index, the callee name of a Call.
  std::uint32_t opOffset;
  std::uint32_t height = 1;
  const Type *type = nullptr; // Set by checker.
};
using ExprPtr = std::unique_ptr<Expr>;

struct IntLitExpr : Expr {
  explicit IntLitExpr(Span s) : Expr(ExprKind::IntLit, s) {}
  std::int64_t value = 0;
};

struct FloatLitExpr : Expr {
  explicit FloatLitExpr(Span s) : Expr(ExprKind::FloatLit, s) {}
  double value = 0;
};

struct BoolLitExpr : Expr {
  explicit BoolLitExpr(Span s) : Expr(ExprKind::BoolLit, s) {}
  bool value = false;
};

struct VarExpr : Expr {
  explicit VarExpr(Span s) : Expr(ExprKind::Var, s) {}
  std::string name;
  int var = -1; // Set by checker: index into FunctionDecl::vars.
};

struct UnaryExpr : Expr {
  explicit UnaryExpr(Span s) : Expr(ExprKind::Unary, s) {}
  UnaryOp op = UnaryOp::Neg;
  ExprPtr operand;
};

struct BinaryExpr : Expr {
  explicit BinaryExpr(Span s) : Expr(ExprKind::Binary, s) {}
  BinaryOp op = BinaryOp::Add;
  ExprPtr lhs;
  ExprPtr rhs;
};

inline constexpr int kUnresolved = -1;
inline constexpr int kPrintFunction = -2;

struct CallExpr : Expr {
  explicit CallExpr(Span s) : Expr(ExprKind::Call, s) {}
  std::string callee;
  Span calleeSpan;
  std::vector<ExprPtr> args;
  int function = kUnresolved; // Set by checker.
};

// int(e) or float(e); the target is `type`.
struct ConvertExpr : Expr {
  explicit ConvertExpr(Span s) : Expr(ExprKind::Convert, s) {}
  bool toFloat = false;
  ExprPtr operand;
};

struct IndexExpr : Expr {
  explicit IndexExpr(Span s) : Expr(ExprKind::Index, s) {}
  ExprPtr base;
  ExprPtr index;
};

struct FieldExpr : Expr {
  explicit FieldExpr(Span s) : Expr(ExprKind::Field, s) {}
  ExprPtr base;
  std::string field;
  Span fieldSpan;
  int fieldIndex = kUnresolved; // Set by checker.
};

struct ArrayLitExpr : Expr {
  explicit ArrayLitExpr(Span s) : Expr(ExprKind::ArrayLit, s) {}
  std::vector<ExprPtr> elements;
};

struct ArrayRepeatExpr : Expr {
  explicit ArrayRepeatExpr(Span s) : Expr(ExprKind::ArrayRepeat, s) {}
  ExprPtr value;
  std::uint32_t count = 0;
};

struct FieldInit {
  std::string name;
  Span span;
  ExprPtr value;
  int fieldIndex = kUnresolved; // Set by checker.
};

struct StructLitExpr : Expr {
  explicit StructLitExpr(Span s) : Expr(ExprKind::StructLit, s) {}
  std::string name;
  Span nameSpan;
  std::vector<FieldInit> fields; // In source order, which is evaluation order.
};

enum class StmtKind { VarDecl, Assign, Call, If, While, Return, Block };

struct Stmt {
  Stmt(StmtKind k, Span s) : kind(k), span(s) {}
  virtual ~Stmt() = default;
  StmtKind kind;
  Span span;
};
using StmtPtr = std::unique_ptr<Stmt>;

struct BlockStmt : Stmt {
  explicit BlockStmt(Span s) : Stmt(StmtKind::Block, s) {}
  std::vector<StmtPtr> statements;
};
using BlockPtr = std::unique_ptr<BlockStmt>;

struct VarDeclStmt : Stmt {
  explicit VarDeclStmt(Span s) : Stmt(StmtKind::VarDecl, s) {}
  std::string name;
  Span nameSpan;
  TypeExprPtr typeExpr; // May be null.
  ExprPtr init;         // May be null.
  int var = kUnresolved; // Set by checker.
};

struct AssignStmt : Stmt {
  explicit AssignStmt(Span s) : Stmt(StmtKind::Assign, s) {}
  ExprPtr target; // A chain of Index and Field ending in Var.
  ExprPtr value;
};

struct CallStmt : Stmt {
  explicit CallStmt(Span s) : Stmt(StmtKind::Call, s) {}
  ExprPtr call; // Always a CallExpr.
};

struct IfArm {
  ExprPtr condition;
  BlockPtr body;
};

struct IfStmt : Stmt {
  explicit IfStmt(Span s) : Stmt(StmtKind::If, s) {}
  std::vector<IfArm> arms; // "if" followed by each "else if".
  BlockPtr elseBody;       // May be null.
};

struct WhileStmt : Stmt {
  explicit WhileStmt(Span s) : Stmt(StmtKind::While, s) {}
  ExprPtr condition;
  BlockPtr body;

  // SPEC.md section 5: only the literal `true` makes a loop never fall through.
  bool isInfinite() const {
    return condition->kind == ExprKind::BoolLit &&
           static_cast<const BoolLitExpr &>(*condition).value;
  }
};

struct ReturnStmt : Stmt {
  explicit ReturnStmt(Span s) : Stmt(StmtKind::Return, s) {}
  ExprPtr value; // May be null.
};

struct FieldDecl {
  std::string name;
  Span span;
  TypeExprPtr type;
};

struct StructDecl {
  std::string name;
  Span nameSpan;
  Span span;
  std::vector<FieldDecl> fields;
};

struct ParamDecl {
  std::string name;
  Span span;
  TypeExprPtr type;
};

struct VarInfo {
  std::string name;
  const Type *type;
  Span span;
};

struct FunctionDecl {
  std::string name;
  Span nameSpan;
  Span span;
  std::vector<ParamDecl> params;
  TypeExprPtr returnType; // Null means void.
  BlockPtr body;

  // Set by checker.
  const Type *result = nullptr;
  std::vector<VarInfo> vars; // Parameters first, then every declaration.
  std::uint64_t frameWords = 0; // SPEC.md section 8.
};

struct Program {
  std::vector<StructDecl> structs;
  std::vector<FunctionDecl> functions;

  // Set by checker.
  std::unique_ptr<TypeContext> types = std::make_unique<TypeContext>();
  int mainIndex = kUnresolved;
};

// An indented tree with source ranges, and types once the checker has run.
std::string dumpAst(const SourceFile &source, const Program &program);

} // namespace wc
