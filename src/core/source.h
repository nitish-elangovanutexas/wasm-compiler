// Source text, byte spans into it and line/column lookup.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace wc {

inline constexpr std::size_t kMaxSourceBytes = std::size_t{16} << 20;

// Half-open byte range [begin, end) in the source file.
struct Span {
  std::uint32_t begin = 0;
  std::uint32_t end = 0;
};

// Both 1-based; the column counts bytes.
struct LineColumn {
  std::uint32_t line = 1;
  std::uint32_t column = 1;
};

class SourceFile {
public:
  SourceFile(std::string name, std::string text);

  const std::string &name() const { return name_; }
  std::string_view text() const { return text_; }
  std::string_view slice(Span span) const;
  LineColumn locate(std::uint32_t offset) const;
  // The text of a line, without its newline.
  std::string_view line(std::uint32_t number) const;

private:
  std::string name_;
  std::string text_;
  std::vector<std::uint32_t> lineStarts_;
};

} // namespace wc
