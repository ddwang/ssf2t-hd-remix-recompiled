#include "test_rpc/snapshot_store.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "test_rpc/atomic_file.h"

namespace ssf2t::test_rpc {
namespace {

constexpr SnapshotHeader kDefaultHeader{};
constexpr uint32_t kSnapshotMagic = kDefaultHeader.magic;
constexpr uint16_t kSnapshotFormatVersion = kDefaultHeader.format_version;
constexpr size_t kSnapshotHeaderBytes = 16;
constexpr size_t kMaxSnapshotNameLength = 64;

void WriteLE16(uint8_t* dst, uint16_t value) {
  dst[0] = static_cast<uint8_t>(value & 0x00FFu);
  dst[1] = static_cast<uint8_t>((value >> 8) & 0x00FFu);
}

void WriteLE32(uint8_t* dst, uint32_t value) {
  dst[0] = static_cast<uint8_t>(value & 0x000000FFu);
  dst[1] = static_cast<uint8_t>((value >> 8) & 0x000000FFu);
  dst[2] = static_cast<uint8_t>((value >> 16) & 0x000000FFu);
  dst[3] = static_cast<uint8_t>((value >> 24) & 0x000000FFu);
}

uint16_t ReadLE16(const uint8_t* bytes) {
  return static_cast<uint16_t>(static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8));
}

uint32_t ReadLE32(const uint8_t* bytes) {
  return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) |
         (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
}

void EncodeHeader(uint8_t (&header)[kSnapshotHeaderBytes], GuestImageKind guest, uint32_t checksum,
                  size_t payload_bytes) {
  WriteLE32(header + 0, kSnapshotMagic);
  WriteLE16(header + 4, kSnapshotFormatVersion);
  header[6] = static_cast<uint8_t>(guest);
  header[7] = 0;  // reserved
  WriteLE32(header + 8, checksum);
  WriteLE32(header + 12, static_cast<uint32_t>(payload_bytes));
}

bool IsValidGuestImageValue(uint8_t value) {
  return value == static_cast<uint8_t>(GuestImageKind::kUnknown) ||
         value == static_cast<uint8_t>(GuestImageKind::kBase013) ||
         value == static_cast<uint8_t>(GuestImageKind::kTitleUpdate023);
}

bool DecodeHeader(const uint8_t* header_bytes, size_t total_file_bytes, GuestImageKind expected_guest,
                  SnapshotInfo& out_info, std::string* error) {
  if (ReadLE32(header_bytes) != kSnapshotMagic) {
    SetError(error, "snapshot magic mismatch");
    return false;
  }
  if (ReadLE16(header_bytes + 4) != kSnapshotFormatVersion) {
    SetError(error, "unsupported snapshot format version");
    return false;
  }
  const uint8_t guest_value = header_bytes[6];
  if (!IsValidGuestImageValue(guest_value)) {
    SetError(error, "invalid guest image kind in snapshot header");
    return false;
  }
  const auto guest = static_cast<GuestImageKind>(guest_value);
  const uint32_t payload_bytes = ReadLE32(header_bytes + 12);
  if (kSnapshotHeaderBytes + static_cast<size_t>(payload_bytes) != total_file_bytes) {
    SetError(error, "snapshot payload size does not match file size");
    return false;
  }
  if (expected_guest != GuestImageKind::kUnknown && guest != expected_guest) {
    SetError(error, "snapshot guest mismatch: expected " + std::string(GuestImageName(expected_guest)) +
                        ", found " + std::string(GuestImageName(guest)));
    return false;
  }
  out_info.guest = guest;
  out_info.checksum = ReadLE32(header_bytes + 8);
  out_info.payload_bytes = payload_bytes;
  return true;
}

}  // namespace

bool SnapshotStore::IsValidName(std::string_view name) {
  if (name.empty() || name.size() > kMaxSnapshotNameLength || name == "." || name == "..") {
    return false;
  }
  for (const char c : name) {
    const bool is_legal = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                          c == '.' || c == '_' || c == '-';
    if (!is_legal) return false;
  }
  return true;
}

