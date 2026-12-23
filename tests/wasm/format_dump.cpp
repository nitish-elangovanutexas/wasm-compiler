// Prints doubles as bit patterns with the text the interpreter and native
// programs write for them, for format_check.mjs to compare with the JavaScript
// formatter Wasm programs use.
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>

#include "runtime/shared.h"

namespace {

void line(std::uint64_t bits) {
  char buf[wc::kFormatBufferSize + 1];
  buf[wc::formatFloat(std::bit_cast<double>(bits), buf)] = '\0';
  std::printf("%016llx %s\n", static_cast<unsigned long long>(bits), buf);
}

void near(double v) {
  auto bits = std::bit_cast<std::uint64_t>(v);
  for (std::uint64_t d = 0; d < 3; ++d) {
    line(bits + d);
    line(bits - d);
  }
}

} // namespace

int main(int argc, char **argv) {
  long count = argc > 1 ? std::atol(argv[1]) : 100000;
  // Where the form changes, and where shortest-digit algorithms disagree.
  for (int e = -325; e <= 309; ++e) {
    char text[16];
    std::snprintf(text, sizeof text, "1e%d", e);
    near(std::strtod(text, nullptr));
  }
  for (std::uint64_t exponent = 0; exponent < 2048; ++exponent) {
    near(std::bit_cast<double>(exponent << 52)); // Powers of two.
    line((exponent << 52) | 0xfffffffffffffULL);
  }
  std::mt19937_64 random(1);
  for (long i = 0; i < count; ++i) {
    std::uint64_t bits = random();
    line(bits);
    // Short decimals, which random bits almost never give.
    char text[32];
    std::snprintf(text, sizeof text, "%d.%de%d",
                  static_cast<int>(bits % 1000),
                  static_cast<int>((bits >> 10) % 100),
                  static_cast<int>((bits >> 20) % 50) - 25);
    line(std::bit_cast<std::uint64_t>(std::strtod(text, nullptr)));
  }
}
