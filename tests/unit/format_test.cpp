#include <bit>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <random>
#include <string>

#include "check.h"
#include "runtime/shared.h"

using namespace wc;

namespace {

std::string f(double v) {
  char buf[kFormatBufferSize];
  return std::string(buf, formatFloat(v, buf));
}

std::string i(std::int64_t v) {
  char buf[kFormatBufferSize];
  return std::string(buf, formatInt(v, buf));
}

} // namespace

TEST(integers) {
  CHECK_EQ(i(0), "0");
  CHECK_EQ(i(-1), "-1");
  CHECK_EQ(i(std::numeric_limits<std::int64_t>::min()), "-9223372036854775808");
  CHECK_EQ(i(std::numeric_limits<std::int64_t>::max()), "9223372036854775807");
}

TEST(specialFloats) {
  double inf = std::numeric_limits<double>::infinity();
  double nan = std::numeric_limits<double>::quiet_NaN();
  CHECK_EQ(f(nan), "nan");
  CHECK_EQ(f(-nan), "nan");
  CHECK_EQ(f(std::bit_cast<double>(std::uint64_t{0x7ff0000000000001})), "nan");
  CHECK_EQ(f(inf), "inf");
  CHECK_EQ(f(-inf), "-inf");
  CHECK_EQ(f(0.0), "0.0");
  CHECK_EQ(f(-0.0), "-0.0");
}

TEST(positionalFloats) {
  CHECK_EQ(f(1.0), "1.0");
  CHECK_EQ(f(-1.5), "-1.5");
  CHECK_EQ(f(100.0), "100.0");
  CHECK_EQ(f(3.25), "3.25");
  CHECK_EQ(f(0.1), "0.1");
  CHECK_EQ(f(0.1 + 0.2), "0.30000000000000004");
  CHECK_EQ(f(1.0 / 3.0), "0.3333333333333333");
  CHECK_EQ(f(0.000001), "0.000001");
  CHECK_EQ(f(1e20), "100000000000000000000.0");
  CHECK_EQ(f(123456789012345678.0), "123456789012345680.0");
}

TEST(exponentialFloats) {
  CHECK_EQ(f(1e21), "1e+21");
  CHECK_EQ(f(-1.5e22), "-1.5e+22");
  CHECK_EQ(f(0.0000001), "1e-7");
  CHECK_EQ(f(1.5e-7), "1.5e-7");
  CHECK_EQ(f(5e-324), "5e-324");
  CHECK_EQ(f(1.7976931348623157e308), "1.7976931348623157e+308");
  CHECK_EQ(f(-2.2250738585072014e-308), "-2.2250738585072014e-308");
}

TEST(randomBitPatternsRoundTrip) {
  std::mt19937_64 rng(1);
  for (int n = 0; n < 200000; ++n) {
    double v = std::bit_cast<double>(rng());
    if (v != v)
      continue;
    std::string text = f(v);
    double back = std::strtod(text.c_str(), nullptr);
    if (std::bit_cast<std::uint64_t>(back) !=
        std::bit_cast<std::uint64_t>(v)) {
      CHECK_EQ(f(back), text);
      return;
    }
  }
}

TEST(trapLines) {
  char buf[kFormatBufferSize];
  std::string line(buf, formatTrap(TrapKind::OutOfBounds, 12, 7, buf));
  CHECK_EQ(line, "trap: array index out of bounds at 12:7\n");
}
