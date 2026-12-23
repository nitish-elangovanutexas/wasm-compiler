#include "core/interp.h"

#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <type_traits>
#include <vector>

namespace wc {
namespace {

constexpr std::int64_t kIntMin = std::numeric_limits<std::int64_t>::min();
constexpr std::int64_t kIntMax = std::numeric_limits<std::int64_t>::max();

// One runtime value. Only the scalar matching the static type is meaningful.
// Aggregates hold their elements or fields, so copying a Value is exactly the
// language's value semantics.
struct Value {
  union {
    std::int64_t i = 0;
    double f;
    bool b;
  };
  std::vector<Value> elements;
};

struct Trap {
  TrapKind kind;
  std::uint32_t offset;
};
struct OutOfFuel {};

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

// The evaluator keeps its own stacks instead of recursing on the host's, so the
// deepest legal program needs no special thread. A Task is a syntax node that is
// part way through being evaluated: `step` says how far it has got, which in the
// recursive version would have been the position in the C++ function.
//
// Every expression task leaves exactly one value on values_ (a call without a
// result leaves an empty one), and every place task one pointer on places_.
struct Task {
  enum class Kind : std::uint8_t {
    Statement,  // A statement in a block.
    Body,       // The block of a function, loop or branch.
    Expression, // Pushes the value of `expr`.
    Place,      // Pushes the storage named by `expr`.
    Return,     // Ends the current call.
  };
  Kind kind;
  std::uint32_t step = 0;
  const Stmt *stmt = nullptr;
  const Expr *expr = nullptr;
};

struct Frame {
  std::vector<Value> vars;
  Value result;
  std::size_t returnTask = 0; // Index of this call's Return task.
  std::uint64_t words = 0;
};
// places_ points into Frame::vars, which must survive frames_ growing.
static_assert(std::is_nothrow_move_constructible_v<Frame>);

class Interpreter {
public:
  Interpreter(const Program &program, const OutputSink &out,
              const InterpOptions &options)
      : program_(program), out_(out), fuel_(options.fuel),
        limited_(options.fuel != 0) {}

