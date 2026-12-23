// Slot promotion (scalar replacement of aggregates). A small array or struct slot
// whose parts are only ever named by field numbers and constant indices is split
// into one SSA variable per scalar, so its contents live in values rather than
// memory.
//
// Where the whole object's address is still needed (a call argument or result,
// or the source of a splat into an array left in memory) the slot's memory is
// filled just before, or read back just after.
//
// Phis are placed on iterated dominance frontiers, only where the variable is
// live (Cytron et al., pruned SSA).
#include <algorithm>
#include <map>
#include <unordered_map>
#include <unordered_set>

#include "core/dominators.h"
#include "core/passes.h"

namespace wc {
namespace {

using ir::BasicBlock;
using ir::Instr;
using ir::Opcode;
using ir::ResultKind;

// Larger objects are left alone: each word becomes a variable with its own phis.
constexpr std::uint64_t kMaxSlotWords = 32;
constexpr std::uint64_t kMaxFunctionWords = 256;

// The storage an address instruction names: a slot and a word within it.
struct Location {
  std::uint32_t slot;
  std::uint64_t offset;
};

class Promoter {
public:
  Promoter(const ir::Module &m, ir::Function &f) : module_(m), f_(f) {}

  bool run() {
    ir::removeUnreachableBlocks(f_);
    if (!chooseSlots())
      return false;
    ir::DominatorTree dom(f_);
    placePhis(dom);
    rename(dom);
    finish();
    return true;
  }

private:
  // ---- Which slots ----

  bool chooseSlots() {
    std::vector<bool> rejected(f_.slots.size(), false);
    // Reverse postorder sees an address before every use of it.
    for (BasicBlock *b : ir::reversePostorder(f_))
      for (const auto &i : b->instrs) {
        if (i->op == Opcode::SlotAddr)
          locations_[i.get()] = {i->index, 0};
        for (std::size_t k = 0; k < i->operands.size(); ++k) {
          auto it = locations_.find(i->operands[k]);
          if (it == locations_.end())
            continue;
          Location base = it->second; // Not a reference: the map may grow.
          switch (i->op) {
          case Opcode::FieldAddr:
            locations_[i.get()] = {
                base.slot, base.offset + fieldOffset(*i->operands[0]->type,
                                                     i->index)};
            break;
          case Opcode::ElemAddr: {
            const Instr *index = i->operands[1];
            const Type *array = i->operands[0]->type;
            if (index->op == Opcode::Const && index->intValue >= 0 &&
                index->intValue < std::int64_t{array->length})
              locations_[i.get()] = {
                  base.slot,
                  base.offset + static_cast<std::uint64_t>(index->intValue) *
                                    array->element->words};
            else
              rejected[base.slot] = true;
            break;
          }
          case Opcode::Load:
          case Opcode::Store:
          case Opcode::Copy:
          case Opcode::Splat:
          case Opcode::Call:
            break;
          default:
            rejected[base.slot] = true;
            break;
          }
        }
      }
    // An address derived from a rejected slot with a variable index was never
    // recorded, so nothing built on it needs checking.

    firstVariable_.assign(f_.slots.size(), kNone);
    std::uint64_t total = 0;
    for (std::size_t s = 0; s < f_.slots.size(); ++s) {
      std::uint64_t words = f_.slots[s]->words;
      if (rejected[s] || words > kMaxSlotWords ||
          total + words > kMaxFunctionWords)
        continue;
      firstVariable_[s] = static_cast<std::uint32_t>(total);
      total += words;
      for (std::uint64_t w = 0; w < words; ++w)
        types_.push_back(leafType(f_.slots[s], w));
    }
    return total != 0;
  }

  std::uint64_t fieldOffset(const Type &type, std::uint32_t field) const {
    const StructInfo &s = module_.types->structAt(type.structIndex);
    std::uint64_t offset = 0;
    for (std::uint32_t k = 0; k < field; ++k)
      offset += s.fields[k].type->words;
    return offset;
  }

  const Type *leafType(const Type *type, std::uint64_t word) const {
    while (type->isAggregate()) {
      if (type->kind == TypeKind::Array) {
        type = type->element;
        word %= type->words;
        continue;
      }
      for (const StructField &f :
           module_.types->structAt(type->structIndex).fields) {
        if (word < f.type->words) {
          type = f.type;
          break;
        }
        word -= f.type->words;
      }
    }
    return type;
  }

  // The first variable of the object at `address`, or kNone if it stays in
  // memory.
  std::uint32_t variableAt(const Instr *address) const {
    auto it = locations_.find(address);
    if (it == locations_.end() || firstVariable_[it->second.slot] == kNone)
      return kNone;
    return firstVariable_[it->second.slot] +
           static_cast<std::uint32_t>(it->second.offset);
  }

