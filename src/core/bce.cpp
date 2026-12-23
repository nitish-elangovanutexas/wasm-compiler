// Bounds-check elimination. An interval is computed for every int value; where
// an index is shown to lie inside its array, the elem.addr is marked `proven`
// and no longer checks.
//
// Intervals come from three sources:
//  - the operation itself (constants, arithmetic that cannot wrap, remainders);
//  - conditions: in blocks reached only through one edge of a branch, the
//    comparison is known to hold, or not, including through && and ||;
//  - earlier checks: after elem.addr succeeds, its index is in range.
// Loop variables are phis, solved by iteration with widening, then narrowed.
//
// A proven address is only safe where the proof holds, so this pass runs after
// everything that moves code, and LICM never moves a proven address.
#include <algorithm>
#include <limits>
#include <set>
#include <unordered_map>

#include "core/dominators.h"
#include "core/passes.h"

namespace wc {
namespace {

using ir::BasicBlock;
using ir::Instr;
using ir::Opcode;

constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();

// Inclusive; empty (no value can reach here) when lo > hi.
struct Range {
  std::int64_t lo = kMax;
  std::int64_t hi = kMin;

  static Range all() { return {kMin, kMax}; }
  static Range of(std::int64_t v) { return {v, v}; }
  bool empty() const { return lo > hi; }
  bool operator==(const Range &) const = default;

  Range unite(const Range &o) const {
    if (empty())
      return o;
    if (o.empty())
      return *this;
    return {std::min(lo, o.lo), std::max(hi, o.hi)};
  }
  Range intersect(const Range &o) const {
    Range r{std::max(lo, o.lo), std::min(hi, o.hi)};
    return r.empty() ? Range{} : r;
  }
};

// ---- Arithmetic. Anything that could wrap gives up. ----

Range add(Range a, Range b) {
  Range r;
  if (__builtin_add_overflow(a.lo, b.lo, &r.lo) ||
      __builtin_add_overflow(a.hi, b.hi, &r.hi))
    return Range::all();
  return r;
}

Range subtract(Range a, Range b) {
  Range r;
  if (__builtin_sub_overflow(a.lo, b.hi, &r.lo) ||
      __builtin_sub_overflow(a.hi, b.lo, &r.hi))
    return Range::all();
  return r;
}

Range multiply(Range a, Range b) {
  Range r;
  for (std::int64_t x : {a.lo, a.hi})
    for (std::int64_t y : {b.lo, b.hi}) {
      std::int64_t product;
      if (__builtin_mul_overflow(x, y, &product))
        return Range::all();
      r = r.unite(Range::of(product));
    }
  return r;
}

// The remainder is smaller in size than the divisor and has the sign of the
// dividend.
Range remainder(Range a, Range b) {
  // Largest absolute value of the divisor, less one.
  std::int64_t low = b.lo == kMin ? kMax : (b.lo < 0 ? -b.lo : b.lo);
  std::int64_t high = b.hi == kMin ? kMax : (b.hi < 0 ? -b.hi : b.hi);
  std::int64_t m = std::max(low, high);
  if (b.lo != kMin)
    m = m == 0 ? 0 : m - 1;
  Range r{a.lo >= 0 ? 0 : std::max(a.lo, -m), a.hi <= 0 ? 0 : std::min(a.hi, m)};
  return r;
}

// ---- Conditions ----

struct Comparison {
  Opcode op; // Holds as: x op y.
  const Instr *x;
  const Instr *y;
};

Opcode negate(Opcode op) {
  switch (op) {
  case Opcode::Eq: return Opcode::Ne;
  case Opcode::Ne: return Opcode::Eq;
  case Opcode::Lt: return Opcode::Ge;
  case Opcode::Ge: return Opcode::Lt;
  case Opcode::Le: return Opcode::Gt;
  default: return Opcode::Le; // Gt.
  }
}

Opcode mirror(Opcode op) {
  switch (op) {
  case Opcode::Lt: return Opcode::Gt;
  case Opcode::Gt: return Opcode::Lt;
  case Opcode::Le: return Opcode::Ge;
  case Opcode::Ge: return Opcode::Le;
  default: return op; // Eq, Ne.
  }
}

// `v` restricted by "v op y", where y lies in `other`.
Range constrain(Range v, Opcode op, Range other) {
  if (v.empty() || other.empty())
    return {};
  switch (op) {
  case Opcode::Lt:
    if (other.hi == kMin)
      return {};
    return v.intersect({kMin, other.hi - 1});
  case Opcode::Le:
    return v.intersect({kMin, other.hi});
  case Opcode::Gt:
    if (other.lo == kMax)
      return {};
    return v.intersect({other.lo + 1, kMax});
  case Opcode::Ge:
    return v.intersect({other.lo, kMax});
  case Opcode::Eq:
    return v.intersect(other);
  case Opcode::Ne:
    if (other.lo != other.hi)
      return v;
    if (v.lo == other.lo && v.lo != kMax)
      ++v.lo;
    else if (v.hi == other.lo && v.hi != kMin)
      --v.hi;
    return v.empty() ? Range{} : v;
  default:
    return v;
  }
}

class Analysis {
public:
  explicit Analysis(const ir::Function &f) : dom_(f) {}

