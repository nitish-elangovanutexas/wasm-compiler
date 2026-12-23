// Behaviour that the interpreter and the native runtime must share byte for byte:
// limits, trap messages and number formatting. See SPEC.md sections 8 and 9.
// This header and shared.cpp have no dependency on LLVM or the operating system.
#pragma once

#include <cstddef>
#include <cstdint>

namespace wc {

inline constexpr std::uint32_t kMaxCallDepth = 5000;
inline constexpr std::uint64_t kMaxStackWords = std::uint64_t{1} << 22;
inline constexpr int kTrapExitCode = 101;

// The numeric values are part of the ABI between generated code and the runtime.
enum class TrapKind : std::int32_t {
  DivByZero = 0,
  IntOverflow = 1,
  OutOfBounds = 2,
  StackOverflow = 3,
};

inline constexpr std::size_t kFormatBufferSize = 96;

// Each writes at most kFormatBufferSize bytes and returns the number written.
// Nothing is NUL terminated and no newline is added, except by formatTrap,
// which produces the complete line.
std::size_t formatInt(std::int64_t value, char *out);
std::size_t formatFloat(double value, char *out);
std::size_t formatTrap(TrapKind kind, std::uint32_t line, std::uint32_t column,
                       char *out);

const char *trapName(TrapKind kind);

} // namespace wc
