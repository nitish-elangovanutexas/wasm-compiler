#pragma once

#include <vector>

#include "core/ast.h"
#include "core/diagnostic.h"
#include "core/token.h"

namespace wc {

// Always returns a tree; it is meaningful only if `diags` stayed empty.
Program parse(const SourceFile &source, const std::vector<Token> &tokens,
              Diagnostics &diags);

} // namespace wc
