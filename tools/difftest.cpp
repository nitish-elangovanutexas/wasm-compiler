// Differential testing: for each seed, the interpreter and every compiled build,
// native and WebAssembly, must agree on standard output, standard error and exit
// status. Every module is also checked with an independent validator.
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/frontend.h"
#include "core/interp.h"
#include "core/lower.h"
#include "core/passes.h"
#include "core/verifier.h"
#include "gen/generator.h"
#include "io.h"
#include "process.h"
#include "wasm/emit.h"
#ifdef WC_HAVE_LLVM
#include "llvm/backend.h"
#endif

using namespace wc;
namespace fs = std::filesystem;

namespace {

constexpr std::uint64_t kFuel = 5'000'000;
constexpr unsigned kTimeoutSeconds = 60;

enum class Target { Native, Wasm };

struct Variant {
  std::string name;
  Target target;
  std::vector<Pass> passes;
  bool llvmO2 = false;
};

struct Tools {
  std::string node = "node";
  std::string validate = "wasm-validate"; // Empty: skip validation.
  std::string host = WC_WASM_HOST;
};

struct Behaviour {
  std::string out;
  std::string err;
  int status = 0;
  bool operator==(const Behaviour &) const = default;
};

struct Totals {
  std::mutex mutex;
  std::map<std::string, int> traps;
  int ran = 0;
  int skipped = 0;
  int failed = 0;
  std::atomic<std::uint64_t> validated{0};
};

Behaviour interpretBehaviour(const Program &program, const SourceFile &source,
                             bool &outOfFuel, std::string &trapKind) {
  Behaviour b;
  InterpOptions options;
  options.fuel = kFuel;
  RunResult result = interpret(
      program, [&](std::string_view s) { b.out += s; }, options);
  outOfFuel = result.status == RunResult::Status::OutOfFuel;
  if (result.status == RunResult::Status::Trapped) {
    LineColumn at = source.locate(result.offset);
    char message[kFormatBufferSize];
    b.err.assign(message,
                 formatTrap(result.trap, at.line, at.column, message));
    b.status = kTrapExitCode;
    trapKind = trapName(result.trap);
  }
  return b;
}

// One thread's scratch directory and Node process.
struct Worker {
  Worker(fs::path directory, const Tools &t)
      : work(std::move(directory)), tools(t),
        host({t.node, t.host, "--serve"}) {}

