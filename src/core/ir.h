// The SSA intermediate representation. Every value is an instruction.
//
// Scalars (int, float, bool) are SSA values. Arrays and structs live in stack
// slots and are handled by address: an instruction of kind Address points to
// storage of `type`.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/source.h"
#include "core/types.h"

namespace wc::ir {

enum class Opcode : std::uint8_t {
  Const, // Int, float or bool constant.
  Param, // Parameter number `index`; an address if it is an aggregate.
  ResultAddr, // Where an aggregate-returning function writes its result.
  Phi,
  Add, Sub, Mul, Neg,  // int, wrapping
  SDiv, SRem,          // int; trap on a bad divisor
  FAdd, FSub, FMul, FDiv, FNeg,
  Eq, Ne, Lt, Le, Gt, Ge, // operands int, float or (Eq/Ne) bool
  Not,
  IntToFloat,
  FloatToInt, // saturating
  SlotAddr,  // address of stack slot `index`
  FieldAddr, // (struct address) -> address of field `index`
  ElemAddr,  // (array address, int) -> element address; traps out of bounds
  Load,      // (address) -> scalar
  Store,     // (address, scalar)
  Copy,      // (destination address, source address) of one aggregate
  Splat,     // (array address, scalar or element address): fill every element
  Enter,     // recursion-limit check for a call with `words` of frame; may trap
  Check,     // the test alone, for `index` calls of `words` in all; may trap
  Leave,     // undoes the matching Enter
  Call,      // function `index`; operands are [result address,] arguments
  Print,     // (scalar)
  Br,
  CondBr,
  Ret,
};

const char *name(Opcode op);

enum class ResultKind : std::uint8_t { None, Value, Address };

struct BasicBlock;

struct Instr {
  Opcode op;
  ResultKind kind = ResultKind::None;
  const Type *type = nullptr; // Of the value, or of what the address points to.
  std::vector<Instr *> operands;

  std::int64_t intValue = 0;  // Const int or bool.
  double floatValue = 0;      // Const float.
  std::uint32_t index = 0;    // Param, SlotAddr, FieldAddr, Call.
  std::uint64_t words = 0;    // Enter, Leave.
  std::uint32_t offset = 0;   // Source position of a possible trap.
  bool proven = false; // ElemAddr: the index is known to be in range here.
  std::vector<BasicBlock *> targets;  // Br, CondBr.
  std::vector<BasicBlock *> incoming; // Phi, parallel to operands.
  BasicBlock *parent = nullptr;

  bool isTerminator() const {
    return op == Opcode::Br || op == Opcode::CondBr || op == Opcode::Ret;
  }
};

struct BasicBlock {
  std::uint32_t id = 0;
  std::vector<std::unique_ptr<Instr>> instrs;
  std::vector<BasicBlock *> preds; // Maintained by computePreds.

  Instr *terminator() const {
    return !instrs.empty() && instrs.back()->isTerminator()
               ? instrs.back().get()
               : nullptr;
  }
  std::vector<BasicBlock *> successors() const {
    Instr *t = terminator();
    return t ? t->targets : std::vector<BasicBlock *>{};
  }
};

struct Function {
  std::string name;
  std::vector<const Type *> params;
  const Type *result = nullptr;
  std::vector<const Type *> slots;
  std::uint64_t frameWords = 0; // SPEC.md section 8.
  std::vector<std::unique_ptr<BasicBlock>> blocks; // blocks[0] is the entry.
  std::uint32_t nextBlockId = 0;

  BasicBlock *entry() const { return blocks.front().get(); }
  BasicBlock *addBlock() {
    blocks.push_back(std::make_unique<BasicBlock>());
    blocks.back()->id = nextBlockId++;
    return blocks.back().get();
  }
  std::size_t instructionCount() const;
};

struct Module {
  const TypeContext *types = nullptr; // Owned by the Program.
  std::vector<std::unique_ptr<Function>> functions;
  std::size_t main = 0;
};

// ---- Utilities shared by lowering, the passes and the code generator ----

void computePreds(Function &f);

// Blocks reachable from the entry, each before its successors except along
// back edges.
std::vector<BasicBlock *> reversePostorder(const Function &f);

// Deletes blocks the entry cannot reach, and their phi entries. Recomputes
// predecessors. Returns whether anything was removed.
bool removeUnreachableBlocks(Function &f);

using Replacements = std::unordered_map<Instr *, Instr *>;
// The final value `i` stands for, following chains of replacements.
Instr *resolve(const Replacements &map, Instr *i);
void replaceAllUses(Function &f, const Replacements &map);

// Replaces every phi that has only one distinct operand besides itself.
bool removeTrivialPhis(Function &f);

// Whether executing `i` can stop the program. Passes must neither delete nor
// move such an instruction.
bool mayTrap(const Instr &i);
// Whether `i` writes memory, prints, changes control or the recursion counters.
bool hasSideEffects(const Instr &i);

// Text form, with values and blocks numbered in layout order. `source` is used
// for trap positions and may be null.
std::string print(const Module &m, const SourceFile *source);
std::string print(const Module &m, const Function &f, const SourceFile *source);

} // namespace wc::ir
