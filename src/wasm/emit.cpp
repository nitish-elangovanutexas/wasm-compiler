// How the IR maps onto WebAssembly:
//
//  - Scalars are locals: int is i64, float f64, bool i32. A value used once, in
//    the block that computes it, is computed on the operand stack where it is
//    used, unless it can trap.
//  - Arrays and structs live in linear memory, eight bytes a scalar, on a stack
//    that grows upwards from address 0. Addresses are i32.
//  - Recursion limits are two counters in globals. The engine's own call stack
//    is not ours to check: a host must provide enough for 5000 frames.
//  - Control flow is rebuilt from the dominator tree (N. Ramsey, "Beyond
//    Relooper", 2022): a loop header opens a `loop`, a block with several
//    forward predecessors follows a `block`, and branches become `br`. It
//    applies because lowering and the passes only produce reducible graphs.
#include "wasm/emit.h"

#include <algorithm>
#include <limits>
#include <optional>
#include <unordered_map>

#include "core/dominators.h"
#include "runtime/shared.h"

namespace wc::wasm {
namespace {

using ir::BasicBlock;
using ir::Instr;
using ir::Opcode;
using ir::ResultKind;

constexpr std::uint32_t kPrintInt = 0, kPrintFloat = 1, kPrintBool = 2,
                        kTrap = 3, kImports = 4;
constexpr std::uint32_t kStackPointer = 0, kDepth = 1, kWords = 2;
constexpr std::int64_t kWordBytes = 8;
constexpr std::uint32_t kPageBits = 16;
// Room for the frame words of the deepest recursion (32 MiB) and the slots
// inlining adds (at most 512 words in each of 5000 frames, 20 MiB).
constexpr std::uint32_t kMaxPages = 1024;

ValueType scalarType(const Type *t) {
  switch (t->kind) {
  case TypeKind::Int: return ValueType::I64;
  case TypeKind::Float: return ValueType::F64;
  default: return ValueType::I32;
  }
}

ValueType valueType(const Instr &i) {
  return i.kind == ResultKind::Address ? ValueType::I32 : scalarType(i.type);
}

std::int64_t bytes(const Type *t) {
  return static_cast<std::int64_t>(t->words) * kWordBytes;
}

class FunctionEmitter {
public:
  FunctionEmitter(const ir::Module &m, const SourceFile &source,
                  const ir::Function &f, Function &out, std::uint32_t reserve)
      : module_(m), source_(source), f_(f), out_(out), reserve_(reserve),
        dom_(f) {}

  void run(const FunctionType &type) {
    parameters_ = static_cast<std::uint32_t>(type.params.size());
    for (std::size_t i = 0; i < dom_.order().size(); ++i)
      number_[dom_.order()[i]] = i;
    layoutSlots();
    countUses();
    chooseDeferred();

    if (frameBytes_) {
      frameBase_ = newLocal(ValueType::I32);
      constant32(frameBytes_);
      emit(Op::Call, reserve_);
      emit(Op::LocalSet, frameBase_);
    }
    tree(f_.entry());
    // Every path leaves by `return`; this satisfies the type checker.
    emit(Op::Unreachable);
  }

private:
  // ---- Preparation ----

  void layoutSlots() {
    std::int64_t offset = 0;
    for (const Type *t : f_.slots) {
      slotOffsets_.push_back(offset);
      offset += bytes(t);
    }
    frameBytes_ = offset;
  }

  void countUses() {
    for (const auto &b : f_.blocks)
      for (const auto &i : b->instrs)
        for (std::size_t k = 0; k < i->operands.size(); ++k) {
          Use &use = uses_[i->operands[k]];
          ++use.count;
          use.user = i.get();
          use.block = i->op == Opcode::Phi ? i->incoming[k] : i->parent;
        }
  }

