#pragma once

#include <cstdint>

#include "core/source.h"

namespace wc {

// kind, name used in token dumps, spelling used in error messages
#define WC_TOKENS(X)                                                           \
  X(Eof, "end of file")                                                        \
  X(Identifier, "identifier")                                                  \
  X(IntLiteral, "integer literal")                                             \
  X(FloatLiteral, "float literal")                                             \
  X(KwFn, "'fn'")                                                              \
  X(KwStruct, "'struct'")                                                      \
  X(KwVar, "'var'")                                                            \
  X(KwIf, "'if'")                                                              \
  X(KwElse, "'else'")                                                          \
  X(KwWhile, "'while'")                                                        \
  X(KwReturn, "'return'")                                                      \
  X(KwTrue, "'true'")                                                          \
  X(KwFalse, "'false'")                                                        \
  X(KwInt, "'int'")                                                            \
  X(KwFloat, "'float'")                                                        \
  X(KwBool, "'bool'")                                                          \
  X(LParen, "'('")                                                             \
  X(RParen, "')'")                                                             \
  X(LBrace, "'{'")                                                             \
  X(RBrace, "'}'")                                                             \
  X(LBracket, "'['")                                                           \
  X(RBracket, "']'")                                                           \
  X(Comma, "','")                                                              \
  X(Semicolon, "';'")                                                          \
  X(Colon, "':'")                                                              \
  X(Dot, "'.'")                                                                \
  X(Arrow, "'->'")                                                             \
  X(Assign, "'='")                                                             \
  X(EqualEqual, "'=='")                                                        \
  X(BangEqual, "'!='")                                                         \
  X(Less, "'<'")                                                               \
  X(LessEqual, "'<='")                                                         \
  X(Greater, "'>'")                                                            \
  X(GreaterEqual, "'>='")                                                      \
  X(Plus, "'+'")                                                               \
  X(Minus, "'-'")                                                              \
  X(Star, "'*'")                                                               \
  X(Slash, "'/'")                                                              \
  X(Percent, "'%'")                                                            \
  X(Bang, "'!'")                                                               \
  X(AmpAmp, "'&&'")                                                            \
  X(PipePipe, "'||'")

enum class Tok : std::uint8_t {
#define WC_ENUM(name, text) name,
  WC_TOKENS(WC_ENUM)
#undef WC_ENUM
};

const char *tokenName(Tok kind);     // "LParen"
const char *tokenSpelling(Tok kind); // "'('"

struct Token {
  Tok kind = Tok::Eof;
  Span span;
  std::uint64_t intValue = 0; // IntLiteral: at most 2^63.
  double floatValue = 0;      // FloatLiteral.
};

} // namespace wc
