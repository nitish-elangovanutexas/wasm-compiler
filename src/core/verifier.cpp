#include "core/verifier.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#include "core/dominators.h"

namespace wc::ir {
namespace {

class Verifier {
public:
  Verifier(const Module &m, const Function &f) : module_(m), function_(f) {}

  std::string run() {
    if (function_.blocks.empty())
      return fail("has no blocks");
    if (!structure())
      return error_;
    DominatorTree dom(function_);
    if (dom.order().size() != function_.blocks.size())
      return fail("has an unreachable block");
    if (!operands(dom))
      return error_;
    if (!balance(dom))
      return error_;
    return {};
  }

private:
  std::string fail(const std::string &what) {
    if (error_.empty())
      error_ = "function @" + function_.name + " " + what;
    return error_;
  }
  bool bad(const Instr &i, const std::string &what) {
    fail(std::string("instruction '") + name(i.op) + "' in block " +
         std::to_string(i.parent ? i.parent->id : 0) + ": " + what);
    return false;
  }

  // Terminators, phi placement, predecessor lists and ownership.
  bool structure() {
    std::unordered_set<const BasicBlock *> blocks;
    for (const auto &b : function_.blocks)
      blocks.insert(b.get());

    std::unordered_map<const BasicBlock *, std::vector<const BasicBlock *>>
        preds;
    for (const auto &b : function_.blocks) {
      if (!b->terminator())
        return fail("has a block without a terminator"), false;
      bool phisDone = false;
      for (std::size_t k = 0; k < b->instrs.size(); ++k) {
        const Instr &i = *b->instrs[k];
        if (i.parent != b.get())
          return bad(i, "wrong parent block");
        if (i.isTerminator() && k + 1 != b->instrs.size())
          return bad(i, "terminator in the middle of a block");
        if (i.op != Opcode::Phi)
          phisDone = true;
        else if (phisDone)
          return bad(i, "phi after a non-phi");
        position_[&i] = k;
      }
      Instr *t = b->terminator();
      std::size_t wanted = t->op == Opcode::Br       ? 1
                           : t->op == Opcode::CondBr ? 2
                                                     : 0;
      if (t->targets.size() != wanted)
        return bad(*t, "wrong number of targets");
      for (const BasicBlock *s : t->targets) {
        if (!blocks.count(s))
          return bad(*t, "target is not in this function");
        auto &list = preds[s];
        if (std::find(list.begin(), list.end(), b.get()) == list.end())
          list.push_back(b.get());
      }
    }

    for (const auto &b : function_.blocks) {
      std::vector<const BasicBlock *> expected = preds[b.get()];
      std::vector<const BasicBlock *> actual(b->preds.begin(), b->preds.end());
      std::sort(expected.begin(), expected.end());
      std::sort(actual.begin(), actual.end());
      if (expected != actual)
        return fail("has a stale predecessor list"), false;
      if (b.get() == function_.entry() && !expected.empty())
        return fail("has an edge into the entry block"), false;
      for (const auto &i : b->instrs) {
        if (i->op != Opcode::Phi)
          break;
        std::vector<const BasicBlock *> incoming(i->incoming.begin(),
                                                 i->incoming.end());
        std::sort(incoming.begin(), incoming.end());
        if (incoming != expected || i->operands.size() != incoming.size())
          return bad(*i, "phi entries do not match the predecessors");
      }
    }
    return true;
  }

  // Every operand is defined in this function, dominates its use and has the
  // right kind and type.
  bool operands(const DominatorTree &dom) {
    for (const auto &b : function_.blocks)
      for (const auto &owned : b->instrs) {
        const Instr &i = *owned;
        for (std::size_t k = 0; k < i.operands.size(); ++k) {
          const Instr *v = i.operands[k];
          if (!position_.count(v))
            return bad(i, "operand is not defined in this function");
          if (v->kind == ResultKind::None)
            return bad(i, "operand has no value");
          if (i.op == Opcode::Phi) {
            if (!dom.dominates(v->parent, i.incoming[k]))
              return bad(i, "operand does not dominate the incoming edge");
          } else if (v->parent == i.parent) {
            if (position_.at(v) >= position_.at(&i))
              return bad(i, "operand is used before it is defined");
          } else if (!dom.dominates(v->parent, i.parent)) {
            return bad(i, "operand does not dominate its use");
          }
        }
        if (!types(i))
          return false;
      }
    return true;
  }