  // Cannot trap, reads no memory and changes nothing: may run at any point
  // after its operands.
  static bool isPure(const Instr &i) {
    switch (i.op) {
    case Opcode::Add:
    case Opcode::Sub:
    case Opcode::Mul:
    case Opcode::Neg:
    case Opcode::FAdd:
    case Opcode::FSub:
    case Opcode::FMul:
    case Opcode::FDiv:
    case Opcode::FNeg:
    case Opcode::Eq:
    case Opcode::Ne:
    case Opcode::Lt:
    case Opcode::Le:
    case Opcode::Gt:
    case Opcode::Ge:
    case Opcode::Not:
    case Opcode::IntToFloat:
    case Opcode::FloatToInt:
      return true;
    case Opcode::SDiv:
    case Opcode::SRem:
    case Opcode::ElemAddr:
      return !ir::mayTrap(i);
    default:
      return false;
    }
  }

  void chooseDeferred() {
    for (const auto &b : f_.blocks)
      for (const auto &i : b->instrs) {
        auto it = uses_.find(i.get());
        if (it == uses_.end() || it->second.count != 1 || !isPure(*i) ||
            it->second.block != b.get())
          continue;
        const Instr &user = *it->second.user;
        // These read an operand more than once.
        bool repeats = user.op == Opcode::Splat ||
                       ((user.op == Opcode::SDiv || user.op == Opcode::SRem ||
                         user.op == Opcode::ElemAddr) &&
                        ir::mayTrap(user));
        if (!repeats)
          deferred_[i.get()] = true;
      }
  }

  std::uint32_t newLocal(ValueType type) {
    out_.locals.push_back(type);
    return parameters_ + static_cast<std::uint32_t>(out_.locals.size() - 1);
  }

  std::uint32_t localOf(const Instr *i) {
    auto it = locals_.find(i);
    if (it == locals_.end())
      it = locals_.emplace(i, newLocal(valueType(*i))).first;
    return it->second;
  }

  // ---- Emitting ----

  void emit(Op op, std::int64_t value = 0) { out_.body.push_back({op, value}); }
  void constant32(std::int64_t v) { emit(Op::I32Const, v); }
  void constant64(std::int64_t v) { emit(Op::I64Const, v); }

  void addConstant(std::int64_t v) {
    if (v) {
      constant32(v);
      emit(Op::I32Add);
    }
  }

  // Stops the program if the i32 on the stack is not zero.
  void trapIf(TrapKind kind, std::uint32_t offset) {
    LineColumn at = source_.locate(offset);
    emit(Op::If);
    constant32(static_cast<std::int32_t>(kind));
    constant32(at.line);
    constant32(at.column);
    emit(Op::Call, kTrap);
    emit(Op::Unreachable);
    emit(Op::End);
  }

  // Pushes the value of `v`.
  void push(const Instr *v) {
    switch (v->op) {
    case Opcode::Const:
      if (v->type->kind == TypeKind::Float)
        out_.body.push_back({Op::F64Const, 0, v->floatValue});
      else if (v->type->kind == TypeKind::Bool)
        constant32(v->intValue != 0);
      else
        constant64(v->intValue);
      return;
    case Opcode::Param:
      emit(Op::LocalGet, (f_.result->isAggregate() ? 1 : 0) + v->index);
      return;
    case Opcode::ResultAddr:
      emit(Op::LocalGet, 0);
      return;
    case Opcode::SlotAddr:
      emit(Op::LocalGet, frameBase_);
      addConstant(slotOffsets_[v->index]);
      return;
    case Opcode::FieldAddr: {
      const Instr *base = v->operands[0];
      const StructInfo &s = module_.types->structAt(base->type->structIndex);
      std::int64_t offset = 0;
      for (std::uint32_t k = 0; k < v->index; ++k)
        offset += bytes(s.fields[k].type);
      push(base);
      addConstant(offset);
      return;
    }
    default:
      if (deferred_.count(v))
        compute(*v);
      else
        emit(Op::LocalGet, localOf(v));
      return;
    }
  }

