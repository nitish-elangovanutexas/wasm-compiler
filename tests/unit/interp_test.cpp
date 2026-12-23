#include <pthread.h>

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

namespace {

// Runs `body` on a thread with a stack of `bytes`.
void onSmallStack(std::size_t bytes, void (*body)(void *), void *context) {
  struct Call {
    void (*body)(void *);
    void *context;
  } call{body, context};
  pthread_attr_t attributes;
  pthread_attr_init(&attributes);
  pthread_attr_setstacksize(&attributes, bytes);
  pthread_t thread;
  int failed = pthread_create(
      &thread, &attributes,
      [](void *raw) -> void * {
        auto *c = static_cast<Call *>(raw);
        c->body(c->context);
        return nullptr;
      },
      &call);
  pthread_attr_destroy(&attributes);
  CHECK(failed == 0);
  if (!failed)
    pthread_join(thread, nullptr);
}

struct Deep {
  std::optional<Program> program;
  std::string output;
  RunResult result;
};

} // namespace

// 4999 active calls, each in the middle of a deeply nested expression, would
// need hundreds of megabytes of stack if the interpreter recursed on the host.
TEST(recursionDoesNotUseTheHostStack) {
  std::string expression = "down(n - 1)";
  for (int i = 0; i < 180; ++i)
    expression = "(1 + " + expression + ")";
  std::string text = "fn down(n: int) -> int { if (n == 0) { return 0; } return " +
                     expression + "; } fn main() { print(down(4998)); }";
  SourceFile source("t.wc", text);
  Diagnostics diags;
  Deep deep;
  deep.program = analyze(source, diags);
  CHECK(deep.program.has_value());
  if (!deep.program)
    return;
  onSmallStack(
      256 * 1024,
      [](void *raw) {
        auto *d = static_cast<Deep *>(raw);
        d->result = interpret(*d->program, [d](std::string_view s) {
          d->output += s;
        });
      },
      &deep);
  CHECK(deep.result.status == RunResult::Status::Ok);
  CHECK_EQ(deep.output, "899640\n");
}
