// Everything the browser playground shows about one program, as JSON. It is
// plain C++ so that the unit tests can run it natively.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "core/passes.h"

namespace wc {

struct PlaygroundResult {
  // {"ok", "diagnostics": [{line, column, length, code, message}], "rendered",
  //  "tokens", "ast", "stages": [{name, instructions, ir}], "wat", "error"}
  std::string json;
  std::vector<std::uint8_t> module; // Empty unless "ok".
};

PlaygroundResult compileForPlayground(std::string_view text,
                                      const std::vector<Pass> &passes);

} // namespace wc