  // Computes a value instruction onto the stack, trapping first if it must.
  void compute(const Instr &i) {
    auto operand = [&](std::size_t k) { push(i.operands[k]); };
    auto unary = [&](Op op) {
      operand(0);
      emit(op);
    };
    auto binary = [&](Op op) {
      operand(0);
      operand(1);
      emit(op);
    };
    TypeKind kind = i.operands.empty() ? TypeKind::Void
                                       : i.operands[0]->type->kind;
    auto compare = [&](Op integer, Op floating) {
      binary(kind == TypeKind::Float ? floating : integer);
    };
    switch (i.op) {
    case Opcode::Add: return binary(Op::I64Add);
    case Opcode::Sub: return binary(Op::I64Sub);
    case Opcode::Mul: return binary(Op::I64Mul);
    case Opcode::Neg:
      constant64(0);
      operand(0);
      return emit(Op::I64Sub);
    case Opcode::SDiv:
    case Opcode::SRem:
      if (ir::mayTrap(i)) {
        operand(1);
        constant64(0);
        emit(Op::I64Eq);
        trapIf(TrapKind::DivByZero, i.offset);
        if (i.op == Opcode::SDiv) {
          operand(0);
          constant64(std::numeric_limits<std::int64_t>::min());
          emit(Op::I64Eq);
          operand(1);
          constant64(-1);
          emit(Op::I64Eq);
          emit(Op::I32And);
          trapIf(TrapKind::IntOverflow, i.offset);
        }
      }
      // rem_s of the minimum by -1 is 0 in WebAssembly, as SPEC.md wants.
      return binary(i.op == Opcode::SDiv ? Op::I64DivS : Op::I64RemS);
    case Opcode::FAdd: return binary(Op::F64Add);
    case Opcode::FSub: return binary(Op::F64Sub);
    case Opcode::FMul: return binary(Op::F64Mul);
    case Opcode::FDiv: return binary(Op::F64Div);
    case Opcode::FNeg: return unary(Op::F64Neg);
    case Opcode::Eq:
      return compare(kind == TypeKind::Bool ? Op::I32Eq : Op::I64Eq, Op::F64Eq);
    case Opcode::Ne:
      return compare(kind == TypeKind::Bool ? Op::I32Ne : Op::I64Ne, Op::F64Ne);
    case Opcode::Lt: return compare(Op::I64LtS, Op::F64Lt);
    case Opcode::Le: return compare(Op::I64LeS, Op::F64Le);
    case Opcode::Gt: return compare(Op::I64GtS, Op::F64Gt);
    case Opcode::Ge: return compare(Op::I64GeS, Op::F64Ge);
    case Opcode::Not: return unary(Op::I32Eqz);
    case Opcode::IntToFloat: return unary(Op::F64ConvertI64S);
    case Opcode::FloatToInt: return unary(Op::I64TruncSatF64S);
    case Opcode::ElemAddr: {
      const Type *array = i.operands[0]->type;
      std::int64_t element = bytes(array->element);
      const Instr *index = i.operands[1];
      if (ir::mayTrap(i)) {
        // Unsigned comparison also rejects negative indices.
        operand(1);
        constant64(array->length);
        emit(Op::I64GeU);
        trapIf(TrapKind::OutOfBounds, i.offset);
      }
      operand(0);
      if (index->op == Opcode::Const && !ir::mayTrap(i)) {
        addConstant(index->intValue * element);
        return;
      }
      operand(1);
      emit(Op::I32WrapI64);
      constant32(element);
      emit(Op::I32Mul);
      return emit(Op::I32Add);
    }
    case Opcode::Load:
      operand(0);
      return emit(load(i.type));
    default:
      return;
    }
  }

  static Op load(const Type *t) {
    switch (t->kind) {
    case TypeKind::Int: return Op::I64Load;
    case TypeKind::Float: return Op::F64Load;
    default: return Op::I32Load;
    }
  }
  static Op store(const Type *t) {
    switch (t->kind) {
    case TypeKind::Int: return Op::I64Store;
    case TypeKind::Float: return Op::F64Store;
    default: return Op::I32Store;
    }
  }

