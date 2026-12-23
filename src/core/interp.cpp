#include "core/interp.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace wc {
namespace {

constexpr std::int64_t kIntMin = std::numeric_limits<std::int64_t>::min();
constexpr std::int64_t kIntMax = std::numeric_limits<std::int64_t>::max();

// One runtime value. Only the member matching the static type is meaningful.
// Aggregates hold their elements or fields, so copying a Value is exactly the
// language's value semantics.
struct Value {
  std::int64_t i = 0;
  double f = 0;
  bool b = false;
  std::vector<Value> elements;
};

struct Trap {
  TrapKind kind;
  std::uint32_t offset;
};
struct OutOfFuel {};

Value makeInt(std::int64_t v) {
  Value r;
  r.i = v;
  return r;
}
Value makeFloat(double v) {
  Value r;
  r.f = v;
  return r;
}
Value makeBool(bool v) {
  Value r;
  r.b = v;
  return r;
}

std::int64_t wrap(std::uint64_t v) { return static_cast<std::int64_t>(v); }
std::uint64_t bits(std::int64_t v) { return static_cast<std::uint64_t>(v); }

std::int64_t saturatingToInt(double v) {
  if (std::isnan(v))
    return 0;
  if (v >= 9223372036854775808.0) // 2^63
    return kIntMax;
  if (v <= -9223372036854775808.0)
    return kIntMin;
  return static_cast<std::int64_t>(v);
}

bool isPlace(const Expr &e) {
  switch (e.kind) {
  case ExprKind::Var:
    return true;
  case ExprKind::Index:
    return isPlace(*static_cast<const IndexExpr &>(e).base);
  case ExprKind::Field:
    return isPlace(*static_cast<const FieldExpr &>(e).base);
  default:
    return false;
  }
}

class Interpreter {
public:
  Interpreter(const Program &program, const OutputSink &out,
              const InterpOptions &options)
      : program_(program), out_(out), fuel_(options.fuel),
        limited_(options.fuel != 0) {}

  RunResult run() {
    RunResult result;
    try {
      const FunctionDecl &main =
          program_.functions[static_cast<std::size_t>(program_.mainIndex)];
      invoke(main, {});
    } catch (const Trap &trap) {
      result.status = RunResult::Status::Trapped;
      result.trap = trap.kind;
      result.offset = trap.offset;
    } catch (const OutOfFuel &) {
      result.status = RunResult::Status::OutOfFuel;
    }
    return result;
  }

private:
  struct Frame {
    std::vector<Value> vars;
    Value result;
  };

  void burn() {
    if (limited_ && fuel_-- == 0)
      throw OutOfFuel{};
  }

  Value invoke(const FunctionDecl &f, std::vector<Value> args) {
    burn();
    Frame frame;
    frame.vars = std::move(args);
    frame.vars.resize(f.vars.size());

    Frame *caller = frame_;
    frame_ = &frame;
    ++depth_;
    words_ += f.frameWords;
    execute(*f.body);
    words_ -= f.frameWords;
    --depth_;
    frame_ = caller;
    return std::move(frame.result);
  }

  // ---- Statements: each returns true if a `return` was executed. ----

  bool execute(const BlockStmt &block) {
    for (const StmtPtr &s : block.statements)
      if (execute(*s))
        return true;
    return false;
  }

  bool execute(const Stmt &s) {
    burn();
    switch (s.kind) {
    case StmtKind::Block:
      return execute(static_cast<const BlockStmt &>(s));
    case StmtKind::VarDecl: {
      const auto &v = static_cast<const VarDeclStmt &>(s);
      // Without an initialiser the slot keeps whatever it held; the checker
      // guarantees it is assigned before being read.
      if (v.init)
        variable(v.var) = evaluate(*v.init);
      return false;
    }
    case StmtKind::Assign: {
      const auto &a = static_cast<const AssignStmt &>(s);
      if (a.target->kind == ExprKind::Var) {
        Value value = evaluate(*a.value);
        variable(static_cast<const VarExpr &>(*a.target).var) = std::move(value);
      } else {
        // The place, including its bounds checks, comes before the value.
        Value *target = place(*a.target);
        *target = evaluate(*a.value);
      }
      return false;
    }
    case StmtKind::Call:
      evaluate(*static_cast<const CallStmt &>(s).call);
      return false;
    case StmtKind::If: {
      const auto &i = static_cast<const IfStmt &>(s);
      for (const IfArm &arm : i.arms)
        if (evaluate(*arm.condition).b)
          return execute(*arm.body);
      return i.elseBody && execute(*i.elseBody);
    }
    case StmtKind::While: {
      const auto &w = static_cast<const WhileStmt &>(s);
      while (evaluate(*w.condition).b) {
        burn();
        if (execute(*w.body))
          return true;
      }
      return false;
    }
    case StmtKind::Return: {
      const auto &r = static_cast<const ReturnStmt &>(s);
      if (r.value)
        frame_->result = evaluate(*r.value);
      return true;
    }
    }
    return false;
  }

