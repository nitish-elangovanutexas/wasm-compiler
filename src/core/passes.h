// Optimization passes over the SSA IR. None of them may remove, duplicate or
// reorder anything that can trap or print.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/ir.h"

namespace wc {

enum class Pass { Inline, Promote, ConstFold, Cse, Licm, Bce, Frames, Dce };

const char *name(Pass pass);
std::vector<Pass> allPasses();
// Parses "all", "none" or a comma separated list of pass names.
std::optional<std::vector<Pass>> parsePasses(std::string_view list);

// Each returns whether it changed anything.
bool inlineCalls(ir::Module &m);
bool promoteSlots(const ir::Module &m, ir::Function &f);
bool foldConstants(ir::Function &f);
bool eliminateCommonSubexpressions(ir::Function &f);
bool hoistLoopInvariants(ir::Function &f);
bool eliminateBoundsChecks(ir::Function &f);
bool reduceFrameChecks(ir::Module &m);
bool eliminateDeadCode(ir::Function &f);

// Runs the enabled passes in the fixed pipeline order, verifying the module
// after each one. Returns an empty string, or a verifier error naming the pass,
// which is always a compiler bug. `after` is called for each pass that ran.
std::string optimize(ir::Module &m, const std::vector<Pass> &enabled,
                     const std::function<void(Pass)> &after = {});

} // namespace wc