  void copyBytes(std::int64_t n) {
    constant32(n);
    emit(Op::MemoryCopy); // Like memmove.
  }

  void splat(const Instr &i) {
    const Type *array = i.operands[0]->type;
    const Type *element = array->element;
    if (!splatPointer_) {
      splatPointer_ = newLocal(ValueType::I32);
      splatCount_ = newLocal(ValueType::I32);
    }
    push(i.operands[0]);
    emit(Op::LocalSet, *splatPointer_);
    constant32(array->length);
    emit(Op::LocalSet, *splatCount_);
    emit(Op::Loop);
    emit(Op::LocalGet, *splatPointer_);
    push(i.operands[1]);
    if (element->isAggregate())
      copyBytes(bytes(element));
    else
      emit(store(element));
    emit(Op::LocalGet, *splatPointer_);
    constant32(bytes(element));
    emit(Op::I32Add);
    emit(Op::LocalSet, *splatPointer_);
    emit(Op::LocalGet, *splatCount_);
    constant32(1);
    emit(Op::I32Sub);
    emit(Op::LocalTee, *splatCount_);
    emit(Op::BrIf, 0);
    emit(Op::End);
  }

  // The stack-overflow condition: `depth` more calls than now, or `words` more
  // frame words, is past a limit.
  void overflowTest(std::uint64_t depth, std::uint64_t words) {
    auto side = [&](std::uint32_t counter, std::uint64_t more,
                    std::uint64_t limit) {
      emit(Op::GlobalGet, counter);
      constant32(static_cast<std::int64_t>(std::min(more, limit + 1)));
      emit(Op::I32Add);
      constant32(static_cast<std::int64_t>(limit));
      emit(Op::I32GtU);
    };
    side(kDepth, depth, kMaxCallDepth);
    side(kWords, words, kMaxStackWords);
    emit(Op::I32Or);
  }

  void adjust(std::uint32_t counter, std::uint64_t by, Op op) {
    emit(Op::GlobalGet, counter);
    constant32(static_cast<std::int64_t>(by));
    emit(op);
    emit(Op::GlobalSet, counter);
  }

  void instruction(const Instr &i) {
    switch (i.op) {
    case Opcode::Const:
    case Opcode::Param:
    case Opcode::ResultAddr:
    case Opcode::SlotAddr:
    case Opcode::FieldAddr: // Recomputed wherever they are used.
    case Opcode::Phi:       // Assigned on the edges in.
      return;
    case Opcode::Store:
      push(i.operands[0]);
      push(i.operands[1]);
      emit(store(i.operands[1]->type));
      return;
    case Opcode::Copy:
      push(i.operands[0]);
      push(i.operands[1]);
      copyBytes(bytes(i.operands[0]->type));
      return;
    case Opcode::Splat:
      splat(i);
      return;
    case Opcode::Enter:
      overflowTest(1, i.words);
      trapIf(TrapKind::StackOverflow, i.offset);
      adjust(kDepth, 1, Op::I32Add);
      adjust(kWords, i.words, Op::I32Add);
      return;
    case Opcode::Check:
      overflowTest(i.index, i.words);
      trapIf(TrapKind::StackOverflow, i.offset);
      return;
    case Opcode::Leave:
      adjust(kDepth, 1, Op::I32Sub);
      adjust(kWords, i.words, Op::I32Sub);
      return;
    case Opcode::Call:
      for (const Instr *a : i.operands)
        push(a);
      emit(Op::Call, kImports + i.index);
      if (i.kind == ResultKind::Value)
        emit(Op::LocalSet, localOf(&i));
      return;
    case Opcode::Print: {
      push(i.operands[0]);
      TypeKind kind = i.operands[0]->type->kind;
      emit(Op::Call, kind == TypeKind::Int     ? kPrintInt
                     : kind == TypeKind::Float ? kPrintFloat
                                               : kPrintBool);
      return;
    }
    case Opcode::Br:
    case Opcode::CondBr:
    case Opcode::Ret:
      return; // Control flow: see tree().
    default:
      if (deferred_.count(&i))
        return;
      compute(i);
      emit(Op::LocalSet, localOf(&i));
      return;
    }
  }

