#include <string>

#include "check.h"
#include "core/frontend.h"
#include "gen/generator.h"

using namespace wc;

TEST(generatedProgramsAreValid) {
  for (std::uint64_t seed = 1; seed <= 500; ++seed) {
    SourceFile source("random.wc", generateProgram(seed));
    Diagnostics diags;
    if (!analyze(source, diags)) {
      std::fprintf(stderr, "seed %d:\n%s", static_cast<int>(seed),
                   diags.render(source).c_str());
      CHECK(false);
      return;
    }
  }
}

TEST(generationIsDeterministic) {
  CHECK_EQ(generateProgram(7), generateProgram(7));
  CHECK(generateProgram(7) != generateProgram(8));
}

// A failing seed must reproduce everywhere, so the text must not depend on the
// compiler. CI builds with GCC and Clang and both must produce this hash. After
// changing the generator, update the constant.
TEST(generatorOutputIsTheSameWithEveryCompiler) {
  std::uint64_t hash = 0xcbf29ce484222325; // FNV-1a.
  for (std::uint64_t seed = 1; seed <= 200; ++seed)
    for (char c : generateProgram(seed))
      hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3;
  CHECK_EQ(std::to_string(hash), "16482502378450853061");
}
