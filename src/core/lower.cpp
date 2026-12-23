#include "core/lower.h"

#include <map>
#include <unordered_set>

namespace wc {
namespace {

using ir::BasicBlock;
using ir::Instr;
using ir::Opcode;
using ir::ResultKind;

class FunctionLowering {
public:
  FunctionLowering(const Program &program, const FunctionDecl &decl,
                   ir::Function &out)
      : program_(program), types_(*program.types), decl_(decl), f_(out) {}

  void run() {
    current_ = f_.addBlock();
    seal(current_);
    if (f_.result->isAggregate())
      resultAddress_ =
          emit(Opcode::ResultAddr, ResultKind::Address, f_.result);
    slotOf_.assign(decl_.vars.size(), kNoSlot);

    for (std::size_t i = 0; i < decl_.params.size(); ++i) {
      const Type *type = decl_.vars[i].type;
      bool aggregate = type->isAggregate();
      Instr *param = emit(Opcode::Param,
                          aggregate ? ResultKind::Address : ResultKind::Value,
                          type);
      param->index = static_cast<std::uint32_t>(i);
      // An aggregate parameter is a private, mutable copy.
      if (aggregate)
        emit(Opcode::Copy, {variableAddress(static_cast<int>(i)), param});
      else
        write(static_cast<int>(i), current_, param);
    }

    block(*decl_.body);
    // Only a void function can reach the end.
    if (current_)
      emit(Opcode::Ret, {});

    ir::computePreds(f_);
    ir::removeTrivialPhis(f_);
  }

private:
  static constexpr std::uint32_t kNoSlot = ~std::uint32_t{0};

  // ---- Emitting ----

  Instr *append(BasicBlock *b, Opcode op, ResultKind kind, const Type *type) {
    auto i = std::make_unique<Instr>();
    i->op = op;
    i->kind = kind;
    i->type = type;
    i->parent = b;
    Instr *raw = i.get();
    b->instrs.push_back(std::move(i));
    return raw;
  }
  Instr *emit(Opcode op, ResultKind kind, const Type *type,
              std::vector<Instr *> operands = {}) {
    Instr *i = append(current_, op, kind, type);
    i->operands = std::move(operands);
    return i;
  }
  // An instruction without a result.
  Instr *emit(Opcode op, std::vector<Instr *> operands) {
    return emit(op, ResultKind::None, types_.voidType(), std::move(operands));
  }
  Instr *value(Opcode op, const Type *type, std::vector<Instr *> operands) {
    return emit(op, ResultKind::Value, type, std::move(operands));
  }
  Instr *constant(const Type *type, std::int64_t v) {
    Instr *i = emit(Opcode::Const, ResultKind::Value, type);
    i->intValue = v;
    return i;
  }

  void jump(BasicBlock *to) {
    Instr *br = emit(Opcode::Br, {});
    br->targets = {to};
    to->preds.push_back(current_);
    current_ = nullptr;
  }
  void branch(Instr *condition, BasicBlock *then, BasicBlock *otherwise) {
    Instr *br = emit(Opcode::CondBr, {condition});
    br->targets = {then, otherwise};
    then->preds.push_back(current_);
    otherwise->preds.push_back(current_);
    current_ = nullptr;
  }

  // ---- SSA construction (Braun et al.) ----

  void write(int var, BasicBlock *b, Instr *v) { defs_[b][var] = v; }

  Instr *read(int var, BasicBlock *b) {
    auto &defs = defs_[b];
    auto it = defs.find(var);
    if (it != defs.end())
      return it->second;

    const Type *type = decl_.vars[static_cast<std::size_t>(var)].type;
    Instr *result;
    if (!sealed_.count(b)) {
      // More predecessors may come: leave the phi empty for now.
      result = newPhi(b, type);
      incomplete_[b].push_back({var, result});
    } else if (b->preds.size() == 1) {
      result = read(var, b->preds.front());
    } else {
      // Writing the phi first breaks cycles through loops.
      result = newPhi(b, type);
      write(var, b, result);
      fill(var, result, b);
    }
    write(var, b, result);
    return result;
  }

