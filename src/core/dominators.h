// Dominator tree, by the iterative algorithm of Cooper, Harvey and Kennedy,
// "A Simple, Fast Dominance Algorithm".
#pragma once

#include <unordered_map>
#include <vector>

#include "core/ir.h"

namespace wc::ir {

class DominatorTree {
public:
  // Predecessors must be current. Unreachable blocks are not in the tree.
  explicit DominatorTree(const Function &f);

  bool contains(const BasicBlock *b) const { return number_.count(b) != 0; }
  // Reflexive. Constant time.
  bool dominates(const BasicBlock *a, const BasicBlock *b) const;
  BasicBlock *idom(const BasicBlock *b) const; // Null for the entry.
  const std::vector<BasicBlock *> &children(const BasicBlock *b) const;
  const std::vector<BasicBlock *> &order() const { return order_; } // RPO.

private:
  std::vector<BasicBlock *> order_;
  std::unordered_map<const BasicBlock *, std::size_t> number_; // RPO index.
  std::vector<std::size_t> idom_;
  std::vector<std::vector<BasicBlock *>> children_;
  // Preorder interval of each node's subtree in the dominator tree.
  std::vector<std::size_t> enter_, exit_;
};

} // namespace wc::ir