  fs::path work;
  const Tools &tools;
  Helper host;
};

std::string read(const std::string &path) {
  return readFile(path).value_or("<unreadable>");
}

// Builds and runs one native variant. Returns a problem, or nothing.
std::string runNative(const ir::Module &module, const SourceFile &source,
                      const Variant &v, Worker &w, Behaviour &actual) {
#ifdef WC_HAVE_LLVM
  BackendOptions options;
  options.llvmO2 = v.llvmO2;
  std::string binary = w.work / "program", error;
  if (!buildExecutable(module, source, options, binary, error))
    return "build failed: " + error;
  std::string out = w.work / "stdout", err = w.work / "stderr";
  actual.status = runProcess({binary}, out, err, kTimeoutSeconds);
  actual.out = read(out);
  actual.err = read(err);
  return {};
#else
  (void)module, (void)source, (void)v, (void)w, (void)actual;
  return "built without LLVM";
#endif
}

std::string runWasm(const ir::Module &module, const SourceFile &source,
                    Worker &w, Totals &totals, Behaviour &actual) {
  std::vector<std::uint8_t> bytes =
      wasm::encode(wasm::compile(module, source));
  std::string path = w.work / "program.wasm";
  std::FILE *file = std::fopen(path.c_str(), "wb");
  if (!file)
    return "cannot write " + path;
  bool written =
      std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
  if (std::fclose(file) != 0 || !written)
    return "cannot write " + path;

  if (!w.tools.validate.empty()) {
    std::string out = w.work / "stdout", err = w.work / "stderr";
    int status = runProcess({w.tools.validate, path}, out, err, kTimeoutSeconds);
    if (status == 127)
      return "cannot run " + w.tools.validate;
    if (status != 0)
      return "invalid module: " + read(err);
    ++totals.validated;
  }

  // "STATUS OUTBYTES ERRBYTES", then the two outputs.
  constexpr int wait = kTimeoutSeconds * 1000;
  std::string header;
  unsigned long long outBytes = 0, errBytes = 0;
  bool ok = w.host.send(path) && w.host.receive(header, 0, wait) &&
            std::sscanf(header.c_str(), "%d %llu %llu", &actual.status,
                        &outBytes, &errBytes) == 3;
  ok = ok && (!outBytes || w.host.receive(actual.out, outBytes, wait));
  ok = ok && (!errBytes || w.host.receive(actual.err, errBytes, wait));
  if (!ok) {
    w.host.stop();
    return "the Node host failed or timed out";
  }
  return {};
}

// Returns a description of the problem, or nothing if every variant agrees.
std::string compare(const std::string &text,
                    const std::vector<Variant> &variants, Worker &w,
                    Totals &totals, bool &skipped, std::string &trapKind) {
  SourceFile source("random.wc", text);
  Diagnostics diags;
  std::optional<Program> program = analyze(source, diags);
  if (!program)
    return "generator produced an invalid program:\n" + diags.render(source);

  Behaviour expected =
      interpretBehaviour(*program, source, skipped, trapKind);
  if (skipped)
    return {};

  for (const Variant &v : variants) {
    ir::Module module = lower(*program);
    std::string error = ir::verify(module);
    if (error.empty())
      error = optimize(module, v.passes);
    if (!error.empty())
      return v.name + ": verifier: " + error;
    Behaviour actual;
    error = v.target == Target::Native
                ? runNative(module, source, v, w, actual)
                : runWasm(module, source, w, totals, actual);
    if (!error.empty())
      return v.name + ": " + error;
    if (actual == expected)
      continue;
    return v.name + " differs: status " + std::to_string(actual.status) +
           " (want " + std::to_string(expected.status) + "), stderr \"" +
           actual.err + "\" (want \"" + expected.err + "\"), stdout " +
           (actual.out == expected.out ? "same" : "differs");
  }
  return {};
}

std::vector<Variant> makeVariants(bool native, bool wasm, bool full) {
  std::vector<Variant> variants;
  for (Target target : {Target::Native, Target::Wasm}) {
    if (target == Target::Native ? !native : !wasm)
      continue;
    std::string prefix = target == Target::Native ? "native " : "wasm ";
    variants.push_back({prefix + "passes=none", target, {}});
    variants.push_back({prefix + "passes=all", target, allPasses()});
    if (!full)
      continue;
    for (Pass p : allPasses())
      variants.push_back({prefix + "passes=" + name(p), target, {p}});
    if (target == Target::Native)
      variants.push_back(
          {prefix + "passes=all,llvm-O2", target, allPasses(), true});
  }
  return variants;
}

int usage() {
  std::fprintf(stderr,
               "usage: wc_difftest [--seed N] [--count N] [--jobs N] [--full]\n"
               "                   [--keep DIR] [--target native|wasm|both]\n"
               "                   [--node PATH] [--validate PATH]\n"
               "       wc_difftest --print SEED\n"
               "  --full  also test each pass alone and LLVM -O2\n"
               "  --validate ''  do not validate modules\n"
               "  --keep  where to save failing programs (default .)\n");
  return 2;
}

} // namespace

