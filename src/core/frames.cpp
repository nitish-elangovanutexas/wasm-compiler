// Recursion-limit checks (SPEC.md section 8) that are not needed.
//
// Where nothing above a function in the call graph is recursive, the number of
// active calls and their frame words at its entry have a static upper bound.
// A check that cannot fail within that bound is deleted, and the counters are
// only maintained around calls whose callee still reads them.
//
// A check that must stay, but with no such call inside its Enter/Leave, becomes
// a test against the counters as they are, without updating them. One dominated
// by an equal or stronger test of the same counter values is deleted too.
//
// A check only ever disappears when it could not have trapped, so programs
// still trap with "stack overflow" at the same call.
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#include "core/callgraph.h"
#include "core/dominators.h"
#include "core/passes.h"
#include "runtime/shared.h"

namespace wc {
namespace {

using ir::BasicBlock;
using ir::Instr;
using ir::Opcode;

// Active calls and frame words, or what a set of nested Enters adds to them.
struct Level {
  std::uint64_t depth = 0;
  std::uint64_t words = 0;

  Level operator+(Level o) const { return {depth + o.depth, words + o.words}; }
  bool operator==(const Level &) const = default;
  bool covers(Level o) const { return depth >= o.depth && words >= o.words; }
  bool safe() const {
    return depth <= kMaxCallDepth && words <= kMaxStackWords;
  }
};

// Beyond every limit, and still safe to add to.
constexpr Level kUnbounded{std::uint64_t{1} << 62, std::uint64_t{1} << 62};

Level join(Level a, Level b) {
  return {std::max(a.depth, b.depth), std::max(a.words, b.words)};
}

// The Enters still open at each instruction, outermost first.
using Open = std::vector<Instr *>;

template <typename Visit> void walk(ir::Function &f, Visit visit) {
  std::unordered_map<const BasicBlock *, Open> entry{{f.entry(), {}}};
  // Reverse postorder reaches some predecessor of a block before the block.
  for (BasicBlock *b : ir::reversePostorder(f)) {
    Open open = entry.at(b);
    for (auto &i : b->instrs) {
      visit(*i, open);
      if (i->op == Opcode::Enter)
        open.push_back(i.get());
      else if (i->op == Opcode::Leave)
        open.pop_back();
    }
    for (BasicBlock *s : b->successors())
      entry.emplace(s, open);
  }
}

Level total(const Open &open) {
  Level sum;
  for (const Instr *enter : open)
    sum = sum + Level{1, enter->words};
  return sum;
}

class Reducer {
public:
  explicit Reducer(ir::Module &m) : m_(m) {}

  bool run() {
    boundEntries();
    findReaders();
    bool changed = false;
    for (std::size_t i = 0; i < m_.functions.size(); ++i)
      changed |= rewrite(*m_.functions[i], atEntry_[i]);
    return changed;
  }

private:
  // The most the counters can hold when each function starts.
  void boundEntries() {
    std::vector<bool> recursive = ir::recursiveFunctions(m_);
    atEntry_.assign(m_.functions.size(), {});
    atEntry_[m_.main] = {1, m_.functions[m_.main]->frameWords};
    for (std::size_t i = 0; i < m_.functions.size(); ++i)
      if (recursive[i])
        atEntry_[i] = kUnbounded;

    // Callers first, so that a function's bound is final before it is used.
    std::vector<std::size_t> order = ir::bottomUpOrder(m_);
    std::reverse(order.begin(), order.end());
    for (std::size_t f : order)
      walk(*m_.functions[f], [&](Instr &i, const Open &open) {
        if (i.op != Opcode::Call || recursive[i.index])
          return;
        // The call's own Enter is the innermost open one.
        Level at = atEntry_[f] + total(open);
        atEntry_[i.index] =
            join(atEntry_[i.index], at.safe() ? at : kUnbounded);
      });
  }

  // Which functions have a check, here or further down, that reads the
  // counters and can fail.
  void findReaders() {
    reads_.assign(m_.functions.size(), false);
    std::vector<bool> recursive = ir::recursiveFunctions(m_);
    for (std::size_t i = 0; i < m_.functions.size(); ++i)
      reads_[i] = recursive[i];
    for (std::size_t f : ir::bottomUpOrder(m_))
      walk(*m_.functions[f], [&](Instr &i, const Open &open) {
        if (i.op == Opcode::Enter &&
            !(atEntry_[f] + total(open) + Level{1, i.words}).safe())
          reads_[f] = true;
        if (i.op == Opcode::Call && reads_[i.index])
          reads_[f] = true;
      });
  }

  bool rewrite(ir::Function &f, Level atEntry) {
    // An Enter must keep its counter updates if a call inside reads them. Any
    // Enter around that one then does too.
    std::unordered_set<const Instr *> kept;
    walk(f, [&](Instr &i, const Open &open) {
      if (i.op == Opcode::Call && reads_[i.index])
        kept.insert(open.begin(), open.end());
    });

    std::unordered_set<const Instr *> removed;
    // For each remaining test: what the counters hold there, over what they
    // held on entry, and how far past that it looks.
    std::unordered_map<const Instr *, std::pair<Level, Level>> tests;
    bool changed = false;
    walk(f, [&](Instr &i, const Open &open) {
      if (i.op != Opcode::Enter && i.op != Opcode::Leave)
        return;
      Level physical, virtualLevels;
      for (const Instr *enter : open) {
        Level &sum = kept.count(enter) ? physical : virtualLevels;
        sum = sum + Level{1, enter->words};
      }
      if (i.op == Opcode::Leave) {
        if (!kept.count(open.back()))
          removed.insert(&i);
        return;
      }
      if (kept.count(&i)) {
        tests[&i] = {physical, {1, i.words}};
        return;
      }
      changed = true;
      Level ahead = virtualLevels + Level{1, i.words};
      if ((atEntry + physical + ahead).safe()) {
        removed.insert(&i);
        return;
      }
      tests[&i] = {physical, ahead};
    });

    // Turn the virtual Enters into checks, and drop the ones already made.
    ir::DominatorTree dom(f);
    std::vector<std::pair<Level, Level>> made;
    struct Visit {
      BasicBlock *block;
      std::size_t made;
      std::size_t child = 0;
    };
    std::vector<Visit> stack;
    auto enter = [&](BasicBlock *b) {
      stack.push_back({b, made.size()});
      for (auto &i : b->instrs) {
        auto it = tests.find(i.get());
        if (it == tests.end())
          continue;
        auto [physical, ahead] = it->second;
        if (!kept.count(i.get())) {
          bool covered = std::any_of(made.begin(), made.end(), [&](auto &m) {
            return m.first == physical && m.second.covers(ahead);
          });
          if (covered) {
            removed.insert(i.get());
            continue;
          }
          i->op = Opcode::Check;
          i->index = static_cast<std::uint32_t>(ahead.depth);
          i->words = ahead.words;
        }
        made.push_back(it->second);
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
      made.resize(top.made);
      stack.pop_back();
    }

    for (auto &b : f.blocks)
      std::erase_if(b->instrs, [&](const auto &i) {
        return removed.count(i.get()) != 0;
      });
    return changed || !removed.empty();
  }

  ir::Module &m_;
  std::vector<Level> atEntry_;
  std::vector<bool> reads_;
};

} // namespace

bool reduceFrameChecks(ir::Module &m) { return Reducer(m).run(); }

} // namespace wc