  // ---- What each instruction reads and writes ----

  template <typename Read, typename Write>
  void effects(const Instr &i, Read read, Write write) const {
    auto each = [&](const Instr *address, auto &&action) {
      std::uint32_t first = variableAt(address);
      if (first == kNone)
        return;
      for (std::uint64_t w = 0; w < address->type->words; ++w)
        action(first + static_cast<std::uint32_t>(w));
    };
    switch (i.op) {
    case Opcode::Load:
      each(i.operands[0], read);
      break;
    case Opcode::Store:
      each(i.operands[0], write);
      break;
    case Opcode::Copy:
      each(i.operands[1], read);
      each(i.operands[0], write);
      break;
    case Opcode::Splat:
      if (i.operands[1]->kind == ResultKind::Address)
        each(i.operands[1], read);
      each(i.operands[0], write);
      break;
    case Opcode::Call: {
      bool hasResult = module_.functions[i.index]->result->isAggregate();
      for (std::size_t k = hasResult; k < i.operands.size(); ++k)
        if (i.operands[k]->kind == ResultKind::Address)
          each(i.operands[k], read);
      if (hasResult)
        each(i.operands[0], write);
      break;
    }
    default:
      break;
    }
  }

  // ---- Phis ----

  void placePhis(const ir::DominatorTree &dom) {
    std::unordered_map<BasicBlock *, std::vector<BasicBlock *>> frontier;
    for (BasicBlock *b : dom.order()) {
      if (b->preds.size() < 2)
        continue;
      for (BasicBlock *p : b->preds)
        for (BasicBlock *runner = p; runner != dom.idom(b);
             runner = dom.idom(runner)) {
          auto &list = frontier[runner];
          if (list.empty() || list.back() != b)
            list.push_back(b);
        }
    }

    std::size_t n = types_.size();
    std::vector<std::vector<BasicBlock *>> writers(n), readers(n);
    for (BasicBlock *b : dom.order()) {
      std::vector<bool> written(n, false), exposed(n, false);
      for (const auto &i : b->instrs)
        effects(
            *i,
            [&](std::uint32_t v) {
              if (!written[v] && !exposed[v]) {
                exposed[v] = true;
                readers[v].push_back(b);
              }
            },
            [&](std::uint32_t v) {
              if (!written[v]) {
                written[v] = true;
                writers[v].push_back(b);
              }
            });
    }

    for (std::uint32_t v = 0; v < n; ++v) {
      // Blocks on whose entry the variable's value may still be read.
      std::unordered_set<BasicBlock *> defines(writers[v].begin(),
                                               writers[v].end());
      std::unordered_set<BasicBlock *> live(readers[v].begin(),
                                            readers[v].end());
      std::vector<BasicBlock *> work = readers[v];
      while (!work.empty()) {
        BasicBlock *b = work.back();
        work.pop_back();
        for (BasicBlock *p : b->preds)
          if (!defines.count(p) && live.insert(p).second)
            work.push_back(p);
      }

      std::unordered_set<BasicBlock *> placed;
      work = writers[v];
      while (!work.empty()) {
        BasicBlock *b = work.back();
        work.pop_back();
        for (BasicBlock *join : frontier[b]) {
          if (!live.count(join) || !placed.insert(join).second)
            continue;
          auto phi = make(Opcode::Phi, ResultKind::Value, types_[v], join);
          phis_[join].push_back({v, std::move(phi)});
          work.push_back(join);
        }
      }
    }
  }

  // ---- Renaming ----

  static std::unique_ptr<Instr> make(Opcode op, ResultKind kind,
                                     const Type *type, BasicBlock *b) {
    auto i = std::make_unique<Instr>();
    i->op = op;
    i->kind = kind;
    i->type = type;
    i->parent = b;
    return i;
  }

  void define(std::uint32_t v, Instr *value) {
    current_[v].push_back(ir::resolve(replaced_, value));
    trail_.push_back(v);
  }

  Instr *valueOf(std::uint32_t v) {
    if (!current_[v].empty())
      return current_[v].back();
    // No write reaches here, so nothing can observe what we pick.
    Instr *&zero = zeros_[types_[v]];
    if (!zero) {
      auto i = make(Opcode::Const, ResultKind::Value, types_[v], f_.entry());
      zero = i.get();
      undefined_.push_back(std::move(i));
    }
    return zero;
  }

