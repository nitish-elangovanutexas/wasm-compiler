// Constant folding. An instruction with constant operands is rewritten in place
// into a constant; a branch on a constant becomes a jump. Operations that would
// trap are left alone. Float results are computed with the same IEEE-754 double
// arithmetic the target uses (NaN payloads are not observable).
#include <bit>
#include <cmath>
#include <limits>

#include "core/passes.h"

namespace wc {
namespace {

using ir::BasicBlock;
using ir::Instr;
using ir::Opcode;

constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();

std::int64_t wrap(std::uint64_t v) { return static_cast<std::int64_t>(v); }
std::uint64_t bits(std::int64_t v) { return static_cast<std::uint64_t>(v); }

void becomeInt(Instr &i, std::int64_t value) {
  i.op = Opcode::Const;
  i.intValue = value;
  i.operands.clear();
}
void becomeFloat(Instr &i, double value) {
  i.op = Opcode::Const;
  i.floatValue = value;
  i.operands.clear();
}

template <typename T> bool compare(Opcode op, T a, T b) {
  switch (op) {
  case Opcode::Eq: return a == b;
  case Opcode::Ne: return a != b;
  case Opcode::Lt: return a < b;
  case Opcode::Le: return a <= b;
  case Opcode::Gt: return a > b;
  default: return a >= b;
  }
}

bool fold(Instr &i) {
  if (i.operands.empty() || i.op == Opcode::Phi ||
      i.kind != ir::ResultKind::Value)
    return false;
  for (const Instr *v : i.operands)
    if (v->op != Opcode::Const)
      return false;

  const Instr &a = *i.operands[0];
  const Instr &b = *i.operands.back(); // Same as `a` for unary operations.
  std::int64_t x = a.intValue, y = b.intValue;
  double fx = a.floatValue, fy = b.floatValue;

  switch (i.op) {
  case Opcode::Add: becomeInt(i, wrap(bits(x) + bits(y))); return true;
  case Opcode::Sub: becomeInt(i, wrap(bits(x) - bits(y))); return true;
  case Opcode::Mul: becomeInt(i, wrap(bits(x) * bits(y))); return true;
  case Opcode::Neg: becomeInt(i, wrap(0 - bits(x))); return true;
  case Opcode::SDiv:
    if (y == 0 || (x == kMin && y == -1))
      return false; // It traps at run time.
    becomeInt(i, x / y);
    return true;
  case Opcode::SRem:
    if (y == 0)
      return false;
    becomeInt(i, y == -1 ? 0 : x % y);
    return true;
  case Opcode::FAdd: becomeFloat(i, fx + fy); return true;
  case Opcode::FSub: becomeFloat(i, fx - fy); return true;
  case Opcode::FMul: becomeFloat(i, fx * fy); return true;
  case Opcode::FDiv: becomeFloat(i, fx / fy); return true;
  case Opcode::FNeg: becomeFloat(i, -fx); return true;
  case Opcode::Eq:
  case Opcode::Ne:
  case Opcode::Lt:
  case Opcode::Le:
  case Opcode::Gt:
  case Opcode::Ge: {
    bool result = a.type->kind == TypeKind::Float ? compare(i.op, fx, fy)
                                                  : compare(i.op, x, y);
    becomeInt(i, result);
    return true;
  }
  case Opcode::Not: becomeInt(i, !x); return true;
  case Opcode::IntToFloat: becomeFloat(i, static_cast<double>(x)); return true;
  case Opcode::FloatToInt:
    // Saturating, with NaN giving 0.
    if (std::isnan(fx))
      becomeInt(i, 0);
    else if (fx >= 0x1p63)
      becomeInt(i, kMax);
    else if (fx <= -0x1p63)
      becomeInt(i, kMin);
    else
      becomeInt(i, static_cast<std::int64_t>(fx));
    return true;
  default:
    return false;
  }
}

bool sameConstant(const Instr *a, const Instr *b) {
  return a->op == Opcode::Const && b->op == Opcode::Const &&
         a->type == b->type && a->intValue == b->intValue &&
         std::bit_cast<std::uint64_t>(a->floatValue) ==
             std::bit_cast<std::uint64_t>(b->floatValue);
}

// A phi whose entries are all the same constant becomes that constant.
bool foldPhis(ir::Function &f) {
  bool changed = false;
  for (auto &b : f.blocks) {
    for (std::size_t k = 0; k < b->instrs.size(); ++k) {
      Instr &phi = *b->instrs[k];
      if (phi.op != Opcode::Phi)
        break;
      const Instr *first = phi.operands.front();
      bool same = true;
      for (const Instr *v : phi.operands)
        same = same && sameConstant(first, v);
      if (!same)
        continue;
      phi.intValue = first->intValue;
      phi.floatValue = first->floatValue;
      phi.op = Opcode::Const;
      phi.operands.clear();
      phi.incoming.clear();
      // Move it below the remaining phis.
      std::size_t end = k + 1;
      while (end < b->instrs.size() && b->instrs[end]->op == Opcode::Phi)
        ++end;
      auto moved = std::move(b->instrs[k]);
      b->instrs.erase(b->instrs.begin() + static_cast<long>(k));
      b->instrs.insert(b->instrs.begin() + static_cast<long>(end - 1),
                       std::move(moved));
      --k;
      changed = true;
    }
  }
  return changed;
}

bool foldBranches(ir::Function &f) {
  bool changed = false;
  for (auto &b : f.blocks) {
    Instr *t = b->terminator();
    if (t->op != Opcode::CondBr || t->operands[0]->op != Opcode::Const)
      continue;
    BasicBlock *taken = t->targets[t->operands[0]->intValue ? 0 : 1];
    BasicBlock *dropped = t->targets[t->operands[0]->intValue ? 1 : 0];
    if (dropped != taken)
      for (auto &i : dropped->instrs) {
        if (i->op != Opcode::Phi)
          break;
        for (std::size_t k = i->incoming.size(); k-- > 0;)
          if (i->incoming[k] == b.get()) {
            i->incoming.erase(i->incoming.begin() + static_cast<long>(k));
            i->operands.erase(i->operands.begin() + static_cast<long>(k));
          }
      }
    t->op = Opcode::Br;
    t->operands.clear();
    t->targets = {taken};
    changed = true;
  }
  if (changed)
    ir::removeUnreachableBlocks(f);
  return changed;
}

} // namespace

bool foldConstants(ir::Function &f) {
  bool any = false;
  for (bool changed = true; changed;) {
    changed = false;
    for (BasicBlock *b : ir::reversePostorder(f))
      for (auto &i : b->instrs)
        changed |= fold(*i);
    changed |= foldBranches(f);
    changed |= ir::removeTrivialPhis(f);
    changed |= foldPhis(f);
    any |= changed;
  }
  return any;
}

} // namespace wc