  Instr *newPhi(BasicBlock *b, const Type *type) {
    auto phi = std::make_unique<Instr>();
    phi->op = Opcode::Phi;
    phi->kind = ResultKind::Value;
    phi->type = type;
    phi->parent = b;
    Instr *raw = phi.get();
    auto at = b->instrs.begin();
    while (at != b->instrs.end() && (*at)->op == Opcode::Phi)
      ++at;
    b->instrs.insert(at, std::move(phi));
    return raw;
  }

  void fill(int var, Instr *phi, BasicBlock *b) {
    // Definite initialisation (checked earlier) means every path into `b`
    // defines `var`, so this never reaches the entry without a definition.
    for (BasicBlock *p : b->preds) {
      phi->operands.push_back(read(var, p));
      phi->incoming.push_back(p);
    }
  }

  // Declares that `b` will get no more predecessors.
  void seal(BasicBlock *b) {
    sealed_.insert(b);
    auto it = incomplete_.find(b);
    if (it == incomplete_.end())
      return;
    // Take the list first: filling a phi can add to incomplete_.
    std::vector<std::pair<int, Instr *>> pending = std::move(it->second);
    incomplete_.erase(it);
    for (auto &[var, phi] : pending)
      fill(var, phi, b);
  }

  // ---- Statements ----

  void block(const BlockStmt &b) {
    for (const StmtPtr &s : b.statements)
      statement(*s);
  }

  void statement(const Stmt &s) {
    switch (s.kind) {
    case StmtKind::Block:
      block(static_cast<const BlockStmt &>(s));
      break;
    case StmtKind::VarDecl: {
      const auto &v = static_cast<const VarDeclStmt &>(s);
      if (!v.init)
        break;
      if (v.init->type->isAggregate()) {
        Instr *source = address(*v.init);
        emit(Opcode::Copy, {variableAddress(v.var), source});
      } else {
        write(v.var, current_, scalar(*v.init));
      }
      break;
    }
    case StmtKind::Assign: {
      const auto &a = static_cast<const AssignStmt &>(s);
      if (a.target->kind == ExprKind::Var && a.target->type->isScalar()) {
        Instr *v = scalar(*a.value);
        write(static_cast<const VarExpr &>(*a.target).var, current_, v);
      } else {
        // The place, with its bounds checks, comes before the value.
        Instr *target = address(*a.target);
        store(target, *a.value);
      }
      break;
    }
    case StmtKind::Call:
      call(static_cast<const CallExpr &>(*static_cast<const CallStmt &>(s).call));
      break;
    case StmtKind::If:
      ifStatement(static_cast<const IfStmt &>(s));
      break;
    case StmtKind::While:
      whileStatement(static_cast<const WhileStmt &>(s));
      break;
    case StmtKind::Return: {
      const auto &r = static_cast<const ReturnStmt &>(s);
      if (!r.value) {
        emit(Opcode::Ret, {});
      } else if (f_.result->isAggregate()) {
        Instr *source = address(*r.value);
        emit(Opcode::Copy, {resultAddress_, source});
        emit(Opcode::Ret, {});
      } else {
        emit(Opcode::Ret, {scalar(*r.value)});
      }
      current_ = nullptr;
      break;
    }
    }
  }

  // Lowers the statements of a branch; returns its last block if control
  // falls out of it.
  BasicBlock *arm(BasicBlock *start, const BlockStmt &body) {
    current_ = start;
    block(body);
    return current_;
  }