  static bool isScalarValue(const Instr *v) {
    return v->kind == ResultKind::Value && v->type->isScalar();
  }
  static bool is(const Instr *v, TypeKind kind) {
    return v->kind == ResultKind::Value && v->type->kind == kind;
  }
  static bool isAddress(const Instr *v) { return v->kind == ResultKind::Address; }

  bool types(const Instr &i) {
    const auto &ops = i.operands;
    auto count = [&](std::size_t n) { return ops.size() == n; };
    auto result = [&](TypeKind kind) {
      return i.kind == ResultKind::Value && i.type && i.type->kind == kind;
    };
    auto check = [&](bool ok) { return ok || bad(i, "ill-typed"); };

    switch (i.op) {
    case Opcode::Const:
      return check(count(0) && i.kind == ResultKind::Value &&
                   i.type->isScalar());
    case Opcode::Param:
      return check(count(0) && i.index < function_.params.size() &&
                   i.type == function_.params[i.index] &&
                   i.kind == (i.type->isAggregate() ? ResultKind::Address
                                                    : ResultKind::Value) &&
                   i.parent == function_.entry());
    case Opcode::ResultAddr:
      return check(count(0) && function_.result->isAggregate() &&
                   i.type == function_.result && isAddress(&i) &&
                   i.parent == function_.entry());
    case Opcode::Phi: {
      bool same = i.kind == ResultKind::Value;
      for (const Instr *v : ops)
        same = same && v->kind == ResultKind::Value && v->type == i.type;
      return check(same && !ops.empty());
    }
    case Opcode::Add:
    case Opcode::Sub:
    case Opcode::Mul:
    case Opcode::SDiv:
    case Opcode::SRem:
      return check(count(2) && result(TypeKind::Int) &&
                   is(ops[0], TypeKind::Int) && is(ops[1], TypeKind::Int));
    case Opcode::Neg:
      return check(count(1) && result(TypeKind::Int) &&
                   is(ops[0], TypeKind::Int));
    case Opcode::FAdd:
    case Opcode::FSub:
    case Opcode::FMul:
    case Opcode::FDiv:
      return check(count(2) && result(TypeKind::Float) &&
                   is(ops[0], TypeKind::Float) && is(ops[1], TypeKind::Float));
    case Opcode::FNeg:
      return check(count(1) && result(TypeKind::Float) &&
                   is(ops[0], TypeKind::Float));
    case Opcode::Eq:
    case Opcode::Ne:
    case Opcode::Lt:
    case Opcode::Le:
    case Opcode::Gt:
    case Opcode::Ge:
      return check(count(2) && result(TypeKind::Bool) &&
                   isScalarValue(ops[0]) && isScalarValue(ops[1]) &&
                   ops[0]->type == ops[1]->type &&
                   (i.op == Opcode::Eq || i.op == Opcode::Ne ||
                    ops[0]->type->kind != TypeKind::Bool));
    case Opcode::Not:
      return check(count(1) && result(TypeKind::Bool) &&
                   is(ops[0], TypeKind::Bool));
    case Opcode::IntToFloat:
      return check(count(1) && result(TypeKind::Float) &&
                   is(ops[0], TypeKind::Int));
    case Opcode::FloatToInt:
      return check(count(1) && result(TypeKind::Int) &&
                   is(ops[0], TypeKind::Float));
    case Opcode::SlotAddr:
      return check(count(0) && isAddress(&i) &&
                   i.index < function_.slots.size() &&
                   i.type == function_.slots[i.index]);
    case Opcode::FieldAddr: {
      if (!check(count(1) && isAddress(&i) && isAddress(ops[0]) &&
                 ops[0]->type->kind == TypeKind::Struct))
        return false;
      const StructInfo &s = module_.types->structAt(ops[0]->type->structIndex);
      return check(i.index < s.fields.size() &&
                   i.type == s.fields[i.index].type);
    }
    case Opcode::ElemAddr:
      return check(count(2) && isAddress(&i) && isAddress(ops[0]) &&
                   ops[0]->type->kind == TypeKind::Array &&
                   is(ops[1], TypeKind::Int) && i.type == ops[0]->type->element);
    case Opcode::Load:
      return check(count(1) && isAddress(ops[0]) && i.type->isScalar() &&
                   i.kind == ResultKind::Value && ops[0]->type == i.type);
    case Opcode::Store:
      return check(count(2) && i.kind == ResultKind::None &&
                   isAddress(ops[0]) && isScalarValue(ops[1]) &&
                   ops[0]->type == ops[1]->type);
    case Opcode::Copy:
      return check(count(2) && isAddress(ops[0]) && isAddress(ops[1]) &&
                   ops[0]->type == ops[1]->type &&
                   ops[0]->type->isAggregate());
    case Opcode::Splat: {
      if (!check(count(2) && isAddress(ops[0]) &&
                 ops[0]->type->kind == TypeKind::Array))
        return false;
      const Type *element = ops[0]->type->element;
      return check(ops[1]->type == element &&
                   isAddress(ops[1]) == element->isAggregate());
    }
    case Opcode::Enter:
    case Opcode::Check:
    case Opcode::Leave:
      return check(count(0) && i.kind == ResultKind::None);
    case Opcode::Call: {
      if (!check(i.index < module_.functions.size()))
        return false;
      const Function &callee = *module_.functions[i.index];
      std::size_t first = callee.result->isAggregate() ? 1 : 0;
      if (!check(ops.size() == callee.params.size() + first))
        return false;
      if (first && !check(isAddress(ops[0]) && ops[0]->type == callee.result))
        return false;
      for (std::size_t k = 0; k < callee.params.size(); ++k) {
        const Type *p = callee.params[k];
        if (!check(ops[k + first]->type == p &&
                   isAddress(ops[k + first]) == p->isAggregate()))
          return false;
      }
      if (callee.result->isScalar())
        return check(i.kind == ResultKind::Value && i.type == callee.result);
      return check(i.kind == ResultKind::None);
    }
    case Opcode::Print:
      return check(count(1) && isScalarValue(ops[0]));
    case Opcode::Br:
      return check(count(0));
    case Opcode::CondBr:
      return check(count(1) && is(ops[0], TypeKind::Bool));
    case Opcode::Ret:
      if (function_.result->isScalar())
        return check(count(1) && isScalarValue(ops[0]) &&
                     ops[0]->type == function_.result);
      return check(count(0));
    }
    return true;
  }