  // ---- Control flow ----

  struct Label {
    Op kind;                  // Loop, Block or If.
    const BasicBlock *target; // What a `br` to it reaches.
  };

  bool isMerge(const BasicBlock *b) const {
    std::size_t forward = 0;
    for (const BasicBlock *p : b->preds)
      forward += number_.at(p) < number_.at(b);
    return forward >= 2;
  }
  bool isLoopHeader(const BasicBlock *b) const {
    return std::any_of(b->preds.begin(), b->preds.end(),
                       [&](const BasicBlock *p) {
                         return number_.at(p) >= number_.at(b);
                       });
  }

  // Emits `x` and everything it dominates. Control never falls out of the end.
  void tree(const BasicBlock *x) {
    std::vector<const BasicBlock *> merges;
    for (const BasicBlock *child : dom_.children(x))
      if (isMerge(child))
        merges.push_back(child);
    // The last in reverse postorder gets the outermost block.
    std::sort(merges.begin(), merges.end(), [&](auto *a, auto *b) {
      return number_.at(a) > number_.at(b);
    });
    if (isLoopHeader(x)) {
      emit(Op::Loop);
      labels_.push_back({Op::Loop, x});
      within(x, merges, 0);
      labels_.pop_back();
      emit(Op::End);
    } else {
      within(x, merges, 0);
    }
  }

  void within(const BasicBlock *x, const std::vector<const BasicBlock *> &merges,
              std::size_t k) {
    if (k < merges.size()) {
      emit(Op::Block);
      labels_.push_back({Op::Block, merges[k]});
      within(x, merges, k + 1);
      labels_.pop_back();
      emit(Op::End);
      tree(merges[k]);
      return;
    }
    for (const auto &i : x->instrs)
      instruction(*i);
    const Instr &t = *x->terminator();
    if (t.op == Opcode::Ret) {
      if (frameBytes_) {
        emit(Op::LocalGet, frameBase_);
        emit(Op::GlobalSet, kStackPointer);
      }
      if (!t.operands.empty())
        push(t.operands[0]);
      emit(Op::Return);
    } else if (t.op == Opcode::Br || t.targets[0] == t.targets[1]) {
      branch(x, t.targets[0]);
    } else {
      push(t.operands[0]);
      emit(Op::If);
      labels_.push_back({Op::If, nullptr});
      branch(x, t.targets[0]);
      emit(Op::Else);
      branch(x, t.targets[1]);
      labels_.pop_back();
      emit(Op::End);
    }
  }

  void branch(const BasicBlock *from, const BasicBlock *to) {
    // The phis of the target take their values at once: push them all, then
    // assign, since one may read another.
    std::vector<const Instr *> assigned;
    for (const auto &i : to->instrs) {
      if (i->op != Opcode::Phi)
        break;
      for (std::size_t k = 0; k < i->operands.size(); ++k)
        if (i->incoming[k] == from && i->operands[k] != i.get()) {
          push(i->operands[k]);
          assigned.push_back(i.get());
          break;
        }
    }
    for (auto it = assigned.rbegin(); it != assigned.rend(); ++it)
      emit(Op::LocalSet, localOf(*it));

    if (number_.at(to) > number_.at(from) && !isMerge(to))
      return tree(to); // Its only way in: put it here.
    for (std::size_t depth = 0; depth < labels_.size(); ++depth)
      if (labels_[labels_.size() - 1 - depth].target == to)
        return emit(Op::Br, static_cast<std::int64_t>(depth));
  }

  struct Use {
    std::size_t count = 0;
    const Instr *user = nullptr;
    const BasicBlock *block = nullptr; // Where the value is needed.
  };

  const ir::Module &module_;
  const SourceFile &source_;
  const ir::Function &f_;
  Function &out_;
  std::uint32_t reserve_;
  ir::DominatorTree dom_;

