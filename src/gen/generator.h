// Random programs for differential testing. Every program is type correct and
// terminates; some trap. The same seed gives the same text with any compiler.
#pragma once

#include <cstdint>
#include <string>

namespace wc {

std::string generateProgram(std::uint64_t seed);

} // namespace wc
