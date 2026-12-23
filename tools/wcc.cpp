// The command line compiler and interpreter.
#include <cstdio>
#include <string>

#include "big_stack.h"
#include "core/frontend.h"
#include "core/interp.h"
#include "core/lexer.h"
#include "core/parser.h"
#include "core/checker.h"
#include "io.h"

using namespace wc;

namespace {

constexpr int kExitCompileError = 1;
constexpr int kExitUsage = 2;

const char *const kUsage =
    "usage: wcc MODE FILE\n"
    "  --dump-tokens  print the tokens\n"
    "  --dump-ast     print the syntax tree, with types if it checks\n"
    "  --check        report errors only\n"
    "  --run          run the program with the interpreter\n";

int report(const SourceFile &source, const Diagnostics &diags) {
  if (diags.empty())
    return 0;
  write(stderr, diags.render(source));
  return kExitCompileError;
}

int dumpTokensMode(const SourceFile &source) {
  Diagnostics diags;
  write(stdout, dumpTokens(source, lex(source, diags)));
  return report(source, diags);
}

int dumpAstMode(const SourceFile &source) {
  Diagnostics diags;
  std::vector<Token> tokens = lex(source, diags);
  Program program = parse(source, tokens, diags);
  if (diags.empty()) {
    check(program, diags);
    write(stdout, dumpAst(source, program));
  }
  return report(source, diags);
}

int runMode(const SourceFile &source) {
  Diagnostics diags;
  std::optional<Program> program = analyze(source, diags);
  if (!program)
    return report(source, diags);
  RunResult result = interpret(
      *program, [](std::string_view text) { write(stdout, text); });
  if (result.status != RunResult::Status::Trapped)
    return 0;
  LineColumn at = source.locate(result.offset);
  char message[kFormatBufferSize];
  std::size_t n = formatTrap(result.trap, at.line, at.column, message);
  std::fflush(stdout);
  write(stderr, std::string_view(message, n));
  return kTrapExitCode;
}

int run(int argc, char **argv) {
  if (argc != 3) {
    write(stderr, kUsage);
    return kExitUsage;
  }
  std::string mode = argv[1];
  std::string path = argv[2];
  std::optional<std::string> text = readFile(path);
  if (!text) {
    std::fprintf(stderr, "error: cannot read %s\n", path.c_str());
    return kExitUsage;
  }
  // Diagnostics name the file without its directories, so output does not
  // depend on where the compiler was run from.
  std::string name = path.substr(path.find_last_of('/') + 1);
  SourceFile source(name, std::move(*text));
  if (source.text().size() > kMaxSourceBytes) {
    std::fprintf(stderr, "error: %s is larger than 16 MiB\n", path.c_str());
    return kExitCompileError;
  }

  if (mode == "--dump-tokens")
    return dumpTokensMode(source);
  if (mode == "--dump-ast")
    return dumpAstMode(source);
  if (mode == "--check") {
    Diagnostics diags;
    analyze(source, diags);
    return report(source, diags);
  }
  if (mode == "--run")
    return runMode(source);
  write(stderr, kUsage);
  return kExitUsage;
}

} // namespace

int main(int argc, char **argv) {
  return runOnBigStack([&] { return run(argc, argv); });
}