  void rename(const ir::DominatorTree &dom) {
    current_.assign(types_.size(), {});
    struct Visit {
      BasicBlock *block;
      std::size_t trailSize;
      std::size_t child = 0;
    };
    std::vector<Visit> stack;
    auto enter = [&](BasicBlock *b) {
      stack.push_back({b, trail_.size()});
      block(b);
    };
    enter(f_.entry());
    while (!stack.empty()) {
      Visit &top = stack.back();
      const auto &children = dom.children(top.block);
      if (top.child < children.size()) {
        enter(children[top.child++]);
        continue;
      }
      while (trail_.size() > top.trailSize) {
        current_[trail_.back()].pop_back();
        trail_.pop_back();
      }
      stack.pop_back();
    }
  }

  void block(BasicBlock *b) {
    std::vector<std::unique_ptr<Instr>> old = std::move(b->instrs);
    b->instrs.clear();
    for (auto &[v, phi] : phis_[b])
      define(v, phi.get());
    for (auto &i : old)
      rewrite(b, i);

    std::vector<BasicBlock *> done;
    for (BasicBlock *s : b->successors()) {
      if (std::find(done.begin(), done.end(), s) != done.end())
        continue;
      done.push_back(s);
      for (auto &[v, phi] : phis_[s]) {
        phi->operands.push_back(valueOf(v));
        phi->incoming.push_back(b);
      }
    }
  }

  // ---- Emitting ----

  Instr *append(BasicBlock *b, Opcode op, ResultKind kind, const Type *type,
                std::vector<Instr *> operands = {}) {
    auto i = make(op, kind, type, b);
    i->operands = std::move(operands);
    Instr *raw = i.get();
    b->instrs.push_back(std::move(i));
    return raw;
  }

  // Appends the address of one scalar of the object at `base`.
  Instr *leafAddress(BasicBlock *b, Instr *base, std::uint64_t word) {
    while (base->type->isAggregate()) {
      const Type *type = base->type;
      if (type->kind == TypeKind::Array) {
        Instr *index = append(b, Opcode::Const, ResultKind::Value,
                              module_.types->intType());
        index->intValue =
            static_cast<std::int64_t>(word / type->element->words);
        word %= type->element->words;
        base = append(b, Opcode::ElemAddr, ResultKind::Address, type->element,
                      {base, index});
        continue;
      }
      const StructInfo &s = module_.types->structAt(type->structIndex);
      std::uint32_t field = 0;
      for (; word >= s.fields[field].type->words; ++field)
        word -= s.fields[field].type->words;
      base = append(b, Opcode::FieldAddr, ResultKind::Address,
                    s.fields[field].type, {base});
      base->index = field;
    }
    return base;
  }

  // The scalars of the object at `address`, loaded if it is in memory.
  std::vector<Instr *> readObject(BasicBlock *b, Instr *address) {
    std::uint32_t first = variableAt(address);
    std::vector<Instr *> values;
    for (std::uint64_t w = 0; w < address->type->words; ++w) {
      if (first != kNone) {
        values.push_back(valueOf(first + static_cast<std::uint32_t>(w)));
        continue;
      }
      Instr *from = leafAddress(b, address, w);
      values.push_back(
          append(b, Opcode::Load, ResultKind::Value, from->type, {from}));
    }
    return values;
  }

  void storeObject(BasicBlock *b, Instr *address,
                   const std::vector<Instr *> &values) {
    for (std::size_t w = 0; w < values.size(); ++w) {
      Instr *to = leafAddress(b, address, w);
      append(b, Opcode::Store, ResultKind::None, module_.types->voidType(),
             {to, values[w]});
    }
  }

  // Makes the slot's memory current, for an instruction that reads it.
  void spill(BasicBlock *b, Instr *address) {
    if (variableAt(address) != kNone)
      storeObject(b, address, readObject(b, address));
  }

