#include "core/ir.h"

#include <algorithm>
#include <unordered_set>

#include "runtime/shared.h"

namespace wc::ir {

const char *name(Opcode op) {
  switch (op) {
  case Opcode::Const: return "const";
  case Opcode::Param: return "param";
  case Opcode::ResultAddr: return "result.addr";
  case Opcode::Phi: return "phi";
  case Opcode::Add: return "add";
  case Opcode::Sub: return "sub";
  case Opcode::Mul: return "mul";
  case Opcode::Neg: return "neg";
  case Opcode::SDiv: return "sdiv";
  case Opcode::SRem: return "srem";
  case Opcode::FAdd: return "fadd";
  case Opcode::FSub: return "fsub";
  case Opcode::FMul: return "fmul";
  case Opcode::FDiv: return "fdiv";
  case Opcode::FNeg: return "fneg";
  case Opcode::Eq: return "eq";
  case Opcode::Ne: return "ne";
  case Opcode::Lt: return "lt";
  case Opcode::Le: return "le";
  case Opcode::Gt: return "gt";
  case Opcode::Ge: return "ge";
  case Opcode::Not: return "not";
  case Opcode::IntToFloat: return "itof";
  case Opcode::FloatToInt: return "ftoi";
  case Opcode::SlotAddr: return "slot.addr";
  case Opcode::FieldAddr: return "field.addr";
  case Opcode::ElemAddr: return "elem.addr";
  case Opcode::Load: return "load";
  case Opcode::Store: return "store";
  case Opcode::Copy: return "copy";
  case Opcode::Splat: return "splat";
  case Opcode::Enter: return "enter";
  case Opcode::Check: return "check";
  case Opcode::Leave: return "leave";
  case Opcode::Call: return "call";
  case Opcode::Print: return "print";
  case Opcode::Br: return "br";
  case Opcode::CondBr: return "condbr";
  case Opcode::Ret: return "ret";
  }
  return "?";
}

std::size_t Function::instructionCount() const {
  std::size_t n = 0;
  for (const auto &b : blocks)
    n += b->instrs.size();
  return n;
}

void computePreds(Function &f) {
  for (auto &b : f.blocks)
    b->preds.clear();
  for (auto &b : f.blocks)
    for (BasicBlock *s : b->successors())
      // A condbr with equal targets still gives one predecessor entry.
      if (std::find(s->preds.begin(), s->preds.end(), b.get()) ==
          s->preds.end())
        s->preds.push_back(b.get());
}

std::vector<BasicBlock *> reversePostorder(const Function &f) {
  std::vector<BasicBlock *> order;
  std::unordered_set<BasicBlock *> seen{f.entry()};
  // Iterative depth-first search: (block, next successor to visit).
  std::vector<std::pair<BasicBlock *, std::size_t>> stack{{f.entry(), 0}};
  while (!stack.empty()) {
    auto &[block, next] = stack.back();
    Instr *t = block->terminator();
    if (t && next < t->targets.size()) {
      // Last target first, so the reversed order lists the first target first.
      BasicBlock *s = t->targets[t->targets.size() - 1 - next++];
      if (seen.insert(s).second)
        stack.push_back({s, 0});
      continue;
    }
    order.push_back(block);
    stack.pop_back();
  }
  std::reverse(order.begin(), order.end());
  return order;
}

bool removeUnreachableBlocks(Function &f) {
  std::vector<BasicBlock *> order = reversePostorder(f);
  std::unordered_set<BasicBlock *> live(order.begin(), order.end());
  bool changed = live.size() != f.blocks.size();
  if (changed) {
    for (BasicBlock *b : order)
      for (auto &i : b->instrs) {
        if (i->op != Opcode::Phi)
          continue;
        for (std::size_t k = i->incoming.size(); k-- > 0;)
          if (!live.count(i->incoming[k])) {
            i->incoming.erase(i->incoming.begin() + static_cast<long>(k));
            i->operands.erase(i->operands.begin() + static_cast<long>(k));
          }
      }
    std::erase_if(f.blocks, [&](const std::unique_ptr<BasicBlock> &b) {
      return !live.count(b.get());
    });
  }
  computePreds(f);
  return changed;
}

Instr *resolve(const Replacements &map, Instr *i) {
  for (auto it = map.find(i); it != map.end(); it = map.find(i))
    i = it->second;
  return i;
}

void replaceAllUses(Function &f, const Replacements &map) {
  if (map.empty())
    return;
  for (auto &b : f.blocks)
    for (auto &i : b->instrs)
      for (Instr *&operand : i->operands)
        operand = resolve(map, operand);
}

bool removeTrivialPhis(Function &f) {
  Replacements map;
  bool again = true;
  while (again) {
    again = false;
    for (auto &b : f.blocks)
      for (auto &i : b->instrs) {
        if (i->op != Opcode::Phi || map.count(i.get()))
          continue;
        Instr *only = nullptr;
        bool trivial = true;
        for (Instr *operand : i->operands) {
          Instr *value = resolve(map, operand);
          if (value == i.get() || value == only)
            continue;
          if (only) {
            trivial = false;
            break;
          }
          only = value;
        }
        if (trivial && only) {
          map[i.get()] = only;
          again = true;
        }
      }
  }
  if (map.empty())
    return false;
  replaceAllUses(f, map);
  for (auto &b : f.blocks)
    std::erase_if(b->instrs, [&](const std::unique_ptr<Instr> &i) {
      return map.count(i.get()) != 0;
    });
  return true;
}

bool mayTrap(const Instr &i) {
  auto constant = [](const Instr *v) { return v->op == Opcode::Const; };
  switch (i.op) {
  case Opcode::SDiv: {
    const Instr *d = i.operands[1];
    return !(constant(d) && d->intValue != 0 && d->intValue != -1);
  }
  case Opcode::SRem: {
    const Instr *d = i.operands[1];
    return !(constant(d) && d->intValue != 0); // x % -1 is 0, never a trap.
  }
  case Opcode::ElemAddr: {
    if (i.proven)
      return false;
    const Instr *index = i.operands[1];
    std::int64_t length = i.operands[0]->type->length;
    return !(constant(index) && index->intValue >= 0 &&
             index->intValue < length);
  }
  case Opcode::Enter:
  case Opcode::Check:
  case Opcode::Call:
    return true;
  default:
    return false;
  }
}

bool hasSideEffects(const Instr &i) {
  switch (i.op) {
  case Opcode::Store:
  case Opcode::Copy:
  case Opcode::Splat:
  case Opcode::Enter:
  case Opcode::Check:
  case Opcode::Leave:
  case Opcode::Call:
  case Opcode::Print:
    return true;
  default:
    return i.isTerminator();
  }
}

namespace {

class Printer {
public:
  Printer(const Module &m, const Function &f, const SourceFile *source)
      : module_(m), function_(f), source_(source) {
    std::uint32_t value = 0, block = 0;
    for (const auto &b : f.blocks) {
      blocks_[b.get()] = block++;
      for (const auto &i : b->instrs)
        if (i->kind != ResultKind::None)
          values_[i.get()] = value++;
    }
  }

