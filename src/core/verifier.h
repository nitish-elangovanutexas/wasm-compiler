#pragma once

#include <string>

#include "core/ir.h"

namespace wc::ir {

// Checks the structural, type, dominance and enter/leave invariants of the IR.
// Returns an empty string if they all hold, else a description of the first
// violation. It runs after lowering and after every pass.
std::string verify(const Module &m);

} // namespace wc::ir
