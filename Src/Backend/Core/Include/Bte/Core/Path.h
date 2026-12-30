#pragma once

#include <filesystem>
#include <string>

namespace bte::core {

// External APIs such as SQLite require UTF-8, including on Windows where
// filesystem::path stores native UTF-16 code units.
[[nodiscard]] inline std::string pathUtf8(const std::filesystem::path &path) {
  const auto encoded = path.u8string();
  return {encoded.begin(), encoded.end()};
}

} // namespace bte::core
