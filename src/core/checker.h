#pragma once

#include "core/ast.h"
#include "core/diagnostic.h"

namespace wc {

// Name resolution, type checking and the flow rules of SPEC.md section 5.
// Fills in the "set by checker" fields. `program` must come from an error-free
// parse.
void check(Program &program, Diagnostics &diags);

} // namespace wc
