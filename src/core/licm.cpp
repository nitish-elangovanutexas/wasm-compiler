// Loop-invariant code motion. An instruction moves to the loop preheader if its
// operands are defined outside the loop, it cannot trap and it has no side
// effects. Because it cannot trap, running it when the loop runs zero times, or
// before a print inside the loop, is unobservable.
//
// Loads move only out of loops that write no memory. The only instructions that
// write a caller's memory are Store, Copy, Splat and an aggregate-returning
// Call: values have no aliases, so a call cannot otherwise change the caller's
// variables. (Void calls are counted too, which is merely conservative.)
#include <algorithm>
#include <unordered_set>

#include "core/dominators.h"
#include "core/passes.h"

namespace wc {
namespace {

using ir::BasicBlock;
using ir::Instr;
using ir::Opcode;

struct Loop {
  BasicBlock *header;
  std::unordered_set<BasicBlock *> blocks;
};

// Natural loops: for each header, everything that reaches a back edge to it
// without passing through the header.
std::vector<Loop> findLoops(const ir::DominatorTree &dom) {
  std::vector<Loop> loops;
  for (BasicBlock *header : dom.order()) {
    std::vector<BasicBlock *> work;
    for (BasicBlock *p : header->preds)
      if (dom.dominates(header, p))
        work.push_back(p);
    if (work.empty())
      continue;
    Loop loop{header, {header}};
    while (!work.empty()) {
      BasicBlock *b = work.back();
      work.pop_back();
      if (!loop.blocks.insert(b).second)
        continue;
      work.insert(work.end(), b->preds.begin(), b->preds.end());
    }
    loops.push_back(std::move(loop));
  }
  // Inner loops are smaller; doing them first lets code move out repeatedly.
  std::stable_sort(loops.begin(), loops.end(),
                   [](const Loop &a, const Loop &b) {
                     return a.blocks.size() < b.blocks.size();
                   });
  return loops;
}

// The single block outside the loop that jumps only to the header.
BasicBlock *preheaderOf(const Loop &loop) {
  BasicBlock *outside = nullptr;
  for (BasicBlock *p : loop.header->preds) {
    if (loop.blocks.count(p))
      continue;
    if (outside)
      return nullptr;
    outside = p;
  }
  return outside && outside->terminator()->op == Opcode::Br ? outside : nullptr;
}

// Inserts a new block on every edge that enters the loop.
void makePreheader(ir::Function &f, const Loop &loop) {
  BasicBlock *header = loop.header;
  std::vector<BasicBlock *> outside;
  for (BasicBlock *p : header->preds)
    if (!loop.blocks.count(p))
      outside.push_back(p);

  BasicBlock *pre = f.addBlock();
  auto append = [&](std::unique_ptr<Instr> i) {
    i->parent = pre;
    pre->instrs.push_back(std::move(i));
    return pre->instrs.back().get();
  };

  // Header phis get one entry from the preheader, merged there if needed.
  for (auto &phi : header->instrs) {
    if (phi->op != Opcode::Phi)
      break;
    auto merged = std::make_unique<Instr>();
    merged->op = Opcode::Phi;
    merged->kind = phi->kind;
    merged->type = phi->type;
    for (std::size_t k = phi->incoming.size(); k-- > 0;) {
      if (loop.blocks.count(phi->incoming[k]))
        continue;
      merged->operands.push_back(phi->operands[k]);
      merged->incoming.push_back(phi->incoming[k]);
      phi->operands.erase(phi->operands.begin() + static_cast<long>(k));
      phi->incoming.erase(phi->incoming.begin() + static_cast<long>(k));
    }
    Instr *value = merged->operands.size() == 1 ? merged->operands.front()
                                                : append(std::move(merged));
    phi->operands.push_back(value);
    phi->incoming.push_back(pre);
  }

  auto br = std::make_unique<Instr>();
  br->op = Opcode::Br;
  br->type = header->terminator()->type;
  br->targets = {header};
  append(std::move(br));
  for (BasicBlock *p : outside)
    for (BasicBlock *&t : p->terminator()->targets)
      if (t == header)
        t = pre;
  ir::computePreds(f);
}

bool movable(const Instr &i, bool loopWritesMemory) {
  // A proven address was proven where it stands; elsewhere it may be out of
  // range.
  if (i.op == Opcode::Phi || i.proven || ir::mayTrap(i) || ir::hasSideEffects(i))
    return false;
  return i.op != Opcode::Load || !loopWritesMemory;
}

bool hoist(const Loop &loop, BasicBlock *preheader,
           const std::vector<BasicBlock *> &order) {
  bool writes = false;
  for (BasicBlock *b : loop.blocks)
    for (const auto &i : b->instrs)
      writes |= i->op == Opcode::Store || i->op == Opcode::Copy ||
                i->op == Opcode::Splat ||
                (i->op == Opcode::Call && i->kind == ir::ResultKind::None);

  bool any = false;
  // Reverse postorder sees definitions before uses, so one sweep moves whole
  // chains.
  for (BasicBlock *b : order) {
    if (!loop.blocks.count(b))
      continue;
    for (std::size_t k = 0; k < b->instrs.size();) {
      Instr &i = *b->instrs[k];
      bool invariant = movable(i, writes);
      for (const Instr *operand : i.operands)
        invariant = invariant && !loop.blocks.count(operand->parent);
      if (!invariant) {
        ++k;
        continue;
      }
      auto moved = std::move(b->instrs[k]);
      b->instrs.erase(b->instrs.begin() + static_cast<long>(k));
      moved->parent = preheader;
      preheader->instrs.insert(preheader->instrs.end() - 1, std::move(moved));
      any = true;
    }
  }
  return any;
}

} // namespace

bool hoistLoopInvariants(ir::Function &f) {
  ir::removeUnreachableBlocks(f);

  // Create missing preheaders first: it changes the dominator tree.
  for (;;) {
    ir::DominatorTree dom(f);
    bool created = false;
    for (const Loop &loop : findLoops(dom))
      if (!preheaderOf(loop)) {
        makePreheader(f, loop);
        created = true;
        break;
      }
    if (!created)
      break;
  }

  ir::DominatorTree dom(f);
  bool changed = false;
  for (const Loop &loop : findLoops(dom))
    changed |= hoist(loop, preheaderOf(loop), dom.order());
  return changed;
}

} // namespace wc
