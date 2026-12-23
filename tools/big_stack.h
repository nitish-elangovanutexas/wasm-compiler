// Runs a function on a thread with a large stack. The interpreter and compiler
// recurse, bounded by the language limits, and the default 8 MiB is not enough
// for the worst case. Only address space is reserved; unused pages cost nothing.
#pragma once

#include <pthread.h>

#include <cstdio>
#include <cstdlib>
#include <functional>

namespace wc {

inline constexpr std::size_t kToolStackBytes = std::size_t{2} << 30;

inline int runOnBigStack(const std::function<int()> &body) {
  struct Context {
    const std::function<int()> *body;
    int result;
  } context{&body, 0};

  pthread_attr_t attributes;
  pthread_attr_init(&attributes);
  pthread_attr_setstacksize(&attributes, kToolStackBytes);
  pthread_t thread;
  int failed = pthread_create(
      &thread, &attributes,
      [](void *raw) -> void * {
        auto *c = static_cast<Context *>(raw);
        c->result = (*c->body)();
        return nullptr;
      },
      &context);
  pthread_attr_destroy(&attributes);
  if (failed) {
    std::fprintf(stderr, "error: cannot create a thread with a 2 GiB stack\n");
    return 2;
  }
  pthread_join(thread, nullptr);
  return context.result;
}

} // namespace wc
