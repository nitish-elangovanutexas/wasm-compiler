// Dead code elimination by mark and sweep. The roots are instructions with side
// effects and instructions that may trap, so neither is ever removed, even when
// its value is unused.
#include <unordered_set>

#include "core/passes.h"

namespace wc {

bool eliminateDeadCode(ir::Function &f) {
  bool changed = ir::removeUnreachableBlocks(f);

  std::unordered_set<const ir::Instr *> live;
  std::vector<const ir::Instr *> work;
  for (const auto &b : f.blocks)
    for (const auto &i : b->instrs)
      if (ir::hasSideEffects(*i) || ir::mayTrap(*i)) {
        live.insert(i.get());
        work.push_back(i.get());
      }
  while (!work.empty()) {
    const ir::Instr *i = work.back();
    work.pop_back();
    for (const ir::Instr *operand : i->operands)
      if (live.insert(operand).second)
        work.push_back(operand);
  }

  // Dead phis may use each other in a cycle, so sweep them all at once.
  for (auto &b : f.blocks)
    changed |= std::erase_if(b->instrs, [&](const auto &i) {
                 return !live.count(i.get());
               }) != 0;
  return changed;
}

} // namespace wc
