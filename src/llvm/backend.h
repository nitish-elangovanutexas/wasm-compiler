// The LLVM backend: our IR to LLVM IR, to an object file, to an executable.
#pragma once

#include <string>

#include "core/ir.h"
#include "core/source.h"

namespace wc {

struct BackendOptions {
  // Run LLVM's -O2 pipeline and optimising code generation. Off, LLVM runs no
  // IR passes and generates code at -O0, so only our passes optimise.
  bool llvmO2 = false;
};

// Both return false and set `error` only for internal or environment failures.
// `source` supplies trap positions.
bool emitLlvmIr(const ir::Module &m, const SourceFile &source,
                const BackendOptions &options, std::string &out,
                std::string &error);

bool buildExecutable(const ir::Module &m, const SourceFile &source,
                     const BackendOptions &options, const std::string &output,
                     std::string &error);

} // namespace wc