  void ifStatement(const IfStmt &s) {
    std::vector<BasicBlock *> exits;
    for (std::size_t k = 0; k < s.arms.size(); ++k) {
      Instr *condition = scalar(*s.arms[k].condition);
      BasicBlock *then = f_.addBlock();
      BasicBlock *next = f_.addBlock();
      branch(condition, then, next);
      seal(then);
      seal(next);
      if (BasicBlock *end = arm(then, *s.arms[k].body))
        exits.push_back(end);
      current_ = next;
    }
    if (s.elseBody)
      block(*s.elseBody);
    if (current_)
      exits.push_back(current_);

    // If every branch returns there is nothing to join.
    current_ = nullptr;
    if (exits.empty())
      return;
    BasicBlock *join = f_.addBlock();
    for (BasicBlock *exit : exits) {
      current_ = exit;
      jump(join);
    }
    seal(join);
    current_ = join;
  }

  void whileStatement(const WhileStmt &s) {
    BasicBlock *header = f_.addBlock();
    jump(header);
    current_ = header; // Unsealed until the back edge exists.

    BasicBlock *body = f_.addBlock();
    BasicBlock *exit = nullptr;
    if (s.isInfinite()) {
      jump(body);
    } else {
      // The condition may itself create blocks (&&, ||).
      Instr *condition = scalar(*s.condition);
      exit = f_.addBlock();
      branch(condition, body, exit);
      seal(exit);
    }
    seal(body);
    if (BasicBlock *end = arm(body, *s.body)) {
      current_ = end;
      jump(header);
    }
    seal(header);
    current_ = exit;
  }

  // ---- Expressions ----

  std::uint32_t newSlot(const Type *type) {
    f_.slots.push_back(type);
    return static_cast<std::uint32_t>(f_.slots.size() - 1);
  }
  Instr *slotAddress(std::uint32_t slot) {
    Instr *i = emit(Opcode::SlotAddr, ResultKind::Address, f_.slots[slot]);
    i->index = slot;
    return i;
  }
  Instr *variableAddress(int var) {
    std::uint32_t &slot = slotOf_[static_cast<std::size_t>(var)];
    if (slot == kNoSlot)
      slot = newSlot(decl_.vars[static_cast<std::size_t>(var)].type);
    return slotAddress(slot);
  }

  Instr *fieldAddress(Instr *base, int field, const Type *type) {
    Instr *i = emit(Opcode::FieldAddr, ResultKind::Address, type, {base});
    i->index = static_cast<std::uint32_t>(field);
    return i;
  }
  Instr *elementAddress(Instr *base, Instr *index, std::uint32_t offset) {
    Instr *i = emit(Opcode::ElemAddr, ResultKind::Address,
                    base->type->element, {base, index});
    i->offset = offset;
    return i;
  }

  // Evaluates `e` into the storage at `target`.
  void store(Instr *target, const Expr &e) {
    if (e.type->isAggregate()) {
      Instr *source = address(e);
      emit(Opcode::Copy, {target, source});
    } else {
      Instr *v = scalar(e);
      emit(Opcode::Store, {target, v});
    }
  }