  void rewrite(BasicBlock *b, std::unique_ptr<Instr> &owned) {
    Instr &i = *owned;
    auto keep = [&] { b->instrs.push_back(std::move(owned)); };
    // Dropped instructions stay alive: the replacement map is keyed by them.
    auto drop = [&] { dropped_.push_back(std::move(owned)); };

    switch (i.op) {
    case Opcode::Load: {
      std::uint32_t v = variableAt(i.operands[0]);
      if (v == kNone)
        return keep();
      replaced_[&i] = valueOf(v);
      return drop();
    }
    case Opcode::Store: {
      std::uint32_t v = variableAt(i.operands[0]);
      if (v == kNone)
        return keep();
      define(v, i.operands[1]);
      return drop();
    }
    case Opcode::Copy: {
      Instr *to = i.operands[0], *from = i.operands[1];
      std::uint32_t target = variableAt(to);
      if (target == kNone && variableAt(from) == kNone)
        return keep();
      // Everything is read before anything is written, as copy requires.
      std::vector<Instr *> values = readObject(b, from);
      if (target == kNone)
        storeObject(b, to, values);
      else
        for (std::size_t w = 0; w < values.size(); ++w)
          define(target + static_cast<std::uint32_t>(w), values[w]);
      return drop();
    }
    case Opcode::Splat: {
      Instr *to = i.operands[0], *element = i.operands[1];
      bool aggregate = element->kind == ResultKind::Address;
      std::uint32_t target = variableAt(to);
      if (target == kNone) {
        if (aggregate)
          spill(b, element);
        return keep();
      }
      std::vector<Instr *> values = aggregate ? readObject(b, element)
                                              : std::vector<Instr *>{element};
      for (std::uint64_t w = 0; w < to->type->words; ++w)
        define(target + static_cast<std::uint32_t>(w),
               values[w % values.size()]);
      return drop();
    }
    case Opcode::Call: {
      bool hasResult = module_.functions[i.index]->result->isAggregate();
      for (std::size_t k = hasResult; k < i.operands.size(); ++k)
        if (i.operands[k]->kind == ResultKind::Address)
          spill(b, i.operands[k]);
      Instr *result = hasResult ? i.operands[0] : nullptr;
      keep();
      if (result && variableAt(result) != kNone) {
        std::uint32_t first = variableAt(result);
        for (std::uint64_t w = 0; w < result->type->words; ++w) {
          Instr *from = leafAddress(b, result, w);
          define(first + static_cast<std::uint32_t>(w),
                 append(b, Opcode::Load, ResultKind::Value, from->type, {from}));
        }
      }
      return;
    }
    default:
      return keep();
    }
  }

  // ---- Tidying ----

  void finish() {
    for (auto &b : f_.blocks) {
      auto &list = phis_[b.get()];
      for (std::size_t k = list.size(); k-- > 0;)
        b->instrs.insert(b->instrs.begin(), std::move(list[k].second));
    }
    auto &entry = f_.entry()->instrs;
    for (auto &zero : undefined_)
      entry.insert(entry.begin(), std::move(zero));
    ir::replaceAllUses(f_, replaced_);
    removeUnusedAddresses();
    ir::removeTrivialPhis(f_);
    compactSlots();
  }

  // Addresses of promoted slots that no instruction needs any more.
  void removeUnusedAddresses() {
    for (bool changed = true; changed;) {
      std::unordered_set<const Instr *> used;
      for (const auto &b : f_.blocks)
        for (const auto &i : b->instrs)
          used.insert(i->operands.begin(), i->operands.end());
      changed = false;
      for (auto &b : f_.blocks)
        changed |= std::erase_if(b->instrs, [&](const auto &i) {
                     return (i->op == Opcode::SlotAddr ||
                             i->op == Opcode::FieldAddr ||
                             i->op == Opcode::ElemAddr) &&
                            variableAt(i.get()) != kNone && !used.count(i.get());
                   }) != 0;
    }
  }

  void compactSlots() {
    std::vector<std::uint32_t> renumbered(f_.slots.size(), kNone);
    for (const auto &b : f_.blocks)
      for (const auto &i : b->instrs)
        if (i->op == Opcode::SlotAddr)
          renumbered[i->index] = 0;
    std::vector<const Type *> slots;
    for (std::size_t s = 0; s < f_.slots.size(); ++s)
      if (renumbered[s] != kNone) {
        renumbered[s] = static_cast<std::uint32_t>(slots.size());
        slots.push_back(f_.slots[s]);
      }
    for (auto &b : f_.blocks)
      for (auto &i : b->instrs)
        if (i->op == Opcode::SlotAddr)
          i->index = renumbered[i->index];
    f_.slots = std::move(slots);
  }

  static constexpr std::uint32_t kNone = ~std::uint32_t{0};

  const ir::Module &module_;
  ir::Function &f_;
  std::unordered_map<const Instr *, Location> locations_;
  std::vector<std::uint32_t> firstVariable_; // Per slot; kNone if not promoted.
  std::vector<const Type *> types_;          // Per variable.
  std::unordered_map<BasicBlock *,
                     std::vector<std::pair<std::uint32_t,
                                           std::unique_ptr<Instr>>>>
      phis_;
  std::vector<std::vector<Instr *>> current_; // Per variable, innermost last.
  std::vector<std::uint32_t> trail_;          // Variables defined, to undo.
  ir::Replacements replaced_;
  std::vector<std::unique_ptr<Instr>> dropped_;
  std::map<const Type *, Instr *> zeros_;
  std::vector<std::unique_ptr<Instr>> undefined_;
};

} // namespace

bool promoteSlots(const ir::Module &m, ir::Function &f) {
  return Promoter(m, f).run();
}

} // namespace wc
