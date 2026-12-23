// The verifier must reject broken IR, or running it after every pass proves
// nothing. Each test damages a valid module in one way.
#include <algorithm>
#include <functional>
#include <string>

#include "check.h"
#include "core/frontend.h"
#include "core/lower.h"
#include "core/passes.h"
#include "core/verifier.h"

using namespace wc;
using ir::Instr;
using ir::Opcode;

namespace {

const char *const kProgram = R"(
struct P { a: [int; 2] }
fn f(n: int, p: P) -> int {
    var x = 0;
    while (x < n) {
        x = x + p.a[x];
    }
    return x;
}
fn main() {
    print(f(3, P { a: [1; 2] }));
}
)";

struct Lowered {
  Program program;
  ir::Module module;
};

Lowered lowered() {
  SourceFile source("t.wc", kProgram);
  Diagnostics diags;
  Lowered result{*analyze(source, diags), {}};
  result.module = lower(result.program);
  return result;
}

// The first instruction of `f` with this opcode.
Instr *find(ir::Function &f, Opcode op) {
  for (auto &b : f.blocks)
    for (auto &i : b->instrs)
      if (i->op == op)
        return i.get();
  return nullptr;
}

// Applies `damage` to function f and returns the verifier's complaint.
std::string complaint(const std::function<void(ir::Function &)> &damage) {
  Lowered l = lowered();
  damage(*l.module.functions[0]);
  return ir::verify(l.module);
}

bool mentions(const std::string &error, const std::string &text) {
  if (error.find(text) != std::string::npos)
    return true;
  std::fprintf(stderr, "verifier said: \"%s\"\n", error.c_str());
  return false;
}

} // namespace

TEST(loweringProducesValidIr) {
  Lowered l = lowered();
  CHECK_EQ(ir::verify(l.module), "");
  CHECK_EQ(optimize(l.module, allPasses()), "");
}

TEST(rejectsMissingTerminator) {
  CHECK(mentions(complaint([](ir::Function &f) {
                   f.blocks.back()->instrs.pop_back();
                 }),
                 "without a terminator"));
}

TEST(rejectsUseBeforeDefinition) {
  CHECK(mentions(complaint([](ir::Function &f) {
                   Instr *add = find(f, Opcode::Add);
                   auto &list = add->parent->instrs;
                   auto at = std::find_if(list.begin(), list.end(), [&](auto &i) {
                     return i.get() == add;
                   });
                   std::rotate(list.begin(), at, at + 1);
                 }),
                 "used before it is defined"));
}

TEST(rejectsDefinitionThatDoesNotDominate) {
  CHECK(mentions(complaint([](ir::Function &f) {
                   // The add is in the loop body; return it after the loop.
                   find(f, Opcode::Ret)->operands[0] = find(f, Opcode::Add);
                 }),
                 "does not dominate"));
}

TEST(rejectsWrongOperandType) {
  CHECK(mentions(complaint([](ir::Function &f) {
                   find(f, Opcode::Add)->operands[0] = find(f, Opcode::Lt);
                 }),
                 "ill-typed"));
}

TEST(rejectsPhiThatDisagreesWithPredecessors) {
  CHECK(mentions(complaint([](ir::Function &f) {
                   Instr *phi = find(f, Opcode::Phi);
                   phi->operands.pop_back();
                   phi->incoming.pop_back();
                 }),
                 "phi entries"));
}

TEST(rejectsStalePredecessorList) {
  CHECK(mentions(complaint([](ir::Function &f) {
                   f.blocks.back()->preds.clear();
                 }),
                 "stale predecessor"));
}

TEST(rejectsUnbalancedEnterLeave) {
  Lowered l = lowered();
  ir::Function &main = *l.module.functions[1];
  Instr *leave = find(main, Opcode::Leave);
  std::erase_if(leave->parent->instrs,
                [&](auto &i) { return i.get() == leave; });
  CHECK(mentions(ir::verify(l.module), "inside an enter"));
}

TEST(parsesPassLists) {
  CHECK(parsePasses("all")->size() == allPasses().size());
  CHECK(allPasses().size() == 8);
  CHECK(parsePasses("none")->empty());
  CHECK(parsePasses("dce,licm")->size() == 2);
  CHECK(!parsePasses("dce,unroll").has_value());
}
