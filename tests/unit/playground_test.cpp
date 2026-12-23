#include <string>

#include "check.h"
#include "web/playground.h"

using namespace wc;

namespace {

bool has(const std::string &text, const char *part) {
  return text.find(part) != std::string::npos;
}

} // namespace

TEST(playgroundReportsEveryStage) {
  PlaygroundResult r = compileForPlayground(
      "fn twice(x: int) -> int { return x * 2; }\n"
      "fn main() { print(twice(21)); }\n",
      allPasses());
  CHECK(has(r.json, "\"ok\":true"));
  CHECK(has(r.json, "\"name\":\"lowering\""));
  CHECK(has(r.json, "\"name\":\"inline\""));
  CHECK(has(r.json, "\"name\":\"dce\""));
  CHECK(has(r.json, "(module"));
  CHECK(r.module.size() > 8);
  CHECK(r.module[1] == 'a' && r.module[2] == 's' && r.module[3] == 'm');
}

TEST(playgroundListsOnlyThePassesAsked) {
  PlaygroundResult r =
      compileForPlayground("fn main() {}", {Pass::Dce});
  CHECK(has(r.json, "\"name\":\"dce\""));
  CHECK(!has(r.json, "\"name\":\"inline\""));
}

TEST(playgroundReportsDiagnostics) {
  PlaygroundResult r =
      compileForPlayground("fn main() {\n  print(\"a\\b\");\n}\n", allPasses());
  CHECK(has(r.json, "\"ok\":false"));
  CHECK(has(r.json, "\"line\":2,\"column\":9"));
  CHECK(has(r.json, "\"code\":\"E0101\""));
  // Quotes and backslashes in the source are escaped.
  CHECK(has(r.json, "print(\\\"a\\\\b\\\")"));
  CHECK(r.module.empty());
}