  RunResult run() {
    RunResult result;
    try {
      tasks_.push_back({Task::Kind::Return});
      enter(program_.functions[static_cast<std::size_t>(program_.mainIndex)],
            0);
      while (!tasks_.empty())
        step();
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
  void burn() {
    if (limited_ && fuel_-- == 0)
      throw OutOfFuel{};
  }

  // Starts a call whose Return task is on top of the task stack and whose
  // `arguments` values are on top of the value stack.
  void enter(const FunctionDecl &f, std::size_t arguments) {
    burn();
    Frame frame;
    frame.vars.reserve(f.vars.size());
    auto first = values_.end() - static_cast<long>(arguments);
    for (auto it = first; it != values_.end(); ++it)
      frame.vars.push_back(std::move(*it));
    values_.erase(first, values_.end());
    frame.vars.resize(f.vars.size());
    frame.returnTask = tasks_.size() - 1;
    frame.words = f.frameWords;
    words_ += f.frameWords;
    frames_.push_back(std::move(frame));
    tasks_.push_back({Task::Kind::Body, 0, f.body.get()});
  }

  void step() {
    // A copy: pushing tasks moves the stack. next() and done() change the
    // original and must come before anything is pushed.
    const Task task = tasks_.back();
    switch (task.kind) {
    case Task::Kind::Statement:
      if (task.step == 0)
        burn();
      statement(*task.stmt, task.step);
      break;
    case Task::Kind::Body:
      block(static_cast<const BlockStmt &>(*task.stmt), task.step);
      break;
    case Task::Kind::Expression:
      expression(*task.expr, task.step);
      break;
    case Task::Kind::Place:
      place(*task.expr, task.step);
      break;
    case Task::Kind::Return: {
      Value result = std::move(frames_.back().result);
      words_ -= frames_.back().words;
      frames_.pop_back();
      values_.push_back(std::move(result));
      done();
      break;
    }
    }
  }

  void next() { ++tasks_.back().step; }
  void done() { tasks_.pop_back(); }

  void execute(const Stmt &s) {
    tasks_.push_back({Task::Kind::Statement, 0, &s});
  }
  void body(const BlockStmt &b) {
    tasks_.push_back({Task::Kind::Body, 0, &b});
  }

  // Asks for the value of `e`. Literals and variables are read at once and the
  // result is true: the caller, still the top task, may carry straight on.
  // Otherwise a task is pushed and the caller must return.
  bool evaluate(const Expr &e) {
    switch (e.kind) {
    case ExprKind::IntLit:
      values_.emplace_back().i = static_cast<const IntLitExpr &>(e).value;
      return true;
    case ExprKind::FloatLit:
      values_.emplace_back().f = static_cast<const FloatLitExpr &>(e).value;
      return true;
    case ExprKind::BoolLit:
      values_.emplace_back().b = static_cast<const BoolLitExpr &>(e).value;
      return true;
    case ExprKind::Var:
      values_.push_back(variable(static_cast<const VarExpr &>(e).var));
      return true;
    default:
      tasks_.push_back({Task::Kind::Expression, 0, nullptr, &e});
      return false;
    }
  }

  // The same for the storage named by `e`.
  bool locate(const Expr &e) {
    if (e.kind == ExprKind::Var) {
      places_.push_back(&variable(static_cast<const VarExpr &>(e).var));
      return true;
    }
    tasks_.push_back({Task::Kind::Place, 0, nullptr, &e});
    return false;
  }

  Value &variable(int index) {
    return frames_.back().vars[static_cast<std::size_t>(index)];
  }

  Value pop() {
    Value v = std::move(values_.back());
    values_.pop_back();
    return v;
  }

  // Replaces the `n` values on top of the stack with an aggregate of them.
  std::vector<Value> popElements(std::size_t n) {
    auto first = values_.end() - static_cast<long>(n);
    std::vector<Value> elements(std::make_move_iterator(first),
                                std::make_move_iterator(values_.end()));
    values_.erase(first, values_.end());
    return elements;
  }

  // ---- Statements ----

  void block(const BlockStmt &b, std::uint32_t at) {
    if (at == b.statements.size())
      return done();
    next();
    execute(*b.statements[at]);
  }

  void statement(const Stmt &s, std::uint32_t at) {
    switch (s.kind) {
    case StmtKind::Block:
      return block(static_cast<const BlockStmt &>(s), at);
    case StmtKind::VarDecl: {
      const auto &v = static_cast<const VarDeclStmt &>(s);
      // Without an initialiser the slot keeps whatever it held; the checker
      // guarantees it is assigned before being read.
      if (!v.init)
        return done();
      if (at == 0) {
        next();
        if (!evaluate(*v.init))
          return;
      }
      variable(v.var) = pop();
      return done();
    }
    case StmtKind::Assign: {
      const auto &a = static_cast<const AssignStmt &>(s);
      if (a.target->kind == ExprKind::Var) {
        if (at == 0) {
          next();
          if (!evaluate(*a.value))
            return;
        }
        variable(static_cast<const VarExpr &>(*a.target).var) = pop();
        return done();
      }
      // The place, including its bounds checks, comes before the value.
      if (at == 0) {
        next();
        if (!locate(*a.target))
          return;
      }
      if (at <= 1) {
        next();
        if (!evaluate(*a.value))
          return;
      }
      *places_.back() = pop();
      places_.pop_back();
      return done();
    }
    case StmtKind::Call:
      if (at == 0) {
        next();
        if (!evaluate(*static_cast<const CallStmt &>(s).call))
          return;
      }
      values_.pop_back();
      return done();
    case StmtKind::If: {
      // Step k has the condition of arm k - 1 to act on.
      const auto &i = static_cast<const IfStmt &>(s);
      for (std::size_t arm = at;; ++arm) {
        if (arm > 0 && pop().b) {
          done();
          return body(*i.arms[arm - 1].body);
        }
        if (arm == i.arms.size())
          break;
        next();
        if (!evaluate(*i.arms[arm].condition))
          return;
      }
      done();
      if (i.elseBody)
        body(*i.elseBody);
      return;
    }
    case StmtKind::While: {
      const auto &w = static_cast<const WhileStmt &>(s);
      if (at == 0) {
        next();
        if (!evaluate(*w.condition))
          return;
      }
      if (!pop().b)
        return done();
      burn();
      tasks_.back().step = 0;
      return body(*w.body);
    }
    case StmtKind::Return: {
      const auto &r = static_cast<const ReturnStmt &>(s);
      if (r.value) {
        if (at == 0) {
          next();
          if (!evaluate(*r.value))
            return;
        }
        frames_.back().result = pop();
      }
      // Abandon every statement of this call that is still in progress.
      tasks_.resize(frames_.back().returnTask + 1);
      return;
    }
    }
  }

  // ---- Places ----

  // The position of `index` in `e`'s array, after the bounds check.
  static std::size_t checkedIndex(const IndexExpr &e, std::int64_t index) {
    if (index < 0 || index >= std::int64_t{e.base->type->length})
      throw Trap{TrapKind::OutOfBounds, e.opOffset};
    return static_cast<std::size_t>(index);
  }

  // Storage named by a chain of Index and Field rooted at a variable. Nothing
  // evaluated afterwards can move it: expressions never assign variables.
  void place(const Expr &e, std::uint32_t at) {
    if (e.kind == ExprKind::Index) {
      const auto &i = static_cast<const IndexExpr &>(e);
      if (at == 0) {
        next();
        if (!locate(*i.base))
          return;
      }
      if (at <= 1) {
        next();
        if (!evaluate(*i.index))
          return;
      }
      std::size_t index = checkedIndex(i, pop().i);
      places_.back() = &places_.back()->elements[index];
      return done();
    }
    const auto &f = static_cast<const FieldExpr &>(e);
    if (at == 0) {
      next();
      if (!locate(*f.base))
        return;
    }
    places_.back() =
        &places_.back()->elements[static_cast<std::size_t>(f.fieldIndex)];
    done();
  }

  // ---- Expressions ----

  void expression(const Expr &e, std::uint32_t at) {
    switch (e.kind) {
    case ExprKind::IntLit:
    case ExprKind::FloatLit:
    case ExprKind::BoolLit:
    case ExprKind::Var:
      return; // evaluate() never makes a task for these.
    case ExprKind::Unary: {
      const auto &u = static_cast<const UnaryExpr &>(e);
      if (at == 0) {
        next();
        if (!evaluate(*u.operand))
          return;
      }
      unary(u, values_.back());
      return done();
    }
    case ExprKind::Binary:
      return binary(static_cast<const BinaryExpr &>(e), at);
    case ExprKind::Call:
      return call(static_cast<const CallExpr &>(e), at);
    case ExprKind::Convert: {
      const auto &c = static_cast<const ConvertExpr &>(e);
      if (at == 0) {
        next();
        if (!evaluate(*c.operand))
          return;
      }
      Value &v = values_.back();
      if (c.toFloat)
        v.f = static_cast<double>(v.i);
      else
        v.i = saturatingToInt(v.f);
      return done();
    }
    case ExprKind::Index:
    case ExprKind::Field:
      return part(e, at);
    case ExprKind::ArrayLit: {
      const auto &a = static_cast<const ArrayLitExpr &>(e);
      for (std::size_t k = at; k < a.elements.size(); ++k) {
        next();
        if (!evaluate(*a.elements[k]))
          return;
      }
      Value result;
      result.elements = popElements(a.elements.size());
      values_.push_back(std::move(result));
      return done();
    }
    case ExprKind::ArrayRepeat: {
      const auto &r = static_cast<const ArrayRepeatExpr &>(e);
      if (at == 0) {
        next();
        if (!evaluate(*r.value))
          return;
      }
      Value result;
      result.elements.assign(r.count, values_.back());
      values_.back() = std::move(result);
      return done();
    }
    case ExprKind::StructLit: {
      const auto &s = static_cast<const StructLitExpr &>(e);
      for (std::size_t k = at; k < s.fields.size(); ++k) {
        next();
        if (!evaluate(*s.fields[k].value))
          return;
      }
      // Evaluated as written, stored as declared.
      std::vector<Value> written = popElements(s.fields.size());
      Value result;
      result.elements.resize(s.fields.size());
      for (std::size_t k = 0; k < s.fields.size(); ++k)
        result.elements[static_cast<std::size_t>(s.fields[k].fieldIndex)] =
            std::move(written[k]);
      values_.push_back(std::move(result));
      return done();
    }
    }
  }

  // Reads an element or field.
  void part(const Expr &e, std::uint32_t at) {
    // Of a variable: copy only the part asked for.
    if (isPlace(e)) {
      if (at == 0) {
        next();
        if (!locate(e))
          return;
      }
      values_.push_back(*places_.back());
      places_.pop_back();
      return done();
    }
    // Of a temporary.
    if (e.kind == ExprKind::Index) {
      const auto &i = static_cast<const IndexExpr &>(e);
      if (at == 0) {
        next();
        if (!evaluate(*i.base))
          return;
      }
      if (at <= 1) {
        next();
        if (!evaluate(*i.index))
          return;
      }
      std::size_t index = checkedIndex(i, pop().i);
      Value element = std::move(values_.back().elements[index]);
      values_.back() = std::move(element);
      return done();
    }
    const auto &f = static_cast<const FieldExpr &>(e);
    if (at == 0) {
      next();
      if (!evaluate(*f.base))
        return;
    }
    Value field = std::move(
        values_.back().elements[static_cast<std::size_t>(f.fieldIndex)]);
    values_.back() = std::move(field);
    done();
  }

  // These read the operand's member and write the result's over it.
  static void unary(const UnaryExpr &u, Value &v) {
    if (u.op == UnaryOp::Not)
      v.b = !v.b;
    else if (u.type->kind == TypeKind::Float)
      v.f = -v.f;
    else
      v.i = wrap(0 - bits(v.i));
  }

  void binary(const BinaryExpr &b, std::uint32_t at) {
    if (at == 0) {
      next();
      if (!evaluate(*b.lhs))
        return;
    }
    if (b.op == BinaryOp::And || b.op == BinaryOp::Or) {
      // Either the left value decides, and is the result, or the right one is.
      if (values_.back().b == (b.op == BinaryOp::Or))
        return done();
      values_.pop_back();
      done();
      evaluate(*b.rhs);
      return;
    }
    if (at <= 1) {
      next();
      if (!evaluate(*b.rhs))
        return;
    }
    Value &rhs = values_.back();
    Value &lhs = values_[values_.size() - 2];
    switch (b.lhs->type->kind) {
    case TypeKind::Int:
      intOperation(b, lhs.i, rhs.i, lhs);
      break;
    case TypeKind::Float:
      floatOperation(b.op, lhs.f, rhs.f, lhs);
      break;
    default:
      lhs.b = b.op == BinaryOp::Eq ? lhs.b == rhs.b : lhs.b != rhs.b;
      break;
    }
    values_.pop_back();
    done();
  }

  static void intOperation(const BinaryExpr &b, std::int64_t l, std::int64_t r,
                           Value &out) {
    switch (b.op) {
    case BinaryOp::Add: out.i = wrap(bits(l) + bits(r)); return;
    case BinaryOp::Sub: out.i = wrap(bits(l) - bits(r)); return;
    case BinaryOp::Mul: out.i = wrap(bits(l) * bits(r)); return;
    case BinaryOp::Div:
      if (r == 0)
        throw Trap{TrapKind::DivByZero, b.opOffset};
      if (l == kIntMin && r == -1)
        throw Trap{TrapKind::IntOverflow, b.opOffset};
      out.i = l / r;
      return;
    case BinaryOp::Rem:
      if (r == 0)
        throw Trap{TrapKind::DivByZero, b.opOffset};
      // x % -1 is 0 for every x; C++ leaves INT_MIN % -1 undefined.
      out.i = r == -1 ? 0 : l % r;
      return;
    case BinaryOp::Eq: out.b = l == r; return;
    case BinaryOp::Ne: out.b = l != r; return;
    case BinaryOp::Lt: out.b = l < r; return;
    case BinaryOp::Le: out.b = l <= r; return;
    case BinaryOp::Gt: out.b = l > r; return;
    case BinaryOp::Ge: out.b = l >= r; return;
    case BinaryOp::And:
    case BinaryOp::Or: return;
    }
  }

  static void floatOperation(BinaryOp op, double l, double r, Value &out) {
    switch (op) {
    case BinaryOp::Add: out.f = l + r; return;
    case BinaryOp::Sub: out.f = l - r; return;
    case BinaryOp::Mul: out.f = l * r; return;
    case BinaryOp::Div: out.f = l / r; return;
    case BinaryOp::Eq: out.b = l == r; return;
    case BinaryOp::Ne: out.b = l != r; return;
    case BinaryOp::Lt: out.b = l < r; return;
    case BinaryOp::Le: out.b = l <= r; return;
    case BinaryOp::Gt: out.b = l > r; return;
    case BinaryOp::Ge: out.b = l >= r; return;
    case BinaryOp::Rem:
    case BinaryOp::And:
    case BinaryOp::Or: return;
    }
  }

  void call(const CallExpr &c, std::uint32_t at) {
    for (std::size_t argument = at; argument < c.args.size(); ++argument) {
      next();
      if (!evaluate(*c.args[argument]))
        return;
    }
    if (c.function == kPrintFunction) {
      print(*c.args[0]->type, values_.back());
      values_.back() = Value{};
      return done();
    }
    const FunctionDecl &f =
        program_.functions[static_cast<std::size_t>(c.function)];
    if (frames_.size() >= kMaxCallDepth ||
        words_ + f.frameWords > kMaxStackWords)
      throw Trap{TrapKind::StackOverflow, c.opOffset};
    // This task becomes the call's Return.
    tasks_.back() = {Task::Kind::Return};
    enter(f, c.args.size());
  }

  void print(const Type &type, const Value &v) {
    char buf[kFormatBufferSize + 1];
    std::size_t n = 0;
    switch (type.kind) {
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
  std::vector<Task> tasks_;
  std::vector<Value> values_;
  std::vector<Value *> places_;
  std::vector<Frame> frames_;
  std::uint64_t words_ = 0; // Frame words of the active calls.
};

} // namespace

RunResult interpret(const Program &program, const OutputSink &out,
                    const InterpOptions &options) {
  return Interpreter(program, out, options).run();
}

} // namespace wc
