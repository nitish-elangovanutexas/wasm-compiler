#include "core/ast.h"
#include "runtime/shared.h"

namespace wc {
namespace {

std::string typeText(const TypeExpr &t) {
  switch (t.kind) {
  case TypeExpr::Kind::Int: return "int";
  case TypeExpr::Kind::Float: return "float";
  case TypeExpr::Kind::Bool: return "bool";
  case TypeExpr::Kind::Named: return t.name;
  case TypeExpr::Kind::Array:
    return "[" + typeText(*t.element) + "; " + std::to_string(t.length) + "]";
  }
  return "?";
}

class Printer {
public:
  explicit Printer(const SourceFile &source) : source_(source) {}

  std::string run(const Program &program) {
    for (const StructDecl &s : program.structs) {
      line(0, "Struct " + s.name, s.span);
      for (const FieldDecl &f : s.fields)
        line(1, "Field " + f.name + " : " + typeText(*f.type), f.span);
    }
    for (const FunctionDecl &f : program.functions) {
      std::string head = "Function " + f.name + "(";
      for (std::size_t i = 0; i < f.params.size(); ++i)
        head += (i ? ", " : "") + f.params[i].name + " : " +
                typeText(*f.params[i].type);
      head += ") -> " + (f.returnType ? typeText(*f.returnType) : "void");
      line(0, head, f.span);
      stmt(1, *f.body);
    }
    return std::move(out_);
  }

private:
  void line(int depth, const std::string &text, Span span) {
    LineColumn a = source_.locate(span.begin);
    LineColumn b = source_.locate(span.end);
    out_ += std::string(static_cast<std::size_t>(depth) * 2, ' ') + text +
            " <" + std::to_string(a.line) + ":" + std::to_string(a.column) +
            "-" + std::to_string(b.line) + ":" + std::to_string(b.column) +
            ">\n";
  }

  void node(int depth, std::string text, const Expr &e) {
    if (e.type && e.type->kind != TypeKind::Error)
      text += " : " + e.type->name;
    line(depth, text, e.span);
  }

  void expr(int depth, const Expr &e) {
    switch (e.kind) {
    case ExprKind::IntLit:
      node(depth, "Int " + std::to_string(static_cast<const IntLitExpr &>(e).value), e);
      break;
    case ExprKind::FloatLit: {
      char buf[kFormatBufferSize];
      std::size_t n = formatFloat(static_cast<const FloatLitExpr &>(e).value, buf);
      node(depth, "Float " + std::string(buf, n), e);
      break;
    }
    case ExprKind::BoolLit:
      node(depth, static_cast<const BoolLitExpr &>(e).value ? "Bool true" : "Bool false", e);
      break;
    case ExprKind::Var:
      node(depth, "Var " + static_cast<const VarExpr &>(e).name, e);
      break;
    case ExprKind::Unary: {
      const auto &u = static_cast<const UnaryExpr &>(e);
      node(depth, std::string("Unary ") + spelling(u.op), e);
      expr(depth + 1, *u.operand);
      break;
    }
    case ExprKind::Binary: {
      const auto &b = static_cast<const BinaryExpr &>(e);
      node(depth, std::string("Binary ") + spelling(b.op), e);
      expr(depth + 1, *b.lhs);
      expr(depth + 1, *b.rhs);
      break;
    }
    case ExprKind::Call: {
      const auto &c = static_cast<const CallExpr &>(e);
      node(depth, "Call " + c.callee, e);
      for (const ExprPtr &a : c.args)
        expr(depth + 1, *a);
      break;
    }
    case ExprKind::Convert: {
      const auto &c = static_cast<const ConvertExpr &>(e);
      node(depth, c.toFloat ? "Convert float" : "Convert int", e);
      expr(depth + 1, *c.operand);
      break;
    }
    case ExprKind::Index: {
      const auto &i = static_cast<const IndexExpr &>(e);
      node(depth, "Index", e);
      expr(depth + 1, *i.base);
      expr(depth + 1, *i.index);
      break;
    }
    case ExprKind::Field: {
      const auto &f = static_cast<const FieldExpr &>(e);
      node(depth, "Field ." + f.field, e);
      expr(depth + 1, *f.base);
      break;
    }
    case ExprKind::ArrayLit: {
      node(depth, "ArrayLit", e);
      for (const ExprPtr &x : static_cast<const ArrayLitExpr &>(e).elements)
        expr(depth + 1, *x);
      break;
    }
    case ExprKind::ArrayRepeat: {
      const auto &r = static_cast<const ArrayRepeatExpr &>(e);
      node(depth, "ArrayRepeat " + std::to_string(r.count), e);
      expr(depth + 1, *r.value);
      break;
    }
    case ExprKind::StructLit: {
      const auto &s = static_cast<const StructLitExpr &>(e);
      node(depth, "StructLit " + s.name, e);
      for (const FieldInit &f : s.fields) {
        line(depth + 1, "Init " + f.name, f.span);
        expr(depth + 2, *f.value);
      }
      break;
    }
    }
  }

  void stmt(int depth, const Stmt &s) {
    switch (s.kind) {
    case StmtKind::Block:
      line(depth, "Block", s.span);
      for (const StmtPtr &child : static_cast<const BlockStmt &>(s).statements)
        stmt(depth + 1, *child);
      break;
    case StmtKind::VarDecl: {
      const auto &v = static_cast<const VarDeclStmt &>(s);
      std::string text = "VarDecl " + v.name;
      if (v.typeExpr)
        text += " : " + typeText(*v.typeExpr);
      line(depth, text, s.span);
      if (v.init)
        expr(depth + 1, *v.init);
      break;
    }
    case StmtKind::Assign: {
      const auto &a = static_cast<const AssignStmt &>(s);
      line(depth, "Assign", s.span);
      expr(depth + 1, *a.target);
      expr(depth + 1, *a.value);
      break;
    }
    case StmtKind::Call:
      line(depth, "CallStmt", s.span);
      expr(depth + 1, *static_cast<const CallStmt &>(s).call);
      break;
    case StmtKind::If: {
      const auto &i = static_cast<const IfStmt &>(s);
      line(depth, "If", s.span);
      for (const IfArm &arm : i.arms) {
        line(depth + 1, "Arm", arm.condition->span);
        expr(depth + 2, *arm.condition);
        stmt(depth + 2, *arm.body);
      }
      if (i.elseBody) {
        line(depth + 1, "Else", i.elseBody->span);
        stmt(depth + 2, *i.elseBody);
      }
      break;
    }
    case StmtKind::While: {
      const auto &w = static_cast<const WhileStmt &>(s);
      line(depth, "While", s.span);
      expr(depth + 1, *w.condition);
      stmt(depth + 1, *w.body);
      break;
    }
    case StmtKind::Return: {
      const auto &r = static_cast<const ReturnStmt &>(s);
      line(depth, "Return", s.span);
      if (r.value)
        expr(depth + 1, *r.value);
      break;
    }
    }
  }

  const SourceFile &source_;
  std::string out_;
};

} // namespace

std::string dumpAst(const SourceFile &source, const Program &program) {
  return Printer(source).run(program);
}

} // namespace wc
