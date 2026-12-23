// The functions the page calls in the Emscripten build of the compiler.
#include <emscripten.h>

#include <cstdint>
#include <string>

#include "core/frontend.h"
#include "core/interp.h"
#include "web/playground.h"

namespace {

wc::PlaygroundResult compiled;
std::string trap;

// clang-format off
EM_JS_DEPS(wc_host, "$UTF8ToString");
EM_JS(void, hostWrite, (const char *text, int length), {
  Module['onOutput'](UTF8ToString(text, length));
});
// clang-format on

} // namespace

extern "C" {

// `passes` is as for wcc --passes. The result is valid until the next call.
EMSCRIPTEN_KEEPALIVE const char *wc_compile(const char *source,
                                            const char *passes) {
  compiled = wc::compileForPlayground(
      source, wc::parsePasses(passes).value_or(wc::allPasses()));
  return compiled.json.c_str();
}

EMSCRIPTEN_KEEPALIVE const std::uint8_t *wc_module() {
  return compiled.module.data();
}

EMSCRIPTEN_KEEPALIVE int wc_module_size() {
  return static_cast<int>(compiled.module.size());
}

// Runs the program in the interpreter, which does not use the engine's call
// stack for the program's recursion. Returns the trap line, or "".
EMSCRIPTEN_KEEPALIVE const char *wc_interpret(const char *text) {
  trap.clear();
  wc::SourceFile source("program.wc", text);
  wc::Diagnostics diags;
  std::optional<wc::Program> program = wc::analyze(source, diags);
  if (!program)
    return "the program does not compile\n";
  wc::RunResult result = wc::interpret(*program, [](std::string_view s) {
    hostWrite(s.data(), static_cast<int>(s.size()));
  });
  if (result.status == wc::RunResult::Status::Trapped) {
    wc::LineColumn at = source.locate(result.offset);
    char line[wc::kFormatBufferSize];
    trap.assign(line, wc::formatTrap(result.trap, at.line, at.column, line));
  }
  return trap.c_str();
}

} // extern "C"
