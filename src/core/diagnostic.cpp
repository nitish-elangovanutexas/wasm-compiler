#include "core/diagnostic.h"

#include <algorithm>

namespace wc {
namespace {

// Long lines are cut to a window around the error, so output stays bounded.
constexpr std::size_t kWindow = 160;

std::string renderOne(const SourceFile &source, const Diagnostic &d) {
  LineColumn at = source.locate(d.span.begin);
  std::string number = std::to_string(at.line);
  std::string out = source.name() + ":" + number + ":" +
                    std::to_string(at.column) + ": error[" + d.code +
                    "]: " + d.message + "\n";

  std::string_view line = source.line(at.line);
  std::size_t column = at.column - 1;
  std::size_t start = column > kWindow / 2 ? column - kWindow / 2 : 0;
  std::string_view shown =
      start < line.size() ? line.substr(start, kWindow) : std::string_view();

  out += "  " + number + " | ";
  for (char c : shown) {
    auto byte = static_cast<unsigned char>(c);
    // Keep tabs for alignment; hide other control and non-ASCII bytes.
    out += c == '\t' || (byte >= 0x20 && byte < 0x7f) ? c : '?';
  }
  out += "\n  " + std::string(number.size(), ' ') + " | ";
  for (std::size_t i = start; i < column; ++i)
    out += i < line.size() && line[i] == '\t' ? '\t' : ' ';
  out += '^';
  // Underline the rest of the span on this line.
  std::size_t length = d.span.end - d.span.begin;
  std::size_t visible = column < line.size() ? line.size() - column : 0;
  std::size_t underline = std::min({length, visible, kWindow / 2});
  if (underline > 1)
    out += std::string(underline - 1, '~');
  out += '\n';
  return out;
}

} // namespace

void Diagnostics::error(Span span, const char *code, std::string message) {
  if (full())
    return;
  // Recovery can fail twice at one token, e.g. at every block left open.
  if (!all_.empty() && all_.back().span.begin == span.begin &&
      all_.back().message == message)
    return;
  all_.push_back({span, code, std::move(message)});
}

std::string Diagnostics::render(const SourceFile &source) const {
  std::vector<const Diagnostic *> sorted;
  for (const Diagnostic &d : all_)
    sorted.push_back(&d);
  std::stable_sort(sorted.begin(), sorted.end(),
                   [](const Diagnostic *a, const Diagnostic *b) {
                     return a->span.begin < b->span.begin;
                   });
  std::string out;
  for (const Diagnostic *d : sorted)
    out += renderOne(source, *d);
  if (full())
    out += "too many errors; stopping after " + std::to_string(kMaxErrors) +
           "\n";
  return out;
}

} // namespace wc
