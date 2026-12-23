// Collected compile errors and their caret rendering.
#pragma once

#include <string>
#include <vector>

#include "core/source.h"

namespace wc {

struct Diagnostic {
  Span span;
  const char *code; // "E0101"; see SPEC.md section 11.
  std::string message;
};

class Diagnostics {
public:
  static constexpr std::size_t kMaxErrors = 50;

  // Errors past kMaxErrors are dropped.
  void error(Span span, const char *code, std::string message);
  bool empty() const { return all_.empty(); }
  bool full() const { return all_.size() >= kMaxErrors; }
  std::size_t count() const { return all_.size(); }
  const std::vector<Diagnostic> &all() const { return all_; }

  // Renders every diagnostic in source order.
  std::string render(const SourceFile &source) const;

private:
  std::vector<Diagnostic> all_;
};

} // namespace wc