  // ---- Expressions ----

  Value &variable(int index) {
    return frame_->vars[static_cast<std::size_t>(index)];
  }

  // Evaluates an index and checks it against the length of `array`.
  std::size_t checkedIndex(const IndexExpr &e) {
    std::int64_t index = evaluate(*e.index).i;
    if (index < 0 || index >= std::int64_t{e.base->type->length})
      throw Trap{TrapKind::OutOfBounds, e.opOffset};
    return static_cast<std::size_t>(index);
  }

  // Storage named by a chain of Index and Field rooted at a variable. Nothing
  // evaluated afterwards can move it: expressions never assign variables.
  Value *place(const Expr &e) {
    switch (e.kind) {
    case ExprKind::Var:
      return &variable(static_cast<const VarExpr &>(e).var);
    case ExprKind::Index: {
      const auto &i = static_cast<const IndexExpr &>(e);
      Value *base = place(*i.base);
      return &base->elements[checkedIndex(i)];
    }
    default: {
      const auto &f = static_cast<const FieldExpr &>(e);
      Value *base = place(*f.base);
      return &base->elements[static_cast<std::size_t>(f.fieldIndex)];
    }
    }
  }

  Value evaluate(const Expr &e) {
    switch (e.kind) {
    case ExprKind::IntLit:
      return makeInt(static_cast<const IntLitExpr &>(e).value);
    case ExprKind::FloatLit:
      return makeFloat(static_cast<const FloatLitExpr &>(e).value);
    case ExprKind::BoolLit:
      return makeBool(static_cast<const BoolLitExpr &>(e).value);
    case ExprKind::Var:
      return variable(static_cast<const VarExpr &>(e).var);
    case ExprKind::Unary:
      return unary(static_cast<const UnaryExpr &>(e));
    case ExprKind::Binary:
      return binary(static_cast<const BinaryExpr &>(e));
    case ExprKind::Call:
      return call(static_cast<const CallExpr &>(e));
    case ExprKind::Convert: {
      const auto &c = static_cast<const ConvertExpr &>(e);
      Value v = evaluate(*c.operand);
      return c.toFloat ? makeFloat(static_cast<double>(v.i))
                       : makeInt(saturatingToInt(v.f));
    }
    case ExprKind::Index: {
      if (isPlace(e))
        return *place(e);
      const auto &i = static_cast<const IndexExpr &>(e);
      Value base = evaluate(*i.base);
      return std::move(base.elements[checkedIndex(i)]);
    }
    case ExprKind::Field: {
      if (isPlace(e))
        return *place(e);
      const auto &f = static_cast<const FieldExpr &>(e);
      Value base = evaluate(*f.base);
      return std::move(base.elements[static_cast<std::size_t>(f.fieldIndex)]);
    }
    case ExprKind::ArrayLit: {
      Value result;
      for (const ExprPtr &x : static_cast<const ArrayLitExpr &>(e).elements)
        result.elements.push_back(evaluate(*x));
      return result;
    }
    case ExprKind::ArrayRepeat: {
      const auto &r = static_cast<const ArrayRepeatExpr &>(e);
      Value element = evaluate(*r.value);
      Value result;
      result.elements.assign(r.count, element);
      return result;
    }
    case ExprKind::StructLit: {
      const auto &s = static_cast<const StructLitExpr &>(e);
      Value result;
      result.elements.resize(s.fields.size());
      for (const FieldInit &f : s.fields)
        result.elements[static_cast<std::size_t>(f.fieldIndex)] =
            evaluate(*f.value);
      return result;
    }
    }
    return {};
  }

  Value unary(const UnaryExpr &u) {
    Value v = evaluate(*u.operand);
    if (u.op == UnaryOp::Not)
      return makeBool(!v.b);
    if (u.type->kind == TypeKind::Float)
      return makeFloat(-v.f);
    return makeInt(wrap(0 - bits(v.i)));
  }