  std::string run() {
    out_ = "function @" + function_.name + "(";
    for (std::size_t i = 0; i < function_.params.size(); ++i)
      out_ += (i ? ", " : "") + function_.params[i]->name;
    out_ += ") -> " + function_.result->name + " frame " +
            std::to_string(function_.frameWords) + " {\n";
    for (std::size_t i = 0; i < function_.slots.size(); ++i)
      out_ += "  slot $" + std::to_string(i) + " : " +
              function_.slots[i]->name + "\n";
    for (const auto &b : function_.blocks) {
      out_ += label(b.get()) + ":";
      if (!b->preds.empty()) {
        std::vector<std::uint32_t> preds;
        for (BasicBlock *p : b->preds)
          preds.push_back(blocks_.at(p));
        std::sort(preds.begin(), preds.end());
        out_ += "  ; preds";
        for (std::uint32_t p : preds)
          out_ += " b" + std::to_string(p);
      }
      out_ += '\n';
      for (const auto &i : b->instrs)
        instruction(*i);
    }
    return out_ + "}\n";
  }

private:
  std::string label(const BasicBlock *b) const {
    auto it = blocks_.find(b);
    return it == blocks_.end() ? "b?" : "b" + std::to_string(it->second);
  }
  std::string value(const Instr *i) const {
    auto it = values_.find(i);
    return it == values_.end() ? "%?" : "%" + std::to_string(it->second);
  }

