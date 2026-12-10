#pragma once

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace ssf2t::test_rpc {

// The path as UTF-8 for messages; path::string() throws on Windows for characters outside the ANSI code page.
inline std::string Utf8(const std::filesystem::path& path) {
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

// Atomically writes up to two contiguous buffers (`part1`, optional `part2`) to `path` via a sibling `.tmp` file and a
// rename, which replaces an existing file on every platform. Creates parent directories if needed. Never throws.
inline bool WriteFileAtomic(const std::filesystem::path& path, const void* part1, size_t size1,
                            const void* part2 = nullptr, size_t size2 = 0, std::string* error = nullptr) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (const fs::path parent = path.parent_path(); !parent.empty()) {
    fs::create_directories(parent, ec);
    std::error_code dir_ec;
    if (ec && !fs::is_directory(parent, dir_ec)) {
      if (error != nullptr) *error = "cannot create directory '" + Utf8(parent) + "': " + ec.message();
      return false;
    }
  }

  fs::path temp_path = path;  // appended on the path itself: narrowing a non-ANSI Windows path would throw
  temp_path += ".tmp";
  {
    std::ofstream out(temp_path, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error != nullptr) *error = "cannot open temp file '" + Utf8(temp_path) + "'";
      return false;
    }
    if (part1 != nullptr && size1 > 0) {
      out.write(static_cast<const char*>(part1), static_cast<std::streamsize>(size1));
    }
    if (part2 != nullptr && size2 > 0) {
      out.write(static_cast<const char*>(part2), static_cast<std::streamsize>(size2));
    }
    out.close();
    if (!out) {
      if (error != nullptr) *error = "failed writing temp file '" + Utf8(temp_path) + "'";
      std::error_code rm_ec;
      fs::remove(temp_path, rm_ec);
      return false;
    }
  }

  ec.clear();
  fs::rename(temp_path, path, ec);
  if (ec) {
    if (error != nullptr) *error = "failed renaming file '" + Utf8(path) + "': " + ec.message();
    std::error_code rm_ec;
    fs::remove(temp_path, rm_ec);
    return false;
  }
  return true;
}

}  // namespace ssf2t::test_rpc