  Value binary(const BinaryExpr &b) {
    if (b.op == BinaryOp::And)
      return makeBool(evaluate(*b.lhs).b && evaluate(*b.rhs).b);
    if (b.op == BinaryOp::Or)
      return makeBool(evaluate(*b.lhs).b || evaluate(*b.rhs).b);

    Value lhs = evaluate(*b.lhs);
    Value rhs = evaluate(*b.rhs);
    switch (b.lhs->type->kind) {
    case TypeKind::Int:
      return intOperation(b, lhs.i, rhs.i);
    case TypeKind::Float:
      return floatOperation(b.op, lhs.f, rhs.f);
    default:
      return makeBool(b.op == BinaryOp::Eq ? lhs.b == rhs.b : lhs.b != rhs.b);
    }
  }

  static Value intOperation(const BinaryExpr &b, std::int64_t l,
                            std::int64_t r) {
    switch (b.op) {
    case BinaryOp::Add: return makeInt(wrap(bits(l) + bits(r)));
    case BinaryOp::Sub: return makeInt(wrap(bits(l) - bits(r)));
    case BinaryOp::Mul: return makeInt(wrap(bits(l) * bits(r)));
    case BinaryOp::Div:
      if (r == 0)
        throw Trap{TrapKind::DivByZero, b.opOffset};
      if (l == kIntMin && r == -1)
        throw Trap{TrapKind::IntOverflow, b.opOffset};
      return makeInt(l / r);
    case BinaryOp::Rem:
      if (r == 0)
        throw Trap{TrapKind::DivByZero, b.opOffset};
      // x % -1 is 0 for every x; C++ leaves INT_MIN % -1 undefined.
      return makeInt(r == -1 ? 0 : l % r);
    case BinaryOp::Eq: return makeBool(l == r);
    case BinaryOp::Ne: return makeBool(l != r);
    case BinaryOp::Lt: return makeBool(l < r);
    case BinaryOp::Le: return makeBool(l <= r);
    case BinaryOp::Gt: return makeBool(l > r);
    case BinaryOp::Ge: return makeBool(l >= r);
    case BinaryOp::And:
    case BinaryOp::Or: break;
    }
    return {};
  }

  static Value floatOperation(BinaryOp op, double l, double r) {
    switch (op) {
    case BinaryOp::Add: return makeFloat(l + r);
    case BinaryOp::Sub: return makeFloat(l - r);
    case BinaryOp::Mul: return makeFloat(l * r);
    case BinaryOp::Div: return makeFloat(l / r);
    case BinaryOp::Eq: return makeBool(l == r);
    case BinaryOp::Ne: return makeBool(l != r);
    case BinaryOp::Lt: return makeBool(l < r);
    case BinaryOp::Le: return makeBool(l <= r);
    case BinaryOp::Gt: return makeBool(l > r);
    case BinaryOp::Ge: return makeBool(l >= r);
    case BinaryOp::Rem:
    case BinaryOp::And:
    case BinaryOp::Or: break;
    }
    return {};
  }

  Value call(const CallExpr &c) {
    if (c.function == kPrintFunction) {
      print(*c.args[0]);
      return {};
    }
    const FunctionDecl &f =
        program_.functions[static_cast<std::size_t>(c.function)];
    std::vector<Value> args;
    args.reserve(c.args.size());
    for (const ExprPtr &a : c.args)
      args.push_back(evaluate(*a));
    if (depth_ >= kMaxCallDepth || words_ + f.frameWords > kMaxStackWords)
      throw Trap{TrapKind::StackOverflow, c.opOffset};
    return invoke(f, std::move(args));
  }

  void print(const Expr &argument) {
    Value v = evaluate(argument);
    char buf[kFormatBufferSize + 1];
    std::size_t n = 0;
    switch (argument.type->kind) {
    case TypeKind::Int:
      n = formatInt(v.i, buf);
      break;
    case TypeKind::Float:
      n = formatFloat(v.f, buf);
      break;
    default: {
      std::string_view text = v.b ? "true" : "false";
      n = text.copy(buf, text.size());
      break;
    }
    }
    buf[n++] = '\n';
    out_(std::string_view(buf, n));
  }

  const Program &program_;
  const OutputSink &out_;
  std::uint64_t fuel_;
  bool limited_;
  Frame *frame_ = nullptr;
  std::uint32_t depth_ = 0;
  std::uint64_t words_ = 0;
};

} // namespace

RunResult interpret(const Program &program, const OutputSink &out,
                    const InterpOptions &options) {
  return Interpreter(program, out, options).run();
}

} // namespace wc
