#pragma once

#include <string>
#include <vector>

#include "core/diagnostic.h"
#include "core/token.h"

namespace wc {

// Always returns a token list ending in Eof; bad input is reported and skipped.
std::vector<Token> lex(const SourceFile &source, Diagnostics &diags);

// One line per token: "line:column Name text".
std::string dumpTokens(const SourceFile &source,
                       const std::vector<Token> &tokens);

} // namespace wc