  bool run() {
    collectFacts();
    collectThresholds();
    if (!solve())
      return false;
    bool changed = false;
    for (BasicBlock *b : dom_.order())
      for (std::size_t k = 0; k < b->instrs.size(); ++k) {
        Instr &i = *b->instrs[k];
        if (i.op != Opcode::ElemAddr || !ir::mayTrap(i))
          continue;
        Range r = at(i.operands[1], b, k);
        std::int64_t length = i.operands[0]->type->length;
        if (!r.empty() && r.lo >= 0 && r.hi < length) {
          i.proven = true;
          changed = true;
        }
      }
    return changed;
  }

private:
  // Something known about a value in the blocks `scope` dominates, after
  // position `from` within `scope` itself.
  struct Fact {
    const BasicBlock *scope;
    std::size_t from;
    Opcode op;
    const Instr *other; // Null: compare with `bound`.
    Range bound;
  };

  static bool isInt(const Instr *v) {
    return v->kind == ir::ResultKind::Value && v->type->kind == TypeKind::Int;
  }

  // The comparisons known once `condition` is seen to be `truth`.
  void expand(const Instr *condition, bool truth,
              std::vector<Comparison> &out, int depth) const {
    if (depth > 8)
      return;
    switch (condition->op) {
    case Opcode::Not:
      return expand(condition->operands[0], !truth, out, depth + 1);
    case Opcode::Eq:
    case Opcode::Ne:
    case Opcode::Lt:
    case Opcode::Le:
    case Opcode::Gt:
    case Opcode::Ge:
      if (isInt(condition->operands[0]))
        out.push_back({truth ? condition->op : negate(condition->op),
                       condition->operands[0], condition->operands[1]});
      return;
    case Opcode::Phi:
      break;
    default:
      return;
    }
    // a && b lowers to phi(false, b) and a || b to phi(true, b). A value other
    // than the constant came from b's side, so b had it, and everything known
    // on that side held.
    if (condition->operands.size() != 2)
      return;
    for (int decided = 0; decided < 2; ++decided) {
      const Instr *constant = condition->operands[decided];
      if (constant->op != Opcode::Const || (constant->intValue != 0) == truth)
        continue;
      const Instr *other = condition->operands[1 - decided];
      const BasicBlock *side = condition->incoming[1 - decided];
      std::vector<Comparison> found;
      expand(other, truth, found, depth + 1);
      // And whatever branch leads only to that side.
      for (const BasicBlock *b = side; b; b = dom_.idom(b))
        if (auto edge = onlyEdge(b))
          expand(edge->first, edge->second, found, depth + 1);
      // Only about values that still exist, unchanged, at the join.
      auto lasting = [&](const Instr *v) {
        return v->op == Opcode::Const ||
               dom_.dominates(v->parent, condition->parent);
      };
      for (const Comparison &c : found)
        if (lasting(c.x) && lasting(c.y))
          out.push_back(c);
      return;
    }
  }

