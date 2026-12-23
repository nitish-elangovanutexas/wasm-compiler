// Tree-walking interpreter over the typed AST. It is the reference
// implementation of SPEC.md and the oracle for differential testing, so it is
// written to be obviously correct rather than fast.
#pragma once

#include <cstdint>
#include <functional>
#include <string_view>

#include "core/ast.h"
#include "runtime/shared.h"

namespace wc {

struct InterpOptions {
  // If non-zero, give up after this many statements and calls. Only for test
  // tools; it is not part of the language.
  std::uint64_t fuel = 0;
};

struct RunResult {
  enum class Status { Ok, Trapped, OutOfFuel };
  Status status = Status::Ok;
  TrapKind trap = TrapKind::DivByZero; // Trapped.
  std::uint32_t offset = 0;            // Trapped: source position.
};

// Receives everything the program prints.
using OutputSink = std::function<void(std::string_view)>;

// Runs main. `program` must have passed the checker.
//
// The interpreter recurses on the host stack: up to kMaxCallDepth program
// frames, each at most kMaxNesting syntax levels deep. The caller must provide
// a large stack (the command line tools reserve 2 GiB of address space).
RunResult interpret(const Program &program, const OutputSink &out,
                    const InterpOptions &options = {});

} // namespace wc
