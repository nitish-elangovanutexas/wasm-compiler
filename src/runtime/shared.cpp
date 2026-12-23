#include "runtime/shared.h"

#include <charconv>
#include <cmath>
#include <cstring>

namespace wc {
namespace {

std::size_t copy(char *out, const char *text) {
  std::size_t n = std::strlen(text);
  std::memcpy(out, text, n);
  return n;
}

} // namespace

std::size_t formatInt(std::int64_t value, char *out) {
  auto result = std::to_chars(out, out + kFormatBufferSize, value);
  return static_cast<std::size_t>(result.ptr - out);
}

std::size_t formatFloat(double value, char *out) {
  if (std::isnan(value))
    return copy(out, "nan");
  if (std::isinf(value))
    return copy(out, value < 0 ? "-inf" : "inf");
  if (value == 0)
    return copy(out, std::signbit(value) ? "-0.0" : "0.0");

  // to_chars without a precision yields the shortest round-tripping digits as
  // "[-]d[.ddd]e(+|-)XX". We keep those digits and re-lay them out.
  char sci[48];
  auto result = std::to_chars(sci, sci + sizeof sci, value,
                              std::chars_format::scientific);
  const char *p = sci;
  char *o = out;
  if (*p == '-')
    *o++ = *p++;

  char digits[32];
  int count = 0;
  for (; *p != 'e'; ++p)
    if (*p != '.')
      digits[count++] = *p;
  ++p; // 'e'
  bool negativeExponent = *p == '-';
  ++p; // sign
  int exponent = 0;
  for (; p != result.ptr; ++p)
    exponent = exponent * 10 + (*p - '0');
  if (negativeExponent)
    exponent = -exponent;

  // value = 0.d1...dk * 10^n
  int n = exponent + 1;
  if (n > -6 && n <= 21) {
    if (n <= 0) {
      *o++ = '0';
      *o++ = '.';
      for (int i = n; i < 0; ++i)
        *o++ = '0';
      for (int i = 0; i < count; ++i)
        *o++ = digits[i];
    } else {
      for (int i = 0; i < n; ++i)
        *o++ = i < count ? digits[i] : '0';
      *o++ = '.';
      if (n >= count)
        *o++ = '0';
      for (int i = n; i < count; ++i)
        *o++ = digits[i];
    }
  } else {
    *o++ = digits[0];
    if (count > 1) {
      *o++ = '.';
      for (int i = 1; i < count; ++i)
        *o++ = digits[i];
    }
    *o++ = 'e';
    int scientific = n - 1;
    *o++ = scientific < 0 ? '-' : '+';
    o = std::to_chars(o, out + kFormatBufferSize,
                      scientific < 0 ? -scientific : scientific)
            .ptr;
  }
  return static_cast<std::size_t>(o - out);
}

const char *trapName(TrapKind kind) {
  switch (kind) {
  case TrapKind::DivByZero:
    return "integer division by zero";
  case TrapKind::IntOverflow:
    return "integer overflow";
  case TrapKind::OutOfBounds:
    return "array index out of bounds";
  case TrapKind::StackOverflow:
    return "stack overflow";
  }
  return "unknown trap";
}

std::size_t formatTrap(TrapKind kind, std::uint32_t line, std::uint32_t column,
                       char *out) {
  char *o = out;
  o += copy(o, "trap: ");
  o += copy(o, trapName(kind));
  o += copy(o, " at ");
  o = std::to_chars(o, out + kFormatBufferSize, line).ptr;
  *o++ = ':';
  o = std::to_chars(o, out + kFormatBufferSize, column).ptr;
  *o++ = '\n';
  return static_cast<std::size_t>(o - out);
}

} // namespace wc
