// Differential testing: for each seed, the interpreter and the native builds
// must agree on standard output, standard error and exit status.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "big_stack.h"
#include "core/frontend.h"
#include "core/interp.h"
#include "core/lower.h"
#include "core/passes.h"
#include "core/verifier.h"
#include "gen/generator.h"
#include "io.h"
#include "llvm/backend.h"
#include "process.h"

using namespace wc;
namespace fs = std::filesystem;

namespace {

constexpr std::uint64_t kFuel = 5'000'000;
constexpr unsigned kTimeoutSeconds = 60;

struct Variant {
  std::string name;
  std::vector<Pass> passes;
  bool llvmO2 = false;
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

// Returns a description of the problem, or nothing if every variant agrees.
std::string compare(const std::string &text,
                    const std::vector<Variant> &variants, const fs::path &work,
                    bool &skipped, std::string &trapKind) {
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
    BackendOptions options;
    options.llvmO2 = v.llvmO2;
    std::string binary = work / "program";
    if (!buildExecutable(module, source, options, binary, error))
      return v.name + ": build failed: " + error;

    std::string out = work / "stdout", err = work / "stderr";
    Behaviour actual;
    actual.status = runProcess(binary, out, err, kTimeoutSeconds);
    actual.out = readFile(out).value_or("<unreadable>");
    actual.err = readFile(err).value_or("<unreadable>");
    if (actual == expected)
      continue;
    return v.name + " differs: status " + std::to_string(actual.status) +
           " (want " + std::to_string(expected.status) + "), stderr \"" +
           actual.err + "\" (want \"" + expected.err + "\"), stdout " +
           (actual.out == expected.out ? "same" : "differs");
  }
  return {};
}

std::vector<Variant> makeVariants(bool full) {
  std::vector<Variant> variants = {{"passes=none", {}, false},
                                   {"passes=all", allPasses(), false}};
  if (full) {
    for (Pass p : allPasses())
      variants.push_back({std::string("passes=") + name(p), {p}, false});
    variants.push_back({"passes=all,llvm-O2", allPasses(), true});
  }
  return variants;
}

int usage() {
  std::fprintf(stderr,
               "usage: wc_difftest [--seed N] [--count N] [--jobs N] [--full]\n"
               "                   [--keep DIR]\n"
               "       wc_difftest --print SEED\n"
               "  --full  also test each pass alone and LLVM -O2\n"
               "  --keep  where to save failing programs (default .)\n");
  return 2;
}

} // namespace

int main(int argc, char **argv) {
  std::uint64_t first = 1, count = 100;
  unsigned jobs = std::max(1u, std::thread::hardware_concurrency());
  bool full = false;
  fs::path keep = ".";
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
    else if (arg == "--full")
      full = true;
    else if (arg == "--print" && more) {
      write(stdout, generateProgram(std::strtoull(argv[++i], nullptr, 10)));
      return 0;
    } else
      return usage();
  }

  std::string pattern = (fs::temp_directory_path() / "wcdiff.XXXXXX").string();
  if (!mkdtemp(pattern.data()))
    return usage();
  const fs::path root = pattern;

  const std::vector<Variant> variants = makeVariants(full);
  Totals totals;
  std::atomic<std::uint64_t> next{first};
  auto worker = [&](unsigned id) {
    fs::path work = root / std::to_string(id);
    fs::create_directory(work);
    // The interpreter needs a deep stack for the recursion-limit programs.
    runOnBigStack([&] {
      for (std::uint64_t seed; (seed = next++) < first + count;) {
        std::string text = generateProgram(seed);
        bool skipped = false;
        std::string trapKind;
        std::string problem =
            compare(text, variants, work, skipped, trapKind);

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
      return 0;
    });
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
  for (auto &[kind, n] : totals.traps)
    std::printf("  trapped with %s: %d\n", kind.c_str(), n);
  return totals.failed == 0 ? 0 : 1;
}
