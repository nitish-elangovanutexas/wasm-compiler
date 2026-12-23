// libFuzzer target for the front end: any byte string must produce either
// diagnostics or a typed AST, with no crash, sanitizer report or hang.
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "core/frontend.h"
#include "core/lexer.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data,
                                      std::size_t size) {
  using namespace wc;
  SourceFile source("fuzz.wc",
                    std::string(reinterpret_cast<const char *>(data), size));

  Diagnostics lexErrors;
  dumpTokens(source, lex(source, lexErrors));

  Diagnostics diags;
  std::optional<Program> program = analyze(source, diags);
  // A program is returned exactly when there are no errors.
  if (program.has_value() != diags.empty())
    std::abort();
  if (program)
    dumpAst(source, *program);
  else
    diags.render(source);
  return 0;
}