  std::uint32_t parameters_ = 0;
  std::unordered_map<const BasicBlock *, std::size_t> number_;
  std::vector<std::int64_t> slotOffsets_;
  std::int64_t frameBytes_ = 0;
  std::uint32_t frameBase_ = 0;
  std::unordered_map<const Instr *, Use> uses_;
  std::unordered_map<const Instr *, bool> deferred_;
  std::unordered_map<const Instr *, std::uint32_t> locals_;
  std::optional<std::uint32_t> splatPointer_, splatCount_;
  std::vector<Label> labels_;
};

FunctionType signature(const ir::Function &f) {
  FunctionType t;
  if (f.result->isAggregate())
    t.params.push_back(ValueType::I32);
  else if (f.result->isScalar())
    t.results.push_back(scalarType(f.result));
  for (const Type *p : f.params)
    t.params.push_back(p->isAggregate() ? ValueType::I32 : scalarType(p));
  return t;
}

// reserve(bytes): claims a frame on the memory stack and returns its start,
// growing the memory if needed.
Function reserveFunction(std::uint32_t type) {
  Function f;
  f.name = "rt.reserve";
  f.type = type;
  f.locals = {ValueType::I32, ValueType::I32};
  constexpr std::int64_t size = 0, start = 1, end = 2;
  auto emit = [&](Op op, std::int64_t v = 0) { f.body.push_back({op, v}); };
  auto memoryBytes = [&] {
    emit(Op::MemorySize);
    emit(Op::I32Const, kPageBits);
    emit(Op::I32Shl);
  };
  emit(Op::GlobalGet, kStackPointer);
  emit(Op::LocalTee, start);
  emit(Op::LocalGet, size);
  emit(Op::I32Add);
  emit(Op::LocalTee, end);
  emit(Op::GlobalSet, kStackPointer);
  emit(Op::LocalGet, end);
  memoryBytes();
  emit(Op::I32GtU);
  emit(Op::If);
  emit(Op::LocalGet, end);
  memoryBytes();
  emit(Op::I32Sub);
  emit(Op::I32Const, (1 << kPageBits) - 1);
  emit(Op::I32Add);
  emit(Op::I32Const, kPageBits);
  emit(Op::I32ShrU);
  emit(Op::MemoryGrow);
  emit(Op::I32Const, -1);
  emit(Op::I32Eq);
  emit(Op::If);
  emit(Op::Unreachable); // The host is out of memory.
  emit(Op::End);
  emit(Op::End);
  emit(Op::LocalGet, start);
  return f;
}

} // namespace

Module compile(const ir::Module &m, const SourceFile &source) {
  Module out;
  auto import = [&](const char *name, std::vector<ValueType> params) {
    out.imports.push_back(
        {"env", name, out.typeIndex({std::move(params), {}})});
  };
  import("print_int", {ValueType::I64});
  import("print_float", {ValueType::F64});
  import("print_bool", {ValueType::I32});
  import("trap", {ValueType::I32, ValueType::I32, ValueType::I32});

  bool frames = std::any_of(m.functions.begin(), m.functions.end(),
                            [](const auto &f) { return !f->slots.empty(); });
  auto reserve = kImports + static_cast<std::uint32_t>(m.functions.size());

  for (const auto &f : m.functions) {
    Function code;
    code.name = f->name;
    FunctionType type = signature(*f);
    code.type = out.typeIndex(type);
    FunctionEmitter(m, source, *f, code, reserve).run(type);
    out.functions.push_back(std::move(code));
  }
  if (frames)
    out.functions.push_back(reserveFunction(
        out.typeIndex({{ValueType::I32}, {ValueType::I32}})));

  out.memoryMax = kMaxPages;
  // main is the first active call.
  out.globals = {
      {"sp", 0},
      {"depth", 1},
      {"words",
       static_cast<std::int32_t>(m.functions[m.main]->frameWords)}};
  out.exports = {
      {"main", kImports + static_cast<std::uint32_t>(m.main)}};
  return out;
}

} // namespace wc::wasm
