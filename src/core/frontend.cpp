#include "core/frontend.h"

#include "core/checker.h"
#include "core/lexer.h"
#include "core/parser.h"

namespace wc {

std::optional<Program> analyze(const SourceFile &source, Diagnostics &diags) {
  if (source.text().size() > kMaxSourceBytes) {
    diags.error({0, 0}, "E0410", "source file is larger than 16 MiB");
    return std::nullopt;
  }
  std::vector<Token> tokens = lex(source, diags);
  Program program = parse(source, tokens, diags);
  if (!diags.empty())
    return std::nullopt;
  check(program, diags);
  if (!diags.empty())
    return std::nullopt;
  return program;
}

} // namespace wc
