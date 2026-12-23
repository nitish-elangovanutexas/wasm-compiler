// Inlining of small, non-recursive functions.
//
// Recursion-limit accounting is already explicit in the IR: lowering wraps each
// call in Enter and Leave. Inlining replaces only the Call, so a program still
// traps with "stack overflow" at exactly the same point.
//
// Inlining adds the callee's stack slots to the caller's native frame on every
// path. In a recursive caller that multiplies by the call depth, so the slot
// words added to one function are capped.
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#include "core/passes.h"

namespace wc {
namespace {

using ir::BasicBlock;
using ir::Instr;
using ir::Opcode;
using ir::ResultKind;

constexpr std::size_t kMaxCalleeInstructions = 60;
constexpr std::size_t kMaxCallerInstructions = 4000;
constexpr std::uint64_t kMaxCalleeSlotWords = 64;
constexpr std::uint64_t kMaxAddedSlotWords = 512;

std::vector<std::size_t> callees(const ir::Function &f) {
  std::vector<std::size_t> result;
  for (const auto &b : f.blocks)
    for (const auto &i : b->instrs)
      if (i->op == Opcode::Call)
        result.push_back(i->index);
  return result;
}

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

std::uint64_t slotWords(const ir::Function &f) {
  std::uint64_t words = 0;
  for (const Type *t : f.slots)
    words += t->words;
  return words;
}

std::unique_ptr<Instr> makeBr(const Type *type, BasicBlock *from,
                              BasicBlock *to) {
  auto br = std::make_unique<Instr>();
  br->op = Opcode::Br;
  br->type = type;
  br->targets = {to};
  br->parent = from;
  return br;
}

// Replaces `call` with a copy of `callee`.
void inlineCall(ir::Function &caller, Instr *call, const ir::Function &callee) {
  BasicBlock *head = call->parent;
  const Type *voidType = head->terminator()->type;

  // Split the block after the call.
  BasicBlock *tail = caller.addBlock();
  auto at = std::find_if(head->instrs.begin(), head->instrs.end(),
                         [&](const auto &i) { return i.get() == call; });
  std::unique_ptr<Instr> owned = std::move(*at);
  for (auto it = at + 1; it != head->instrs.end(); ++it) {
    (*it)->parent = tail;
    tail->instrs.push_back(std::move(*it));
  }
  head->instrs.erase(at, head->instrs.end());
  for (BasicBlock *s : tail->successors())
    for (auto &i : s->instrs)
      if (i->op == Opcode::Phi)
        std::replace(i->incoming.begin(), i->incoming.end(), head, tail);

  // Copy blocks and instructions, then point the copies at each other.
  std::unordered_map<const BasicBlock *, BasicBlock *> blockMap;
  std::unordered_map<const Instr *, Instr *> valueMap;
  for (const auto &b : callee.blocks)
    blockMap[b.get()] = caller.addBlock();
  auto slotBase = static_cast<std::uint32_t>(caller.slots.size());
  caller.slots.insert(caller.slots.end(), callee.slots.begin(),
                      callee.slots.end());
  const std::size_t first = callee.result->isAggregate() ? 1 : 0;

  std::vector<Instr *> copies;
  for (const auto &b : callee.blocks)
    for (const auto &i : b->instrs) {
      // Parameters and the result address are the call's operands.
      if (i->op == Opcode::Param) {
        valueMap[i.get()] = call->operands[i->index + first];
        continue;
      }
      if (i->op == Opcode::ResultAddr) {
        valueMap[i.get()] = call->operands[0];
        continue;
      }
      auto copy = std::make_unique<Instr>(*i);
      copy->parent = blockMap.at(b.get());
      if (copy->op == Opcode::SlotAddr)
        copy->index += slotBase;
      valueMap[i.get()] = copy.get();
      copies.push_back(copy.get());
      copy->parent->instrs.push_back(std::move(copy));
    }
  std::vector<std::pair<Instr *, BasicBlock *>> returns; // value, block
  for (Instr *i : copies) {
    for (Instr *&operand : i->operands)
      operand = valueMap.at(operand);
    for (BasicBlock *&target : i->targets)
      target = blockMap.at(target);
    for (BasicBlock *&from : i->incoming)
      from = blockMap.at(from);
    if (i->op == Opcode::Ret) {
      returns.push_back(
          {i->operands.empty() ? nullptr : i->operands[0], i->parent});
      i->op = Opcode::Br;
      i->operands.clear();
      i->targets = {tail};
    }
  }
  head->instrs.push_back(
      makeBr(voidType, head, blockMap.at(callee.entry())));

  if (call->kind != ResultKind::None) {
    ir::Replacements replaced;
    if (returns.size() == 1) {
      replaced[call] = returns.front().first;
    } else if (!returns.empty()) {
      auto phi = std::make_unique<Instr>();
      phi->op = Opcode::Phi;
      phi->kind = ResultKind::Value;
      phi->type = call->type;
      phi->parent = tail;
      for (auto &[value, block] : returns) {
        phi->operands.push_back(value);
        phi->incoming.push_back(block);
      }
      replaced[call] = phi.get();
      tail->instrs.insert(tail->instrs.begin(), std::move(phi));
    }
    // With no return at all the tail is unreachable and is removed below,
    // along with every use of the call.
    ir::replaceAllUses(caller, replaced);
  }
  ir::removeUnreachableBlocks(caller);
}

} // namespace

bool inlineCalls(ir::Module &m) {
  std::vector<bool> recursive = recursiveFunctions(m);
  bool changed = false;
  for (std::size_t index : bottomUpOrder(m)) {
    ir::Function &caller = *m.functions[index];
    std::uint64_t added = 0;
    // Calls present before inlining; copied bodies are not revisited. They are
    // taken last first: inlining a function that never returns deletes the
    // code after the call, which then holds no call still to be visited.
    std::vector<Instr *> calls;
    for (BasicBlock *b : ir::reversePostorder(caller))
      for (const auto &i : b->instrs)
        if (i->op == Opcode::Call)
          calls.push_back(i.get());
    std::reverse(calls.begin(), calls.end());

    for (Instr *call : calls) {
      const ir::Function &callee = *m.functions[call->index];
      std::uint64_t words = slotWords(callee);
      if (recursive[call->index] ||
          callee.instructionCount() > kMaxCalleeInstructions ||
          caller.instructionCount() + callee.instructionCount() >
              kMaxCallerInstructions ||
          words > kMaxCalleeSlotWords || added + words > kMaxAddedSlotWords)
        continue;
      added += words;
      inlineCall(caller, call, callee);
      changed = true;
    }
    ir::removeTrivialPhis(caller);
  }
  return changed;
}

} // namespace wc
