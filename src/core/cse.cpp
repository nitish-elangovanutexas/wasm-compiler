// Common subexpression elimination: value numbering scoped by the dominator
// tree. An instruction is replaced by an identical one that dominates it.
//
// This is safe even for trapping instructions (division, element address): the
// later copy has the same operands, so if the earlier one did not trap, neither
// would the later one. Loads are not numbered, since memory may change between
// them.
#include <algorithm>
#include <bit>
#include <map>
#include <tuple>
#include <unordered_set>

#include "core/dominators.h"
#include "core/passes.h"

namespace wc {
namespace {

using ir::BasicBlock;
using ir::Instr;
using ir::Opcode;

bool numberable(Opcode op) {
  switch (op) {
  case Opcode::Const:
  case Opcode::Param:
  case Opcode::ResultAddr:
  case Opcode::Add:
  case Opcode::Sub:
  case Opcode::Mul:
  case Opcode::Neg:
  case Opcode::SDiv:
  case Opcode::SRem:
  case Opcode::FAdd:
  case Opcode::FSub:
  case Opcode::FMul:
  case Opcode::FDiv:
  case Opcode::FNeg:
  case Opcode::Eq:
  case Opcode::Ne:
  case Opcode::Lt:
  case Opcode::Le:
  case Opcode::Gt:
  case Opcode::Ge:
  case Opcode::Not:
  case Opcode::IntToFloat:
  case Opcode::FloatToInt:
  case Opcode::SlotAddr:
  case Opcode::FieldAddr:
  case Opcode::ElemAddr:
    return true;
  default:
    return false;
  }
}

// Everything that determines the value. Constants compare by bit pattern, so
// 0.0 and -0.0 stay distinct.
using Key = std::tuple<Opcode, const Type *, std::vector<const Instr *>,
                       std::int64_t, std::uint64_t, std::uint32_t>;

Key keyOf(const Instr &i) {
  std::vector<const Instr *> operands(i.operands.begin(), i.operands.end());
  if (i.op == Opcode::Add || i.op == Opcode::Mul || i.op == Opcode::Eq ||
      i.op == Opcode::Ne)
    std::sort(operands.begin(), operands.end());
  return {i.op,
          i.type,
          std::move(operands),
          i.intValue,
          std::bit_cast<std::uint64_t>(i.floatValue),
          i.index};
}

} // namespace

bool eliminateCommonSubexpressions(ir::Function &f) {
  ir::removeUnreachableBlocks(f);
  ir::DominatorTree dom(f);

  std::map<Key, Instr *> available;
  std::vector<Key> scope; // Keys in the order added.
  ir::Replacements replaced;

  // Depth first over the dominator tree, without recursion.
  struct Visit {
    BasicBlock *block;
    std::size_t scopeSize;
    std::size_t child = 0;
  };
  std::vector<Visit> stack;
  auto enter = [&](BasicBlock *b) {
    stack.push_back({b, scope.size()});
    for (auto &i : b->instrs) {
      for (Instr *&operand : i->operands)
        if (i->op != Opcode::Phi)
          operand = ir::resolve(replaced, operand);
      if (!numberable(i->op))
        continue;
      Key key = keyOf(*i);
      auto [it, inserted] = available.emplace(key, i.get());
      if (inserted)
        scope.push_back(std::move(key));
      else
        replaced[i.get()] = it->second;
    }
  };

  enter(f.entry());
  while (!stack.empty()) {
    Visit &top = stack.back();
    const auto &children = dom.children(top.block);
    if (top.child < children.size()) {
      enter(children[top.child++]);
      continue;
    }
    while (scope.size() > top.scopeSize) {
      available.erase(scope.back());
      scope.pop_back();
    }
    stack.pop_back();
  }

  if (replaced.empty())
    return false;
  ir::replaceAllUses(f, replaced);
  for (auto &b : f.blocks)
    std::erase_if(b->instrs,
                  [&](const auto &i) { return replaced.count(i.get()) != 0; });
  ir::removeTrivialPhis(f);
  return true;
}

} // namespace wc
