// The command line compiler and interpreter.
#include <cstdio>
#include <string>

#include "core/checker.h"
#include "core/frontend.h"
#include "core/interp.h"
#include "core/lexer.h"
#include "core/lower.h"
#include "core/parser.h"
#include "core/passes.h"
#include "core/verifier.h"
#include "io.h"
#include "wasm/emit.h"
#ifdef WC_HAVE_LLVM
#include "llvm/backend.h"
#endif

using namespace wc;

namespace {

constexpr int kExitCompileError = 1;
constexpr int kExitUsage = 2;
constexpr int kExitInternal = 3;

const char *const kUsage =
    "usage: wcc MODE [OPTIONS] FILE\n"
    "modes:\n"
    "  --dump-tokens  print the tokens\n"
    "  --dump-ast     print the syntax tree, with types if it checks\n"
    "  --check        report errors only\n"
    "  --run          run the program with the interpreter\n"
    "  --emit-ir      print the SSA IR after the passes\n"
    "  --emit-llvm    print the LLVM IR\n"
    "  --emit-wat     print the WebAssembly module as text\n"
    "  --emit-wasm -o OUT  write the WebAssembly module\n"
    "  --build -o OUT compile a native executable\n"
    "options for the modes that compile:\n"
    "  --passes=LIST  all (default), none, or some of\n"
    "                 inline,promote,constfold,cse,licm,bce,frames,dce\n"
    "  --llvm-O2      also run LLVM's -O2 pipeline (off by default)\n";

struct Options {
  std::string mode;
  std::string input;
  std::string output;
  std::vector<Pass> passes = allPasses();
  bool llvmO2 = false;
};

std::optional<Options> parseOptions(int argc, char **argv) {
  static const char *const modes[] = {"--dump-tokens", "--dump-ast", "--check",
                                      "--run",         "--emit-ir",  "--emit-llvm",
                                      "--build",       "--emit-wat",
                                      "--emit-wasm"};
  Options options;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    bool isMode = false;
    for (const char *mode : modes)
      isMode = isMode || arg == mode;
    if (isMode) {
      if (!options.mode.empty())
        return std::nullopt;
      options.mode = arg;
    } else if (arg == "-o" && i + 1 < argc) {
      options.output = argv[++i];
    } else if (arg.rfind("--passes=", 0) == 0) {
      auto passes = parsePasses(std::string_view(arg).substr(9));
      if (!passes)
        return std::nullopt;
      options.passes = *passes;
    } else if (arg == "--llvm-O2") {
      options.llvmO2 = true;
    } else if (arg.rfind("-", 0) != 0 && options.input.empty()) {
      options.input = arg;
    } else {
      return std::nullopt;
    }
  }
  if (options.mode.empty() || options.input.empty() ||
      (options.mode == "--build" || options.mode == "--emit-wasm") ==
          options.output.empty())
    return std::nullopt;
  return options;
}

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

// Front end, lowering and passes; then print the IR or hand it to a backend.
int compileMode(const SourceFile &source, const Options &options) {
  Diagnostics diags;
  std::optional<Program> program = analyze(source, diags);
  if (!program)
    return report(source, diags);
  ir::Module module = lower(*program);
  std::string error = ir::verify(module);
  if (error.empty())
    error = optimize(module, options.passes);
  if (!error.empty()) {
    std::fprintf(stderr, "internal compiler error: %s\n", error.c_str());
    return kExitInternal;
  }
  if (options.mode == "--emit-ir") {
    write(stdout, ir::print(module, &source));
    return 0;
  }
  if (options.mode == "--emit-wat") {
    write(stdout, wasm::toText(wasm::compile(module, source)));
    return 0;
  }
  if (options.mode == "--emit-wasm") {
    std::vector<std::uint8_t> bytes =
        wasm::encode(wasm::compile(module, source));
    std::FILE *out = std::fopen(options.output.c_str(), "wb");
    bool ok = out && std::fwrite(bytes.data(), 1, bytes.size(), out) ==
                         bytes.size();
    ok = (!out || std::fclose(out) == 0) && ok;
    if (!ok) {
      std::fprintf(stderr, "error: cannot write %s\n", options.output.c_str());
      return kExitUsage;
    }
    return 0;
  }
#ifdef WC_HAVE_LLVM
  BackendOptions backend;
  backend.llvmO2 = options.llvmO2;
  bool ok;
  if (options.mode == "--emit-llvm") {
    std::string text;
    ok = emitLlvmIr(module, source, backend, text, error);
    write(stdout, text);
  } else {
    ok = buildExecutable(module, source, backend, options.output, error);
  }
  if (!ok) {
    std::fprintf(stderr, "error: %s\n", error.c_str());
    return kExitInternal;
  }
  return 0;
#else
  std::fprintf(stderr, "error: this wcc was built without LLVM\n");
  return kExitUsage;
#endif
}

int run(int argc, char **argv) {
  std::optional<Options> options = parseOptions(argc, argv);
  if (!options) {
    write(stderr, kUsage);
    return kExitUsage;
  }
  const std::string &path = options->input;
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

  const std::string &mode = options->mode;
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
  return compileMode(source, *options);
}

} // namespace

int main(int argc, char **argv) { return run(argc, argv); }