  // The address of an expression's storage. Variables and their parts are not
  // copied: nothing inside an expression can change a variable. Other
  // aggregates are built in a temporary slot.
  Instr *address(const Expr &e) {
    switch (e.kind) {
    case ExprKind::Var:
      return variableAddress(static_cast<const VarExpr &>(e).var);
    case ExprKind::Index: {
      const auto &i = static_cast<const IndexExpr &>(e);
      Instr *base = address(*i.base);
      Instr *index = scalar(*i.index);
      return elementAddress(base, index, i.opOffset);
    }
    case ExprKind::Field: {
      const auto &f = static_cast<const FieldExpr &>(e);
      Instr *base = address(*f.base);
      return fieldAddress(base, f.fieldIndex, f.type);
    }
    case ExprKind::Call:
      return call(static_cast<const CallExpr &>(e));
    case ExprKind::ArrayLit: {
      const auto &a = static_cast<const ArrayLitExpr &>(e);
      std::uint32_t slot = newSlot(e.type);
      for (std::size_t k = 0; k < a.elements.size(); ++k) {
        Instr *index = constant(types_.intType(), static_cast<std::int64_t>(k));
        Instr *element = elementAddress(slotAddress(slot), index, e.opOffset);
        store(element, *a.elements[k]);
      }
      return slotAddress(slot);
    }
    case ExprKind::ArrayRepeat: {
      const auto &r = static_cast<const ArrayRepeatExpr &>(e);
      std::uint32_t slot = newSlot(e.type);
      Instr *element = r.value->type->isAggregate() ? address(*r.value)
                                                    : scalar(*r.value);
      emit(Opcode::Splat, {slotAddress(slot), element});
      return slotAddress(slot);
    }
    case ExprKind::StructLit: {
      const auto &s = static_cast<const StructLitExpr &>(e);
      std::uint32_t slot = newSlot(e.type);
      const StructInfo &info = types_.structAt(e.type->structIndex);
      for (const FieldInit &init : s.fields) {
        const Type *type =
            info.fields[static_cast<std::size_t>(init.fieldIndex)].type;
        Instr *field = fieldAddress(slotAddress(slot), init.fieldIndex, type);
        store(field, *init.value);
      }
      return slotAddress(slot);
    }
    default:
      return nullptr; // Not an aggregate expression.
    }
  }

  Instr *scalar(const Expr &e) {
    switch (e.kind) {
    case ExprKind::IntLit:
      return constant(e.type, static_cast<const IntLitExpr &>(e).value);
    case ExprKind::BoolLit:
      return constant(e.type, static_cast<const BoolLitExpr &>(e).value);
    case ExprKind::FloatLit: {
      Instr *i = emit(Opcode::Const, ResultKind::Value, e.type);
      i->floatValue = static_cast<const FloatLitExpr &>(e).value;
      return i;
    }
    case ExprKind::Var:
      return read(static_cast<const VarExpr &>(e).var, current_);
    case ExprKind::Unary: {
      const auto &u = static_cast<const UnaryExpr &>(e);
      Instr *v = scalar(*u.operand);
      Opcode op = u.op == UnaryOp::Not                 ? Opcode::Not
                  : e.type->kind == TypeKind::Float ? Opcode::FNeg
                                                       : Opcode::Neg;
      return value(op, e.type, {v});
    }
    case ExprKind::Binary:
      return binary(static_cast<const BinaryExpr &>(e));
    case ExprKind::Convert: {
      const auto &c = static_cast<const ConvertExpr &>(e);
      Instr *v = scalar(*c.operand);
      return value(c.toFloat ? Opcode::IntToFloat : Opcode::FloatToInt, e.type,
                   {v});
    }
    case ExprKind::Call:
      return call(static_cast<const CallExpr &>(e));
    case ExprKind::Index:
    case ExprKind::Field: {
      Instr *from = address(e);
      return value(Opcode::Load, e.type, {from});
    }
    default:
      return nullptr; // Not a scalar expression.
    }
  }

  static Opcode opcode(BinaryOp op, bool isFloat) {
    switch (op) {
    case BinaryOp::Add: return isFloat ? Opcode::FAdd : Opcode::Add;
    case BinaryOp::Sub: return isFloat ? Opcode::FSub : Opcode::Sub;
    case BinaryOp::Mul: return isFloat ? Opcode::FMul : Opcode::Mul;
    case BinaryOp::Div: return isFloat ? Opcode::FDiv : Opcode::SDiv;
    case BinaryOp::Rem: return Opcode::SRem;
    case BinaryOp::Eq: return Opcode::Eq;
    case BinaryOp::Ne: return Opcode::Ne;
    case BinaryOp::Lt: return Opcode::Lt;
    case BinaryOp::Le: return Opcode::Le;
    case BinaryOp::Gt: return Opcode::Gt;
    default: return Opcode::Ge;
    }
  }

