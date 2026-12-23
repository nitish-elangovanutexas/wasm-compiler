// A very small test harness, so the tests need no external dependency.
#pragma once

#include <cstdio>
#include <string>
#include <vector>

namespace wctest {

struct Case {
  const char *name;
  void (*run)();
};

inline std::vector<Case> &cases() {
  static std::vector<Case> all;
  return all;
}

inline int &failures() {
  static int count = 0;
  return count;
}

struct Registrar {
  Registrar(const char *name, void (*run)()) { cases().push_back({name, run}); }
};

inline int runAll() {
  for (const Case &c : cases()) {
    int before = failures();
    c.run();
    if (failures() != before)
      std::fprintf(stderr, "FAILED: %s\n", c.name);
  }
  std::printf("%zu tests, %d failed checks\n", cases().size(), failures());
  return failures() == 0 ? 0 : 1;
}

} // namespace wctest

#define TEST(name)                                                             \
  static void name();                                                          \
  static const wctest::Registrar registrar_##name(#name, name);                \
  static void name()

#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__,           \
                   #condition);                                                \
      ++wctest::failures();                                                    \
    }                                                                          \
  } while (false)

#define CHECK_EQ(actual, expected)                                             \
  do {                                                                         \
    const std::string a_ = (actual);                                           \
    const std::string e_ = (expected);                                         \
    if (a_ != e_) {                                                            \
      std::fprintf(stderr, "%s:%d: got \"%s\", want \"%s\"\n", __FILE__,       \
                   __LINE__, a_.c_str(), e_.c_str());                          \
      ++wctest::failures();                                                    \
    }                                                                          \
  } while (false)