  // Enter and Leave nest properly on every path.
  bool balance(const DominatorTree &dom) {
    std::unordered_map<const BasicBlock *, std::vector<std::uint64_t>> entry;
    entry[function_.entry()] = {};
    // Reverse postorder visits some predecessor of a block before it.
    for (const BasicBlock *b : dom.order()) {
      std::vector<std::uint64_t> stack = entry.at(b);
      for (const auto &i : b->instrs) {
        if (i->op == Opcode::Enter) {
          stack.push_back(i->words);
        } else if (i->op == Opcode::Leave) {
          if (stack.empty() || stack.back() != i->words)
            return bad(*i, "does not match an enter");
          stack.pop_back();
        } else if (i->op == Opcode::Ret && !stack.empty()) {
          return bad(*i, "returns inside an enter");
        }
      }
      for (const BasicBlock *s : b->successors()) {
        auto [it, inserted] = entry.emplace(s, stack);
        if (!inserted && it->second != stack)
          return fail("has unbalanced enter/leave at a join"), false;
      }
    }
    return true;
  }

  const Module &module_;
  const Function &function_;
  std::unordered_map<const Instr *, std::size_t> position_;
  std::string error_;
};

} // namespace

std::string verify(const Module &m) {
  for (const auto &f : m.functions) {
    std::string error = Verifier(m, *f).run();
    if (!error.empty())
      return error;
  }
  return {};
}

} // namespace wc::ir