  Instr *binary(const BinaryExpr &b) {
    if (b.op == BinaryOp::And || b.op == BinaryOp::Or)
      return shortCircuit(b);
    Instr *lhs = scalar(*b.lhs);
    Instr *rhs = scalar(*b.rhs);
    Instr *i = value(opcode(b.op, b.lhs->type->kind == TypeKind::Float),
                     b.type, {lhs, rhs});
    i->offset = b.opOffset;
    return i;
  }

  // a && b:  a ? b : false.    a || b:  a ? true : b.
  Instr *shortCircuit(const BinaryExpr &b) {
    bool isAnd = b.op == BinaryOp::And;
    Instr *lhs = scalar(*b.lhs);
    Instr *decided = constant(b.type, isAnd ? 0 : 1);
    BasicBlock *from = current_;
    BasicBlock *other = f_.addBlock();
    BasicBlock *join = f_.addBlock();
    branch(lhs, isAnd ? other : join, isAnd ? join : other);
    seal(other);

    current_ = other;
    Instr *rhs = scalar(*b.rhs);
    BasicBlock *end = current_;
    jump(join);
    seal(join);

    current_ = join;
    Instr *phi = newPhi(join, b.type);
    phi->operands = {decided, rhs};
    phi->incoming = {from, end};
    return phi;
  }

  // Returns the scalar result, or the address of an aggregate result, or null.
  Instr *call(const CallExpr &c) {
    if (c.function == kPrintFunction) {
      emit(Opcode::Print, {scalar(*c.args[0])});
      return nullptr;
    }
    const auto index = static_cast<std::size_t>(c.function);
    const FunctionDecl &callee = program_.functions[index];

    std::vector<Instr *> args;
    for (const ExprPtr &a : c.args)
      args.push_back(a->type->isAggregate() ? address(*a) : scalar(*a));

    // The result goes to a fresh slot, so it cannot alias an argument.
    Instr *result = nullptr;
    if (callee.result->isAggregate()) {
      result = slotAddress(newSlot(callee.result));
      args.insert(args.begin(), result);
    }

    Instr *enter = emit(Opcode::Enter, {});
    enter->words = callee.frameWords;
    enter->offset = c.opOffset;
    bool scalarResult = callee.result->isScalar();
    Instr *i = emit(Opcode::Call,
                    scalarResult ? ResultKind::Value : ResultKind::None,
                    callee.result, std::move(args));
    i->index = static_cast<std::uint32_t>(index);
    i->offset = c.opOffset;
    emit(Opcode::Leave, {})->words = callee.frameWords;
    return scalarResult ? i : result;
  }

  const Program &program_;
  TypeContext &types_;
  const FunctionDecl &decl_;
  ir::Function &f_;

  BasicBlock *current_ = nullptr; // Null after a return.
  Instr *resultAddress_ = nullptr;
  std::vector<std::uint32_t> slotOf_; // Per variable; aggregates only.
  std::unordered_map<BasicBlock *, std::map<int, Instr *>> defs_;
  std::unordered_set<BasicBlock *> sealed_;
  std::unordered_map<BasicBlock *, std::vector<std::pair<int, Instr *>>>
      incomplete_;
};

} // namespace

ir::Module lower(const Program &program) {
  ir::Module m;
  m.types = program.types.get();
  m.main = static_cast<std::size_t>(program.mainIndex);
  // Signatures first: calls refer to functions defined later.
  for (const FunctionDecl &decl : program.functions) {
    auto f = std::make_unique<ir::Function>();
    f->name = decl.name;
    for (std::size_t i = 0; i < decl.params.size(); ++i)
      f->params.push_back(decl.vars[i].type);
    f->result = decl.result;
    f->frameWords = decl.frameWords;
    m.functions.push_back(std::move(f));
  }
  for (std::size_t i = 0; i < program.functions.size(); ++i)
    FunctionLowering(program, program.functions[i], *m.functions[i]).run();
  return m;
}

} // namespace wc
