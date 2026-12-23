#pragma once

#include <optional>

#include "core/ast.h"
#include "core/diagnostic.h"

namespace wc {

// Lexes, parses and checks. Returns the typed AST, or nothing if `diags` has
// errors. Type checking runs only when parsing succeeded, to avoid cascades.
std::optional<Program> analyze(const SourceFile &source, Diagnostics &diags);

} // namespace wc