int main(int argc, char **argv) {
  std::uint64_t first = 1, count = 100;
  unsigned jobs = std::max(1u, std::thread::hardware_concurrency());
  bool full = false;
  fs::path keep = ".";
  Tools tools;
#ifdef WC_HAVE_LLVM
  bool native = true, wasm = true;
#else
  bool native = false, wasm = true;
#endif
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    bool more = i + 1 < argc;
    if (arg == "--seed" && more)
      first = std::strtoull(argv[++i], nullptr, 10);
    else if (arg == "--count" && more)
      count = std::strtoull(argv[++i], nullptr, 10);
    else if (arg == "--jobs" && more)
      jobs = static_cast<unsigned>(std::strtoul(argv[++i], nullptr, 10));
    else if (arg == "--keep" && more)
      keep = argv[++i];
    else if (arg == "--node" && more)
      tools.node = argv[++i];
    else if (arg == "--validate" && more)
      tools.validate = argv[++i];
    else if (arg == "--target" && more) {
      std::string target = argv[++i];
      if (target != "native" && target != "wasm" && target != "both")
        return usage();
      native = target != "wasm";
      wasm = target != "native";
    } else if (arg == "--full")
      full = true;
    else if (arg == "--print" && more) {
      write(stdout, generateProgram(std::strtoull(argv[++i], nullptr, 10)));
      return 0;
    } else
      return usage();
  }

  // A helper that died is reported, not fatal.
  std::signal(SIGPIPE, SIG_IGN);
  std::string pattern = (fs::temp_directory_path() / "wcdiff.XXXXXX").string();
  if (!mkdtemp(pattern.data()))
    return usage();
  const fs::path root = pattern;

  // Say so once, rather than report every program as a mismatch.
  if (wasm) {
    for (const std::string &tool : {tools.node, tools.validate}) {
      if (!tool.empty() && runProcess({tool, "--version"}, "/dev/null",
                                      "/dev/null", kTimeoutSeconds) != 0) {
        std::fprintf(stderr,
                     "error: cannot run '%s', which the Wasm variants need; "
                     "use --target native\n",
                     tool.c_str());
        return 2;
      }
    }
  }
  fs::create_directories(keep);
  const std::vector<Variant> variants = makeVariants(native, wasm, full);
  Totals totals;
  std::atomic<std::uint64_t> next{first};
  auto worker = [&](unsigned id) {
    fs::path work = root / std::to_string(id);
    fs::create_directory(work);
    Worker state(work, tools);
    for (std::uint64_t seed; (seed = next++) < first + count;) {
      std::string text = generateProgram(seed);
      bool skipped = false;
      std::string trapKind;
      std::string problem =
          compare(text, variants, state, totals, skipped, trapKind);

      std::lock_guard<std::mutex> lock(totals.mutex);
      if (skipped) {
        ++totals.skipped;
        continue;
      }
      ++totals.ran;
      if (!trapKind.empty())
        ++totals.traps[trapKind];
      if (!problem.empty()) {
        ++totals.failed;
        fs::path saved = keep / ("seed-" + std::to_string(seed) + ".wc");
        if (std::FILE *f = std::fopen(saved.c_str(), "wb")) {
          write(f, text);
          std::fclose(f);
        }
        std::printf("MISMATCH seed %llu: %s\n",
                    static_cast<unsigned long long>(seed), problem.c_str());
      }
    }
  };

  std::vector<std::thread> threads;
  for (unsigned id = 0; id < jobs; ++id)
    threads.emplace_back(worker, id);
  for (std::thread &t : threads)
    t.join();
  fs::remove_all(root);

  std::printf("seeds %llu..%llu, %zu variants: %d compared, %d skipped "
              "(out of fuel), %d mismatches\n",
              static_cast<unsigned long long>(first),
              static_cast<unsigned long long>(first + count - 1),
              variants.size(), totals.ran, totals.skipped, totals.failed);
  if (wasm && !tools.validate.empty())
    std::printf("  wasm modules validated: %llu\n",
                static_cast<unsigned long long>(totals.validated.load()));
  for (auto &[kind, n] : totals.traps)
    std::printf("  trapped with %s: %d\n", kind.c_str(), n);
  return totals.failed == 0 ? 0 : 1;
}
