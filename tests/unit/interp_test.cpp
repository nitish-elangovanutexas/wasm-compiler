#include <string>

#include "check.h"
#include "core/frontend.h"
#include "core/interp.h"

using namespace wc;

namespace {

struct Outcome {
  std::string output;
  RunResult result;
};

Outcome run(const std::string &text, std::uint64_t fuel = 0) {
  SourceFile source("t.wc", text);
  Diagnostics diags;
  std::optional<Program> program = analyze(source, diags);
  Outcome outcome;
  if (!program) {
    outcome.output = diags.render(source);
    return outcome;
  }
  InterpOptions options;
  options.fuel = fuel;
  outcome.result = interpret(
      *program, [&](std::string_view s) { outcome.output += s; }, options);
  return outcome;
}

} // namespace

TEST(fuelStopsAnEndlessLoop) {
  Outcome o = run("fn main() { print(1); while (true) {} }", 1000);
  CHECK(o.result.status == RunResult::Status::OutOfFuel);
  CHECK_EQ(o.output, "1\n");
}

TEST(trapCarriesKindAndPosition) {
  Outcome o = run("fn main() { var z = 0; print(1 / z); }");
  CHECK(o.result.status == RunResult::Status::Trapped);
  CHECK(o.result.trap == TrapKind::DivByZero);
  CHECK_EQ(std::to_string(o.result.offset), "31"); // The '/'.
}
