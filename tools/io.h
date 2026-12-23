// File and stream helpers for the command line tools.
#pragma once

#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

#include "core/source.h"

namespace wc {

// Reads at most one byte past the source limit, so that oversized (or endless)
// input is rejected by the front end without being loaded whole.
inline std::optional<std::string> readFile(const std::string &path) {
  std::FILE *file = std::fopen(path.c_str(), "rb");
  if (!file)
    return std::nullopt;
  std::string text;
  char buf[1 << 16];
  std::size_t n;
  while (text.size() <= kMaxSourceBytes &&
         (n = std::fread(buf, 1, sizeof buf, file)) > 0)
    text.append(buf, n);
  bool failed = std::ferror(file) != 0;
  std::fclose(file);
  if (failed)
    return std::nullopt;
  return text;
}

inline void write(std::FILE *stream, std::string_view text) {
  std::fwrite(text.data(), 1, text.size(), stream);
}

} // namespace wc
