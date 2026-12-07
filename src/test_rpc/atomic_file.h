#pragma once

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace ssf2t::test_rpc {

// Atomically writes up to two contiguous buffers (`part1`, optional `part2`) to `path` via a sibling
// `.tmp` file + rename (with Windows overwrite fallback). Creates parent directories if needed.
inline bool WriteFileAtomic(const std::filesystem::path& path, const void* part1, size_t size1,
                            const void* part2 = nullptr, size_t size2 = 0, std::string* error = nullptr) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (const fs::path parent = path.parent_path(); !parent.empty()) {
    fs::create_directories(parent, ec);
    if (ec && !fs::is_directory(parent)) {
      if (error != nullptr) *error = "cannot create directory '" + parent.string() + "': " + ec.message();
      return false;
    }
  }

  const fs::path temp_path = path.string() + ".tmp";
  {
    std::ofstream out(temp_path, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error != nullptr) *error = "cannot open temp file '" + temp_path.string() + "'";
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
      if (error != nullptr) *error = "failed writing temp file '" + temp_path.string() + "'";
      std::error_code rm_ec;
      fs::remove(temp_path, rm_ec);
      return false;
    }
  }

  ec.clear();
  fs::rename(temp_path, path, ec);
  if (ec) {
    // Windows rename fails when the destination already exists: remove target and retry once.
    std::error_code rm_ec;
    fs::remove(path, rm_ec);
    ec.clear();
    fs::rename(temp_path, path, ec);
  }
  if (ec) {
    if (error != nullptr) *error = "failed renaming file '" + path.string() + "': " + ec.message();
    std::error_code rm_ec;
    fs::remove(temp_path, rm_ec);
    return false;
  }
  return true;
}

}  // namespace ssf2t::test_rpc
