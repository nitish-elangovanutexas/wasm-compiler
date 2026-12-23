#include "core/lexer.h"

#include <cmath>
#include <cstdlib>

namespace wc {

const char *tokenName(Tok kind) {
  switch (kind) {
#define WC_NAME(name, text)                                                    \
  case Tok::name:                                                              \
    return #name;
    WC_TOKENS(WC_NAME)
#undef WC_NAME
  }
  return "?";
}

const char *tokenSpelling(Tok kind) {
  switch (kind) {
#define WC_SPELLING(name, text)                                                \
  case Tok::name:                                                              \
    return text;
    WC_TOKENS(WC_SPELLING)
#undef WC_SPELLING
  }
  return "?";
}

namespace {

// Locale independent on purpose.
bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isIdentStart(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
bool isIdentChar(char c) { return isIdentStart(c) || isDigit(c); }

Tok keywordOrIdentifier(std::string_view word) {
  struct Keyword {
    std::string_view text;
    Tok kind;
  };
  static constexpr Keyword keywords[] = {
      {"fn", Tok::KwFn},       {"struct", Tok::KwStruct},
      {"var", Tok::KwVar},     {"if", Tok::KwIf},
      {"else", Tok::KwElse},   {"while", Tok::KwWhile},
      {"return", Tok::KwReturn}, {"true", Tok::KwTrue},
      {"false", Tok::KwFalse}, {"int", Tok::KwInt},
      {"float", Tok::KwFloat}, {"bool", Tok::KwBool},
  };
  for (const Keyword &k : keywords)
    if (k.text == word)
      return k.kind;
  return Tok::Identifier;
}

class Lexer {
public:
  Lexer(const SourceFile &source, Diagnostics &diags)
      : text_(source.text()), diags_(diags) {}

  std::vector<Token> run() {
    while (pos_ < text_.size())
      step();
    tokens_.push_back({Tok::Eof, {end(), end()}, 0, 0});
    return std::move(tokens_);
  }

private:
  std::uint32_t end() const { return static_cast<std::uint32_t>(text_.size()); }
  char at(std::size_t i) const { return i < text_.size() ? text_[i] : '\0'; }
  Span spanFrom(std::size_t begin) const {
    return {static_cast<std::uint32_t>(begin),
            static_cast<std::uint32_t>(pos_)};
  }
  void push(Tok kind, std::size_t begin) {
    tokens_.push_back({kind, spanFrom(begin), 0, 0});
  }

  void step() {
    std::size_t begin = pos_;
    char c = text_[pos_];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      ++pos_;
    } else if (c == '/' && at(pos_ + 1) == '/') {
      while (pos_ < text_.size() && text_[pos_] != '\n')
        ++pos_;
    } else if (isIdentStart(c)) {
      while (isIdentChar(at(pos_)))
        ++pos_;
      push(keywordOrIdentifier(text_.substr(begin, pos_ - begin)), begin);
    } else if (isDigit(c)) {
      number();
    } else {
      punctuation();
    }
  }

  void digits() {
    while (isDigit(at(pos_)))
      ++pos_;
  }

  void number() {
    std::size_t begin = pos_;
    bool isFloat = false;
    bool malformed = false;
    digits();
    if (at(pos_) == '.') {
      ++pos_;
      isFloat = true;
      if (!isDigit(at(pos_)))
        malformed = true;
      digits();
    }
    if (!malformed && (at(pos_) == 'e' || at(pos_) == 'E')) {
      ++pos_;
      isFloat = true;
      if (at(pos_) == '+' || at(pos_) == '-')
        ++pos_;
      if (!isDigit(at(pos_)))
        malformed = true;
      digits();
    }
    if (isIdentChar(at(pos_))) {
      malformed = true;
      while (isIdentChar(at(pos_)))
        ++pos_;
    }

    // Bad literals still produce a token, so the parser does not cascade.
    Token token{isFloat ? Tok::FloatLiteral : Tok::IntLiteral, spanFrom(begin),
                0, 0};
    std::string_view word = text_.substr(begin, pos_ - begin);
    if (malformed) {
      diags_.error(token.span, "E0102", "malformed number literal");
    } else if (isFloat) {
      // strtod rounds correctly and the default "C" locale is never changed.
      // (std::from_chars for double is missing from some Emscripten libc++.)
      token.floatValue = std::strtod(std::string(word).c_str(), nullptr);
      if (std::isinf(token.floatValue))
        diags_.error(token.span, "E0104", "float literal is out of range");
    } else {
      constexpr std::uint64_t limit = std::uint64_t{1} << 63;
      std::uint64_t value = 0;
      for (char d : word) {
        std::uint64_t digit = static_cast<std::uint64_t>(d - '0');
        if (value > (limit - digit) / 10) {
          diags_.error(token.span, "E0103", "integer literal is out of range");
          value = 0;
          break;
        }
        value = value * 10 + digit;
      }
      token.intValue = value;
    }
    tokens_.push_back(token);
  }

  void punctuation() {
    std::size_t begin = pos_;
    char c = text_[pos_++];
    char next = at(pos_);
    auto two = [&](char second, Tok both, Tok one) {
      if (next == second) {
        ++pos_;
        push(both, begin);
      } else {
        push(one, begin);
      }
    };
    switch (c) {
    case '(': return push(Tok::LParen, begin);
    case ')': return push(Tok::RParen, begin);
    case '{': return push(Tok::LBrace, begin);
    case '}': return push(Tok::RBrace, begin);
    case '[': return push(Tok::LBracket, begin);
    case ']': return push(Tok::RBracket, begin);
    case ',': return push(Tok::Comma, begin);
    case ';': return push(Tok::Semicolon, begin);
    case ':': return push(Tok::Colon, begin);
    case '.': return push(Tok::Dot, begin);
    case '+': return push(Tok::Plus, begin);
    case '*': return push(Tok::Star, begin);
    case '/': return push(Tok::Slash, begin);
    case '%': return push(Tok::Percent, begin);
    case '-': return two('>', Tok::Arrow, Tok::Minus);
    case '=': return two('=', Tok::EqualEqual, Tok::Assign);
    case '!': return two('=', Tok::BangEqual, Tok::Bang);
    case '<': return two('=', Tok::LessEqual, Tok::Less);
    case '>': return two('=', Tok::GreaterEqual, Tok::Greater);
    case '&':
      if (next == '&') {
        ++pos_;
        return push(Tok::AmpAmp, begin);
      }
      return diags_.error(spanFrom(begin), "E0101",
                          "invalid character '&' (did you mean '&&'?)");
    case '|':
      if (next == '|') {
        ++pos_;
        return push(Tok::PipePipe, begin);
      }
      return diags_.error(spanFrom(begin), "E0101",
                          "invalid character '|' (did you mean '||'?)");
    default:
      break;
    }
    auto byte = static_cast<unsigned char>(c);
    // Report a whole UTF-8 sequence once.
    if (byte >= 0x80)
      while ((static_cast<unsigned char>(at(pos_)) & 0xc0) == 0x80)
        ++pos_;
    std::string what = "invalid character";
    if (byte >= 0x20 && byte < 0x7f)
      what += std::string(" '") + c + "'";
    diags_.error(spanFrom(begin), "E0101", what);
  }

  std::string_view text_;
  Diagnostics &diags_;
  std::size_t pos_ = 0;
  std::vector<Token> tokens_;
};

} // namespace

std::vector<Token> lex(const SourceFile &source, Diagnostics &diags) {
  return Lexer(source, diags).run();
}

std::string dumpTokens(const SourceFile &source,
                       const std::vector<Token> &tokens) {
  std::string out;
  for (const Token &t : tokens) {
    LineColumn at = source.locate(t.span.begin);
    out += std::to_string(at.line) + ":" + std::to_string(at.column) + " " +
           tokenName(t.kind);
    if (t.kind != Tok::Eof) {
      out += ' ';
      out += source.slice(t.span);
    }
    out += '\n';
  }
  return out;
}

} // namespace wc
