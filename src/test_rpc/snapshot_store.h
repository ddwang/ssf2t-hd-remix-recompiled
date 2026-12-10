#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "test_rpc/contracts.h"

namespace ssf2t::test_rpc {

struct SnapshotInfo {
  std::string name;
  GuestImageKind guest = GuestImageKind::kUnknown;
  uint32_t checksum = 0;
  size_t payload_bytes = 0;
};

struct StoredSnapshot {
  SnapshotInfo info;
  // Shared so Get() and the restore path hand the (large) payload around without copying it.
  std::shared_ptr<const std::vector<uint8_t>> blob;
};

// Thread-safe named savestate store supporting in-memory storage and validated atomic file serialization.
class SnapshotStore {
 public:
  // Validates snapshot name: non-empty, <= 64 chars, ASCII [A-Za-z0-9._-].
  static bool IsValidName(std::string_view name);

  // Stores a named snapshot in memory (overwriting any existing entry with the same name).
  bool Put(std::string_view name, GuestImageKind guest, uint32_t checksum, std::vector<uint8_t> blob,
           std::string* error = nullptr);

  // Retrieves a named snapshot. Returns nullptr if missing or if `expected_guest` != kUnknown and mismatches.
  std::shared_ptr<const StoredSnapshot> Get(std::string_view name,
                                            GuestImageKind expected_guest = GuestImageKind::kUnknown,
                                            std::string* error = nullptr) const;

  bool Delete(std::string_view name);
  std::vector<SnapshotInfo> List() const;  // sorted lexicographically by name

  // Atomically writes a snapshot file (writes to temporary file in same directory, then renames).
  static bool SaveToFile(const std::filesystem::path& path, GuestImageKind guest, uint32_t checksum,
                         const std::vector<uint8_t>& blob, std::string* error = nullptr);

  // Reads and validates a snapshot file from disk. Returns nullptr on failure.
  static std::shared_ptr<const StoredSnapshot> LoadFromFile(const std::filesystem::path& path,
                                                            GuestImageKind expected_guest = GuestImageKind::kUnknown,
                                                            std::string* error = nullptr);

 private:
  mutable std::mutex mutex_;
  std::unordered_map<std::string, std::shared_ptr<const StoredSnapshot>> entries_;
};

}  // namespace ssf2t::test_rpc
