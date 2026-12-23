#pragma once

#include "core/ast.h"
#include "core/ir.h"

namespace wc {

// Translates a checked program to SSA IR. The module borrows `program.types`.
//
// SSA form is built directly from the AST with the algorithm of Braun et al.,
// "Simple and Efficient Construction of Static Single Assignment Form" (2013).
ir::Module lower(const Program &program);

} // namespace wc
