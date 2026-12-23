#include "core/dominators.h"

namespace wc::ir {

DominatorTree::DominatorTree(const Function &f) : order_(reversePostorder(f)) {
  std::size_t n = order_.size();
  for (std::size_t i = 0; i < n; ++i)
    number_[order_[i]] = i;

  const std::size_t unknown = n;
  idom_.assign(n, unknown);
  idom_[0] = 0;
  auto intersect = [&](std::size_t a, std::size_t b) {
    while (a != b) {
      while (a > b)
        a = idom_[a];
      while (b > a)
        b = idom_[b];
    }
    return a;
  };
  for (bool changed = true; changed;) {
    changed = false;
    for (std::size_t i = 1; i < n; ++i) {
      std::size_t best = unknown;
      for (const BasicBlock *p : order_[i]->preds) {
        auto it = number_.find(p);
        if (it == number_.end() || idom_[it->second] == unknown)
          continue;
        best = best == unknown ? it->second : intersect(best, it->second);
      }
      if (best != idom_[i]) {
        idom_[i] = best;
        changed = true;
      }
    }
  }

  children_.resize(n);
  for (std::size_t i = 1; i < n; ++i)
    children_[idom_[i]].push_back(order_[i]);

  enter_.assign(n, 0);
  exit_.assign(n, 0);
  std::size_t clock = 0;
  std::vector<std::pair<std::size_t, std::size_t>> stack{{0, 0}};
  enter_[0] = clock++;
  while (!stack.empty()) {
    auto &[node, next] = stack.back();
    if (next < children_[node].size()) {
      std::size_t child = number_.at(children_[node][next++]);
      enter_[child] = clock++;
      stack.push_back({child, 0});
      continue;
    }
    exit_[node] = clock;
    stack.pop_back();
  }
}

bool DominatorTree::dominates(const BasicBlock *a, const BasicBlock *b) const {
  std::size_t x = number_.at(a), y = number_.at(b);
  return enter_[x] <= enter_[y] && exit_[y] <= exit_[x];
}

BasicBlock *DominatorTree::idom(const BasicBlock *b) const {
  std::size_t i = number_.at(b);
  return i == 0 ? nullptr : order_[idom_[i]];
}

const std::vector<BasicBlock *> &
DominatorTree::children(const BasicBlock *b) const {
  return children_[number_.at(b)];
}

} // namespace wc::ir