  // If `b` is entered through one edge of a branch: the condition and its value.
  static std::optional<std::pair<const Instr *, bool>>
  onlyEdge(const BasicBlock *b) {
    if (b->preds.size() != 1)
      return std::nullopt;
    const Instr *t = b->preds.front()->terminator();
    if (t->op != Opcode::CondBr || t->targets[0] == t->targets[1])
      return std::nullopt;
    return std::make_pair(
        static_cast<const Instr *>(t->operands[0]), t->targets[0] == b);
  }

  void collectFacts() {
    for (BasicBlock *b : dom_.order()) {
      if (auto edge = onlyEdge(b)) {
        std::vector<Comparison> found;
        expand(edge->first, edge->second, found, 0);
        for (const Comparison &c : found) {
          facts_[c.x].push_back({b, 0, c.op, c.y, {}});
          facts_[c.y].push_back({b, 0, mirror(c.op), c.x, {}});
        }
      }
      for (std::size_t k = 0; k < b->instrs.size(); ++k) {
        const Instr &i = *b->instrs[k];
        if (i.op == Opcode::ElemAddr)
          facts_[i.operands[1]].push_back(
              {b, k + 1, Opcode::Eq, nullptr,
               {0, std::int64_t{i.operands[0]->type->length} - 1}});
      }
    }
  }

  void collectThresholds() {
    thresholds_ = {0, 1};
    auto near = [&](std::int64_t v) {
      for (std::int64_t d : {-1, 0, 1}) {
        std::int64_t t;
        if (!__builtin_add_overflow(v, d, &t))
          thresholds_.insert(t);
      }
    };
    for (BasicBlock *b : dom_.order())
      for (const auto &i : b->instrs) {
        if (i->op == Opcode::Const && i->type->kind == TypeKind::Int)
          near(i->intValue);
        if (i->op == Opcode::ElemAddr)
          near(i->operands[0]->type->length);
      }
  }

  // The range of `v` as seen at position `position` of block `b`. In "v < n",
  // what is known about `n` there is used too, to a depth of `look`.
  Range at(const Instr *v, const BasicBlock *b, std::size_t position,
           int look = 2) const {
    Range r = base(v);
    auto it = facts_.find(v);
    if (it == facts_.end())
      return r;
    for (const Fact &fact : it->second) {
      bool applies = fact.scope == b ? fact.from <= position
                                     : dom_.dominates(fact.scope, b);
      if (!applies)
        continue;
      Range bound = !fact.other ? fact.bound
                    : look > 0  ? at(fact.other, b, position, look - 1)
                                : base(fact.other);
      r = constrain(r, fact.op, bound);
    }
    return r;
  }

  Range base(const Instr *v) const {
    if (v->op == Opcode::Const)
      return Range::of(v->intValue);
    auto it = ranges_.find(v);
    return it == ranges_.end() ? Range{} : it->second;
  }

  // The range of one operand of a phi, as it leaves `from` for `to`.
  Range along(const Instr *v, const BasicBlock *from,
              const BasicBlock *to) const {
    Range r = at(v, from, from->instrs.size());
    const Instr *t = from->terminator();
    if (t->op != Opcode::CondBr || t->targets[0] == t->targets[1])
      return r;
    std::vector<Comparison> found;
    expand(t->operands[0], t->targets[0] == to, found, 0);
    for (const Comparison &c : found) {
      if (c.x == v)
        r = constrain(r, c.op, base(c.y));
      if (c.y == v)
        r = constrain(r, mirror(c.op), base(c.x));
    }
    return r;
  }

