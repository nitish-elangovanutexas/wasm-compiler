#include "core/callgraph.h"

#include <utility>

namespace wc::ir {
namespace {

std::vector<std::size_t> callees(const ir::Function &f) {
  std::vector<std::size_t> result;
  for (const auto &b : f.blocks)
    for (const auto &i : b->instrs)
      if (i->op == Opcode::Call)
        result.push_back(i->index);
  return result;
}

} // namespace

// Functions that can reach themselves through calls.
std::vector<bool> recursiveFunctions(const ir::Module &m) {
  std::size_t n = m.functions.size();
  std::vector<std::vector<std::size_t>> edges(n);
  for (std::size_t i = 0; i < n; ++i)
    edges[i] = callees(*m.functions[i]);
  std::vector<bool> recursive(n, false);
  for (std::size_t start = 0; start < n; ++start) {
    std::vector<bool> seen(n, false);
    std::vector<std::size_t> work = edges[start];
    while (!work.empty() && !recursive[start]) {
      std::size_t f = work.back();
      work.pop_back();
      if (f == start)
        recursive[start] = true;
      if (seen[f])
        continue;
      seen[f] = true;
      work.insert(work.end(), edges[f].begin(), edges[f].end());
    }
  }
  return recursive;
}

// Callees before callers, so that a callee is in its final form when copied.
std::vector<std::size_t> bottomUpOrder(const ir::Module &m) {
  std::size_t n = m.functions.size();
  std::vector<std::size_t> order;
  std::vector<bool> seen(n, false);
  for (std::size_t root = 0; root < n; ++root) {
    if (seen[root])
      continue;
    seen[root] = true;
    std::vector<std::pair<std::size_t, std::vector<std::size_t>>> stack;
    stack.push_back({root, callees(*m.functions[root])});
    while (!stack.empty()) {
      auto &[f, pending] = stack.back();
      if (pending.empty()) {
        order.push_back(f);
        stack.pop_back();
        continue;
      }
      std::size_t next = pending.back();
      pending.pop_back();
      if (!seen[next]) {
        seen[next] = true;
        stack.push_back({next, callees(*m.functions[next])});
      }
    }
  }
  return order;
}

} // namespace wc::ir
