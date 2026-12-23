// The WebAssembly backend: our SSA IR to a module. It needs neither LLVM nor
// the operating system.
//
// The module imports env.print_int(i64), env.print_float(f64),
// env.print_bool(i32) and env.trap(kind, line, column), which must not return,
// and exports `main`. Each instance runs one program once.
#pragma once

#include "core/ir.h"
#include "core/source.h"
#include "wasm/module.h"

namespace wc::wasm {

// `source` supplies trap positions.
Module compile(const ir::Module &m, const SourceFile &source);

} // namespace wc::wasm