  std::string constant(const Instr &i) const {
    char buf[kFormatBufferSize];
    if (i.type->kind == TypeKind::Float)
      return std::string(buf, formatFloat(i.floatValue, buf));
    if (i.type->kind == TypeKind::Bool)
      return i.intValue ? "true" : "false";
    return std::to_string(i.intValue);
  }

  void instruction(const Instr &i) {
    out_ += "  ";
    if (i.kind != ResultKind::None)
      out_ += value(&i) + " = ";
    out_ += name(i.op);

    switch (i.op) {
    case Opcode::Const:
      out_ += " " + constant(i);
      break;
    case Opcode::Param:
      out_ += " " + std::to_string(i.index);
      break;
    case Opcode::Phi:
      for (std::size_t k = 0; k < i.operands.size(); ++k)
        out_ += std::string(k ? "," : "") + " [" + value(i.operands[k]) + ", " +
                label(i.incoming[k]) + "]";
      break;
    case Opcode::SlotAddr:
      out_ += " $" + std::to_string(i.index);
      break;
    case Opcode::Call: {
      out_ += " @" + module_.functions[i.index]->name + "(";
      for (std::size_t k = 0; k < i.operands.size(); ++k)
        out_ += (k ? ", " : "") + value(i.operands[k]);
      out_ += ")";
      break;
    }
    case Opcode::Enter:
    case Opcode::Leave:
      out_ += " " + std::to_string(i.words);
      break;
    case Opcode::Check:
      out_ += " " + std::to_string(i.index) + ", " + std::to_string(i.words);
      break;
    default: {
      bool first = true;
      for (const Instr *operand : i.operands) {
        out_ += (first ? " " : ", ") + value(operand);
        first = false;
      }
      if (i.op == Opcode::FieldAddr)
        out_ += ", " + std::to_string(i.index);
      if (i.proven)
        out_ += " in-bounds";
      for (const BasicBlock *t : i.targets) {
        out_ += (first ? " " : ", ") + label(t);
        first = false;
      }
      break;
    }
    }

    if (i.kind == ResultKind::Value)
      out_ += " : " + i.type->name;
    else if (i.kind == ResultKind::Address)
      out_ += " : &" + i.type->name;
    // Offset 0 marks an address a pass made up: no source, and it cannot trap.
    if (source_ && i.offset && (i.op == Opcode::SDiv || i.op == Opcode::SRem ||
                    i.op == Opcode::ElemAddr || i.op == Opcode::Enter ||
                    i.op == Opcode::Check)) {
      LineColumn at = source_->locate(i.offset);
      out_ += " @" + std::to_string(at.line) + ":" + std::to_string(at.column);
    }
    out_ += '\n';
  }

  const Module &module_;
  const Function &function_;
  const SourceFile *source_;
  std::unordered_map<const Instr *, std::uint32_t> values_;
  std::unordered_map<const BasicBlock *, std::uint32_t> blocks_;
  std::string out_;
};

} // namespace

std::string print(const Module &m, const Function &f,
                  const SourceFile *source) {
  return Printer(m, f, source).run();
}

std::string print(const Module &m, const SourceFile *source) {
  std::string out;
  for (const auto &f : m.functions) {
    if (!out.empty())
      out += '\n';
    out += print(m, *f, source);
  }
  return out;
}

} // namespace wc::ir
