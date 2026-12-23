#include "web/playground.h"

#include <cstdio>

#include "core/checker.h"
#include "core/lexer.h"
#include "core/lower.h"
#include "core/parser.h"
#include "core/verifier.h"
#include "wasm/emit.h"

namespace wc {
namespace {

// Long listings are of no use in a page, and slow it down.
constexpr std::size_t kMaxListing = 400 * 1000;

std::string quoted(std::string_view s) {
  std::string out = "\"";
  for (char c : s) {
    auto byte = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (c == '\n') {
      out += "\\n";
    } else if (byte < 0x20) {
      char escape[8];
      std::snprintf(escape, sizeof escape, "\\u%04x", byte);
      out += escape;
    } else {
      out += c;
    }
  }
  return out + '"';
}

std::string listing(std::string text) {
  if (text.size() > kMaxListing) {
    text.resize(kMaxListing);
    text += "\n... (cut short)\n";
  }
  return quoted(text);
}

std::size_t instructions(const ir::Module &m) {
  std::size_t n = 0;
  for (const auto &f : m.functions)
    n += f->instructionCount();
  return n;
}

std::string diagnosticList(const SourceFile &source, const Diagnostics &diags) {
  std::string out = "[";
  for (const Diagnostic &d : diags.all()) {
    LineColumn at = source.locate(d.span.begin);
    if (out.size() > 1)
      out += ',';
    out += "{\"line\":" + std::to_string(at.line) +
           ",\"column\":" + std::to_string(at.column) +
           ",\"length\":" + std::to_string(d.span.end - d.span.begin) +
           ",\"code\":" + quoted(d.code) +
           ",\"message\":" + quoted(d.message) + "}";
  }
  return out + "]";
}

} // namespace

PlaygroundResult compileForPlayground(std::string_view text,
                                      const std::vector<Pass> &passes) {
  PlaygroundResult result;
  std::string tokens, ast, stages, wat, error;
  Diagnostics diags;
  SourceFile source("program.wc", std::string(text));

  // The front end stage by stage, to keep what each one produces.
  bool ok = text.size() <= kMaxSourceBytes;
  if (!ok)
    diags.error({0, 0}, "E0410", "source file is larger than 16 MiB");
  Program program;
  if (ok) {
    std::vector<Token> list = lex(source, diags);
    tokens = dumpTokens(source, list);
    program = parse(source, list, diags);
    if (diags.empty()) {
      check(program, diags);
      ast = dumpAst(source, program);
    }
    ok = diags.empty();
  }

  if (ok) {
    ir::Module module = lower(program);
    error = ir::verify(module);
    auto record = [&](const char *stage) {
      if (!stages.empty())
        stages += ',';
      stages += "{\"name\":" + quoted(stage) +
                ",\"instructions\":" + std::to_string(instructions(module)) +
                ",\"ir\":" + listing(ir::print(module, &source)) + "}";
    };
    if (error.empty()) {
      record("lowering");
      error = optimize(module, passes,
                       [&](Pass pass) { record(name(pass)); });
    }
    if (error.empty()) {
      wasm::Module out = wasm::compile(module, source);
      wat = wasm::toText(out);
      result.module = wasm::encode(out);
    }
    ok = error.empty();
  }

  result.json = std::string("{\"ok\":") + (ok ? "true" : "false") +
                ",\"diagnostics\":" + diagnosticList(source, diags) +
                ",\"rendered\":" +
                quoted(diags.empty() ? "" : diags.render(source)) +
                ",\"tokens\":" + listing(tokens) + ",\"ast\":" + listing(ast) +
                ",\"stages\":[" + stages + "],\"wat\":" + listing(wat) +
                ",\"error\":" + quoted(error) + "}";
  return result;
}

} // namespace wc