bool SnapshotStore::Put(std::string_view name, GuestImageKind guest, uint32_t checksum,
                        std::vector<uint8_t> blob, std::string* error) {
  if (!IsValidName(name)) {
    SetError(error, "invalid snapshot name: expected up to " + std::to_string(kMaxSnapshotNameLength) +
                        " of [A-Za-z0-9._-]");
    return false;
  }
  const std::string key(name);
  const size_t payload_bytes = blob.size();
  auto entry = std::make_shared<StoredSnapshot>();
  entry->info.name = key;
  entry->info.guest = guest;
  entry->info.checksum = checksum;
  entry->info.payload_bytes = payload_bytes;
  entry->blob = std::make_shared<const std::vector<uint8_t>>(std::move(blob));
  std::lock_guard<std::mutex> lock(mutex_);
  entries_[key] = std::move(entry);
  return true;
}

std::shared_ptr<const StoredSnapshot> SnapshotStore::Get(std::string_view name, GuestImageKind expected_guest,
                                                         std::string* error) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = entries_.find(std::string(name));
  if (it == entries_.end()) {
    SetError(error, "snapshot not found: " + std::string(name));
    return nullptr;
  }
  if (expected_guest != GuestImageKind::kUnknown && it->second->info.guest != expected_guest) {
    SetError(error, "snapshot guest mismatch: expected " + std::string(GuestImageName(expected_guest)) +
                        ", found " + std::string(GuestImageName(it->second->info.guest)));
    return nullptr;
  }
  return it->second;
}

bool SnapshotStore::Delete(std::string_view name) {
  std::lock_guard<std::mutex> lock(mutex_);
  return entries_.erase(std::string(name)) != 0;
}

std::vector<SnapshotInfo> SnapshotStore::List() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<SnapshotInfo> out;
  out.reserve(entries_.size());
  for (const auto& entry : entries_) {
    out.push_back(entry.second->info);
  }
  std::sort(out.begin(), out.end(),
            [](const SnapshotInfo& lhs, const SnapshotInfo& rhs) { return lhs.name < rhs.name; });
  return out;
}

bool SnapshotStore::SaveToFile(const std::filesystem::path& path, GuestImageKind guest, uint32_t checksum,
                               const std::vector<uint8_t>& blob, std::string* error) {
  uint8_t header[kSnapshotHeaderBytes];
  EncodeHeader(header, guest, checksum, blob.size());
  return WriteFileAtomic(path, header, kSnapshotHeaderBytes, blob.data(), blob.size(), error);
}

std::shared_ptr<const StoredSnapshot> SnapshotStore::LoadFromFile(const std::filesystem::path& path,
                                                                  GuestImageKind expected_guest,
                                                                  std::string* error) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) {
    SetError(error, "cannot open snapshot file '" + path.string() + "'");
    return nullptr;
  }
  const std::streamoff end_pos = in.tellg();
  if (end_pos < static_cast<std::streamoff>(kSnapshotHeaderBytes)) {
    SetError(error, end_pos < 0 ? "cannot determine size of snapshot file '" + path.string() + "'"
                                : "snapshot file too small to contain a 16-byte header");
    return nullptr;
  }
  in.seekg(0, std::ios::beg);
  uint8_t header[kSnapshotHeaderBytes];
  if (!in.read(reinterpret_cast<char*>(header), static_cast<std::streamsize>(kSnapshotHeaderBytes))) {
    SetError(error, "failed reading snapshot header '" + path.string() + "'");
    return nullptr;
  }

  auto stored = std::make_shared<StoredSnapshot>();
  if (!DecodeHeader(header, static_cast<size_t>(end_pos), expected_guest, stored->info, error)) {
    return nullptr;
  }
  std::vector<uint8_t> blob(stored->info.payload_bytes);
  if (!blob.empty() &&
      !in.read(reinterpret_cast<char*>(blob.data()), static_cast<std::streamsize>(blob.size()))) {
    SetError(error, "failed reading snapshot file '" + path.string() + "'");
    return nullptr;
  }
  stored->blob = std::make_shared<const std::vector<uint8_t>>(std::move(blob));
  return stored;
}

}  // namespace ssf2t::test_rpc