  Range transfer(const Instr &i, std::size_t position) const {
    const BasicBlock *b = i.parent;
    if (i.op == Opcode::Phi) {
      Range r;
      for (std::size_t k = 0; k < i.operands.size(); ++k)
        r = r.unite(along(i.operands[k], i.incoming[k], b));
      return r;
    }
    switch (i.op) {
    case Opcode::Add:
    case Opcode::Sub:
    case Opcode::Mul:
    case Opcode::SDiv:
    case Opcode::SRem:
    case Opcode::Neg:
      break;
    default:
      return Range::all();
    }
    Range a = at(i.operands[0], b, position);
    Range c = at(i.operands.back(), b, position); // Same as `a` for Neg.
    if (a.empty() || c.empty())
      return {};
    switch (i.op) {
    case Opcode::Add: return add(a, c);
    case Opcode::Sub: return subtract(a, c);
    case Opcode::Mul: return multiply(a, c);
    case Opcode::Neg: return subtract(Range::of(0), a);
    case Opcode::SRem: return remainder(a, c);
    default: // SDiv: only by a positive constant.
      if (c.lo == c.hi && c.lo > 0)
        return {a.lo / c.lo, a.hi / c.lo};
      return Range::all();
    }
  }

  // Moves a growing bound to the next constant of the program, or, once that
  // has not been enough, to the end of the type.
  Range widen(Range old, Range now, bool useThresholds) const {
    if (old.empty())
      return now;
    if (now.lo < old.lo) {
      auto it = thresholds_.upper_bound(now.lo);
      now.lo = !useThresholds || it == thresholds_.begin() ? kMin
                                                           : *std::prev(it);
    }
    if (now.hi > old.hi) {
      auto it = thresholds_.lower_bound(now.hi);
      now.hi = !useThresholds || it == thresholds_.end() ? kMax : *it;
    }
    return now;
  }

  // Least fixed point from below, widening phis that keep growing. Gives up,
  // returning false, if that does not settle.
  bool solve() {
    constexpr int kRounds = 60, kNarrowing = 4;
    constexpr int kBeforeWidening = 3, kBeforeGivingUp = 12;
    std::unordered_map<const Instr *, int> grown;
    bool changed = true;
    for (int round = 0; changed; ++round) {
      if (round == kRounds)
        return false;
      changed = false;
      for (BasicBlock *b : dom_.order())
        for (std::size_t k = 0; k < b->instrs.size(); ++k) {
          const Instr &i = *b->instrs[k];
          if (i.op == Opcode::Const || !isInt(&i))
            continue;
          Range old = base(&i);
          Range now = old.unite(transfer(i, k));
          if (now == old)
            continue;
          if (i.op == Opcode::Phi) {
            int times = ++grown[&i];
            if (times > kBeforeWidening)
              now = widen(old, now, times <= kBeforeGivingUp);
          }
          ranges_[&i] = now;
          changed = true;
        }
    }
    // From a post-fixed point, applying the (monotone) transfer again stays
    // sound and recovers bounds that widening overshot.
    for (int round = 0; round < kNarrowing; ++round)
      for (BasicBlock *b : dom_.order())
        for (std::size_t k = 0; k < b->instrs.size(); ++k) {
          const Instr &i = *b->instrs[k];
          if (i.op != Opcode::Const && isInt(&i))
            ranges_[&i] = transfer(i, k);
        }
    return true;
  }

  ir::DominatorTree dom_;
  std::unordered_map<const Instr *, std::vector<Fact>> facts_;
  std::unordered_map<const Instr *, Range> ranges_;
  std::set<std::int64_t> thresholds_;
};

} // namespace

bool eliminateBoundsChecks(ir::Function &f) {
  ir::removeUnreachableBlocks(f);
  return Analysis(f).run();
}

} // namespace wc
