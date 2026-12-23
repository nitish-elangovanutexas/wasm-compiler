// Limits and hostile input: every case must end in diagnostics, never in a
// crash. The nesting cases would overflow the stack without the limits.
#include <string>

#include "check.h"
#include "core/frontend.h"

using namespace wc;

namespace {

// The code of the first diagnostic, or "ok".
std::string firstError(const std::string &text) {
  SourceFile source("t.wc", text);
  Diagnostics diags;
  analyze(source, diags);
  return diags.empty() ? "ok" : diags.all().front().code;
}

std::string repeat(const std::string &piece, std::size_t count) {
  std::string out;
  for (std::size_t i = 0; i < count; ++i)
    out += piece;
  return out;
}

std::string inMain(const std::string &body) {
  return "fn main() {\n" + body + "\n}\n";
}

constexpr std::size_t kDeep = 200000;

} // namespace

TEST(deeplyNestedInputIsAnError) {
  CHECK_EQ(firstError(inMain("print(" + repeat("(", kDeep))), "E0202");
  CHECK_EQ(firstError(inMain("print(" + repeat("-", kDeep) + "1);")), "E0202");
  CHECK_EQ(firstError(inMain("print(" + repeat("!", kDeep) + "true);")), "E0202");
  CHECK_EQ(firstError(inMain("var a = " + repeat("[", kDeep))), "E0202");
  CHECK_EQ(firstError(inMain(repeat("{", kDeep))), "E0202");
  CHECK_EQ(firstError(inMain(repeat("if (true) {", kDeep))), "E0202");
  CHECK_EQ(firstError(inMain("var a: " + repeat("[", kDeep))), "E0202");
  CHECK_EQ(firstError(inMain("f(" + repeat("f(", kDeep))), "E0202");
  CHECK_EQ(firstError(inMain("var a = " + repeat("S { a: ", kDeep))), "E0202");
}

// These build deep trees without deep parser recursion.
TEST(longChainsAreAnError) {
  CHECK_EQ(firstError(inMain("print(1" + repeat(" + 1", kDeep) + ");")), "E0202");
  CHECK_EQ(firstError(inMain("print(a" + repeat("[0]", kDeep) + ");")), "E0202");
  CHECK_EQ(firstError(inMain("print(a" + repeat(".b", kDeep) + ");")), "E0202");
}

TEST(nestingJustInsideTheLimitIsAccepted) {
  CHECK_EQ(firstError(inMain("print(1" + repeat(" + 1", 190) + ");")), "ok");
  CHECK_EQ(firstError(inMain("print(" + repeat("(", 190) + "1" +
                             repeat(")", 190) + ");")),
           "ok");
  CHECK_EQ(firstError(inMain(repeat("{", 190) + repeat("}", 190))), "ok");
}

TEST(elseIfChainsAddNoNesting) {
  std::string body = "var x = 0;\nif (x == 0) {}" +
                     repeat(" else if (x == 1) { x = 2; }", 1000);
  CHECK_EQ(firstError(inMain(body)), "ok");
}

TEST(longStructChainIsAnError) {
  std::string text = "fn main() {}\n";
  for (int i = 0; i < 100000; ++i)
    text += "struct S" + std::to_string(i) + " { a: S" + std::to_string(i + 1) +
            " }\n";
  text += "struct S100000 { a: int }\n";
  CHECK_EQ(firstError(text), "E0410");

  // The same chain written innermost first is caught by the depth of the type.
  std::string reversed = "struct S0 { a: int }\n";
  for (int i = 1; i < 500; ++i)
    reversed += "struct S" + std::to_string(i) + " { a: S" +
                std::to_string(i - 1) + " }\n";
  CHECK_EQ(firstError(reversed + "fn main() {}\n"), "E0410");
}

TEST(sizeLimits) {
  CHECK_EQ(firstError(inMain("var a = [0; 65536];")), "E0410"); // Frame.
  CHECK_EQ(firstError(inMain("var a = [0; 32768];")), "ok");
  CHECK_EQ(firstError(inMain("var a = [0; 65537];")), "E0206");
  CHECK_EQ(firstError(inMain("var a: [[int; 256]; 257];")), "E0410");
  CHECK_EQ(firstError("struct S { a: [int; 40000], b: [int; 40000] }\n"
                      "fn main() {}"),
           "E0410");
  CHECK_EQ(firstError(inMain(repeat("print(1);\n", 5000))), "E0410");
}

TEST(truncatedInputIsAnError) {
  const std::string program =
      "struct S { a: [int; 2] }\n"
      "fn f(s: S) -> int { while (s.a[0] < 3) { s.a[0] = s.a[0] + 1; }\n"
      "  if (s.a[1] == 0) { return 1; } else { return int(2.5); } }\n"
      "fn main() { print(f(S { a: [0; 2] })); }\n";
  CHECK_EQ(firstError(program), "ok");
  // Every prefix must be handled; most are errors.
  for (std::size_t n = 0; n < program.size(); ++n)
    firstError(program.substr(0, n));
  // And so must every single byte deletion.
  for (std::size_t n = 0; n < program.size(); ++n)
    firstError(program.substr(0, n) + program.substr(n + 1));
}
