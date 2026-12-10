// Authoritative conformance tests for src/test_rpc/snapshot_store.{h,cpp} (W1-snap).
// Workers must NOT weaken or delete checks in this file.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "test_rpc/contracts.h"
#include "test_rpc/snapshot_store.h"

namespace {

using namespace ssf2t::test_rpc;
namespace fs = std::filesystem;

int g_failures = 0;

void Check(bool cond, const char* what) {
  if (cond) return;
  std::printf("FAIL: %s\n", what);
  ++g_failures;
}

void TestNameValidation() {
  Check(SnapshotStore::IsValidName("round1_ryu-ken.v1"), "valid alphanumeric + ._-");
  Check(!SnapshotStore::IsValidName(""), "empty name rejected");
  Check(!SnapshotStore::IsValidName("../escape"), "path traversal rejected");
  Check(!SnapshotStore::IsValidName("bad name"), "space rejected");
  Check(!SnapshotStore::IsValidName(std::string(65, 'a')), "name > 64 chars rejected");
}

void TestMemoryStore() {
  SnapshotStore store;
  std::string err;

  Check(!store.Put("../bad", GuestImageKind::kBase013, 1, {1, 2}, &err) && !err.empty(), "invalid name rejected on Put");
  Check(store.Put("zeta", GuestImageKind::kBase013, 0x11223344u, {10, 20, 30}, &err), "Put zeta");
  Check(store.Put("alpha", GuestImageKind::kTitleUpdate023, 0xAABBCCDDu, {1, 2, 3, 4}, &err), "Put alpha");

  const auto list = store.List();
  Check(list.size() == 2 && list[0].name == "alpha" && list[1].name == "zeta", "List sorted lexicographically");

  auto got = store.Get("zeta", GuestImageKind::kBase013, &err);
  Check(got != nullptr && got->info.checksum == 0x11223344u && *got->blob == std::vector<uint8_t>({10, 20, 30}),
        "Get returns exact snapshot");

  // Guest mismatch rejected
  auto mismatch = store.Get("zeta", GuestImageKind::kTitleUpdate023, &err);
  Check(mismatch == nullptr && !err.empty(), "Get rejects mismatched guest image");

  Check(store.Delete("zeta") && !store.Delete("zeta"), "Delete succeeds once");
  Check(store.Delete("alpha"), "Delete removes remaining entry");
  Check(store.List().empty(), "empty after deleting all entries");
}

std::vector<uint8_t> ReadFileBytes(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool WriteFileBytes(const fs::path& path, const std::vector<uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return out.good();
}

void TestFileCodecAndAtomicDiskRoundTrip() {
  const std::vector<uint8_t> payload = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03};
  const fs::path path = fs::temp_directory_path() / "ssf2t_test_rpc_snapshot.ssnp";
  std::error_code ec;
  fs::remove(path, ec);

  std::string err;
  Check(SnapshotStore::SaveToFile(path, GuestImageKind::kBase013, 0xCAFEBABEu, payload, &err),
        "SaveToFile succeeds (base013)");
  auto dec = SnapshotStore::LoadFromFile(path, GuestImageKind::kBase013, &err);
  Check(dec != nullptr && dec->info.checksum == 0xCAFEBABEu && *dec->blob == payload, "file round-trip");

  // Wrong guest rejected
  Check(SnapshotStore::LoadFromFile(path, GuestImageKind::kTitleUpdate023, &err) == nullptr,
        "LoadFromFile rejects guest mismatch");

  const std::vector<uint8_t> encoded = ReadFileBytes(path);

  // Corrupted magic rejected
  std::vector<uint8_t> bad_magic = encoded;
  bad_magic[0] ^= 0xFF;
  Check(WriteFileBytes(path, bad_magic), "rewrite with corrupted magic");
  Check(SnapshotStore::LoadFromFile(path, GuestImageKind::kUnknown, &err) == nullptr,
        "LoadFromFile rejects corrupted magic");

  // Truncated payload rejected
  const std::vector<uint8_t> truncated(encoded.begin(), encoded.end() - 2);
  Check(WriteFileBytes(path, truncated), "rewrite truncated");
  Check(SnapshotStore::LoadFromFile(path, GuestImageKind::kUnknown, &err) == nullptr,
        "LoadFromFile rejects truncated file");

  // Disk save + load (the one the codec round-trip above already exercised, with the TU guest)
  Check(SnapshotStore::SaveToFile(path, GuestImageKind::kTitleUpdate023, 0x12345678u, payload, &err),
        "SaveToFile succeeds");
  auto loaded = SnapshotStore::LoadFromFile(path, GuestImageKind::kTitleUpdate023, &err);
  Check(loaded != nullptr && loaded->info.checksum == 0x12345678u && *loaded->blob == payload,
        "LoadFromFile matches saved bytes");

  fs::remove(path, ec);
}

}  // namespace

int main() {
  TestNameValidation();
  TestMemoryStore();
  TestFileCodecAndAtomicDiskRoundTrip();
  if (g_failures == 0) {
    std::printf("PASS test_rpc_snapshot_tests\n");
    return 0;
  }
  std::printf("FAILED %d checks\n", g_failures);
  return 1;
}
