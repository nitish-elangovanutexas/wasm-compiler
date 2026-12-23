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
