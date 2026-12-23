// Compile-time implementation limits (SPEC.md section 10). Every recursive walk
// over syntax or types is bounded by these, so hostile input cannot overflow the
// C++ stack.
#pragma once

#include <cstdint>

namespace wc {

inline constexpr std::uint32_t kMaxNesting = 200;
inline constexpr std::uint32_t kMaxFunctionNodes = 10000;
inline constexpr std::uint64_t kMaxArrayLength = 65536;
inline constexpr std::uint64_t kMaxTypeWords = 65536;
inline constexpr std::uint64_t kMaxFrameWords = 65536;

} // namespace wc
