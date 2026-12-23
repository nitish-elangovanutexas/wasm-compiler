// Who calls whom, for the passes that work across functions.
#pragma once

#include <cstddef>
#include <vector>

#include "core/ir.h"

namespace wc::ir {

// Functions that can reach themselves through calls.
std::vector<bool> recursiveFunctions(const Module &m);

// Callees before callers, except within a cycle.
std::vector<std::size_t> bottomUpOrder(const Module &m);

} // namespace wc::ir
