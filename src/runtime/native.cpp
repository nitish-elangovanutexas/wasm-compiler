// The runtime linked into every native program: output, traps and the stack.
#include <pthread.h>
#include <sys/mman.h>

#include <cstdio>
#include <cstdlib>

#include "runtime/shared.h"

// The compiled program's main function.
extern "C" void wc_main();

namespace {

void line(char *buf, std::size_t n) {
  buf[n++] = '\n';
  std::fwrite(buf, 1, n, stdout);
}

// Address space for the deepest legal recursion (SPEC.md section 8): 5000
// calls and 32 MiB of language-level frames, plus the compiler's own spills.
// MAP_NORESERVE: only pages that are touched use memory.
constexpr std::size_t kStackBytes = std::size_t{2} << 30;

void *start(void *) {
  wc_main();
  return nullptr;
}

} // namespace

extern "C" {

void wc_print_int(std::int64_t value) {
  char buf[wc::kFormatBufferSize + 1];
  line(buf, wc::formatInt(value, buf));
}

void wc_print_float(double value) {
  char buf[wc::kFormatBufferSize + 1];
  line(buf, wc::formatFloat(value, buf));
}

void wc_print_bool(std::int32_t value) {
  std::fputs(value ? "true\n" : "false\n", stdout);
}

[[noreturn]] void wc_trap(std::int32_t kind, std::uint32_t lineNumber,
                          std::uint32_t column) {
  std::fflush(stdout);
  char buf[wc::kFormatBufferSize];
  std::size_t n = wc::formatTrap(static_cast<wc::TrapKind>(kind), lineNumber,
                                 column, buf);
  std::fwrite(buf, 1, n, stderr);
  std::fflush(stderr);
  std::_Exit(wc::kTrapExitCode);
}

} // extern "C"

int main() {
  void *stack = mmap(nullptr, kStackBytes, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK,
                     -1, 0);
  pthread_attr_t attributes;
  pthread_t thread;
  if (stack == MAP_FAILED || pthread_attr_init(&attributes) != 0 ||
      pthread_attr_setstack(&attributes, stack, kStackBytes) != 0 ||
      pthread_create(&thread, &attributes, start, nullptr) != 0) {
    std::fputs("error: cannot create the program stack\n", stderr);
    return 2;
  }
  pthread_join(thread, nullptr);
  return 0;
}
