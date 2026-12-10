// Authoritative conformance tests for src/test_rpc/state_reader.{h,cpp} (W1-state).
// Workers must NOT weaken or delete checks in this file.

#include <bit>
#include <cstdio>
#include <string>
#include <unordered_map>

#include "test_rpc/contracts.h"
#include "test_rpc/state_reader.h"
#include "updater/json.h"

namespace {

using namespace ssf2t::test_rpc;
namespace json = trg::update::json;

int g_failures = 0;

void Check(bool cond, const char* what) {
  if (cond) return;
  std::printf("FAIL: %s\n", what);
  ++g_failures;
}

// Sparse big-endian fake guest memory.
class FakeMemory {
 public:
  void SetU8(uint32_t addr, uint8_t v) { bytes_[addr] = v; }
  void SetU16(uint32_t addr, uint16_t v) {
    SetU8(addr, uint8_t(v >> 8));
    SetU8(addr + 1, uint8_t(v & 0xFF));
  }
  void SetU32(uint32_t addr, uint32_t v) {
    SetU8(addr, uint8_t((v >> 24) & 0xFF));
    SetU8(addr + 1, uint8_t((v >> 16) & 0xFF));
    SetU8(addr + 2, uint8_t((v >> 8) & 0xFF));
    SetU8(addr + 3, uint8_t(v & 0xFF));
  }

  uint8_t U8(uint32_t addr) const {
    auto it = bytes_.find(addr);
    return it == bytes_.end() ? 0 : it->second;
  }
  uint16_t U16(uint32_t addr) const { return uint16_t((uint16_t(U8(addr)) << 8) | U8(addr + 1)); }
  uint32_t U32(uint32_t addr) const {
    return (uint32_t(U8(addr)) << 24) | (uint32_t(U8(addr + 1)) << 16) | (uint32_t(U8(addr + 2)) << 8) | U8(addr + 3);
  }

 private:
  std::unordered_map<uint32_t, uint8_t> bytes_;
};

void TestScreenClassification() {
  Check(ClassifyScreen(true, 0, 0x8223DEA8, false, 0, 0, false, false) == ScreenKind::kLauncher,
        "launcher open -> kLauncher");
  Check(ClassifyScreen(false, 0x82100000, 0x8223DEA8, false, 0, 0, false, false) == ScreenKind::kMenu,
        "outside fight loop -> kMenu");
  Check(ClassifyScreen(false, 0x8223DEA8, 0x8223DEA8, true, 4, 4, false, false) == ScreenKind::kVsScreen,
        "match_step 4 -> kVsScreen");
  Check(ClassifyScreen(false, 0x8223DEA8, 0x8223DEA8, true, 4, 10, true, false) == ScreenKind::kFightActive,
        "game_mode 4 + match_step 10 + fight_active -> kFightActive");
  Check(ClassifyScreen(false, 0x8223DEA8, 0x8223DEA8, true, 4, 10, true, true) == ScreenKind::kMatchOver,
        "match_over_flag -> kMatchOver");
  Check(ClassifyScreen(false, 0x8223DEA8, 0x8223DEA8, true, 4, 18, false, false) == ScreenKind::kMatchOver,
        "match_step 18 -> kMatchOver");
}

template <typename Traits>
void TestActiveFightRead(const char* tag) {
  using N = typename Traits::Netplay;
  using F = typename Traits::Fight;

  FakeMemory mem;
  constexpr uint32_t kWork = 0x83500000;
  constexpr uint32_t kBlock = 0x83600000;
  constexpr uint32_t kP1 = kBlock + ssf2t::netplay::kFighterOffsets[0];
  constexpr uint32_t kP2 = kBlock + ssf2t::netplay::kFighterOffsets[1];

  mem.SetU32(N::kStateFunction, N::kFightLoop);
  mem.SetU32(N::kFrameCounter, 420);
  mem.SetU8(N::kGameMode, 1);
  mem.SetU8(F::kFightActiveFlag, 1);
  mem.SetU32(F::kFightCameraX, std::bit_cast<uint32_t>(128.5f));
  mem.SetU32(N::kFightWork, kWork);
  mem.SetU16(kWork + 0, 2);
  mem.SetU16(kWork + 4, 4);
  mem.SetU16(kWork + 8, 10);
  mem.SetU16(kWork + ssf2t::netplay::kWinsToBeatOffset, 2);
  mem.SetU8(kWork + ssf2t::netplay::kMatchOverFlagOffset, 0);
  mem.SetU32(N::kFighterBlockPointer, kBlock);

  // P1: Ryu doing Hadoken with active projectile, 1 round win
  mem.SetU8(kP1, 1);
  mem.SetU8(kP1 + ssf2t::netplay::kCharacterOffset, 0);        // Ryu
  mem.SetU8(kP1 + ssf2t::netplay::kHiddenCharacterOffset, 0);
  mem.SetU8(kP1 + ssf2t::netplay::kRoundWinsOffset, 1);
  mem.SetU8(kP1 + 0x03, ssf2t::kStateSpecial);
  mem.SetU8(kP1 + 0x04, 4);
  mem.SetU8(kP1 + 0x88, 0);  // Ryu special 0 = Hadoken
  mem.SetU16(kP1 + 0x1D4, 1);
  mem.SetU8(kP1 + kFacingOffset, 0);  // crossed up: P1 faces left

  // P2: Akuma (hidden flag = 1) doing Air Fireball
  mem.SetU8(kP2, 1);
  mem.SetU8(kP2 + ssf2t::netplay::kCharacterOffset, 0);
  mem.SetU8(kP2 + ssf2t::netplay::kHiddenCharacterOffset, 1);
  mem.SetU8(kP2 + ssf2t::netplay::kRoundWinsOffset, 0);
  mem.SetU8(kP2 + 0x03, ssf2t::kStateSpecial);
  mem.SetU8(kP2 + 0x04, 2);
  mem.SetU8(kP2 + 0x88, 0);   // Akuma special 0
  mem.SetU8(kP2 + 0x181, 1);  // airborne
  mem.SetU8(kP2 + kFacingOffset, 1);  // and P2 faces right

  HostStateContext host;
  host.paused = false;
  host.overlays.move_overlay_enabled = true;
  host.netplay.role = "off";

  const GameStateSnapshot snap = ReadGameState<Traits>(mem, host);
  Check(snap.guest == Traits::kKind, tag);
  Check(snap.screen == ScreenKind::kFightActive, "active fight screen");
  Check(snap.frame == 420 && snap.wins_to_beat == 2, "frame and wins_to_beat");
  Check(snap.camera_x > 128.0f && snap.camera_x < 129.0f, "camera_x decoded");

  Check(snap.fighters[0].character_id == 0 && snap.fighters[0].character_name == "Ryu", "P1 Ryu");
  Check(snap.fighters[0].round_wins == 1, "P1 1 win");
  Check(snap.fighters[0].move_label == "Hadoken", "P1 Hadoken move label");

  Check(snap.fighters[1].character_id == ssf2t::online::kAkumaCharacter &&
            snap.fighters[1].character_name == "Akuma",
        "P2 Akuma via hidden flag");
  Check(snap.fighters[1].airborne && snap.fighters[1].move_label == "Air Fireball", "P2 Air Fireball");
  Check(!snap.fighters[0].facing_right && snap.fighters[1].facing_right, "facing read from the fighters, not the side");

  // The Ultra fighter identity and host-run moves come from the host, as in move_overlay.cpp.
  HostStateContext ultra = host;
  ultra.ultra_fighters_enabled = true;
  ultra.requested_identity[0] = ssf2t::character::FighterIdentity::kEvilRyu;
  ultra.host_move[0] = ssf2t::character::HostMoveKind::kTeleport;
  const GameStateSnapshot evil = ReadGameState<Traits>(mem, ultra);
  Check(evil.fighters[0].character_id == ssf2t::online::kEvilRyuCharacter, "P1 Evil Ryu when requested and enabled");
  Check(evil.fighters[0].move_label == "Ashura Senku", "P1 host move label");

  HostStateContext fake = host;
  fake.fake_hadoken[0] = true;
  Check(ReadGameState<Traits>(mem, fake).fighters[0].move_label == "Fake Hadoken", "P1 Fake Hadoken move label");

  // Outside the fight loop the fight work and fighter block are a previous fight's leftovers and are not read.
  mem.SetU32(N::kStateFunction, N::kFightLoop + 4);
  const GameStateSnapshot menu = ReadGameState<Traits>(mem, host);
  Check(menu.screen == ScreenKind::kMenu && menu.fighters[0].character_id == -1, "no fighters outside the fight loop");
  Check(menu.match_step == 0 && menu.game_mode == 0 && menu.wins_to_beat == 0, "no fight work outside the fight loop");

  // Serialize and verify JSON structure
  const std::string encoded = SerializeGameStateJson(snap);
  const auto parsed = json::Parse(encoded);
  Check(parsed.has_value() && parsed->IsObject(), "SerializeGameStateJson produces valid JSON");
  if (parsed && parsed->IsObject()) {
    Check(parsed->Find("screen") && parsed->Find("screen")->AsString() == "fight_active", "json screen");
    Check(parsed->Find("frame") && parsed->Find("frame")->AsInt64() == 420, "json frame");
    const auto* fighters = parsed->Find("fighters");
    Check(fighters && fighters->IsArray() && fighters->AsArray().size() == 2, "json fighters[2]");
    if (fighters && fighters->IsArray() && fighters->AsArray().size() == 2) {
      Check(fighters->At(0)->Find("move_label")->AsString() == "Hadoken", "json p1 move_label");
      Check(fighters->At(1)->Find("character_name")->AsString() == "Akuma", "json p2 character_name");
    }
  }
}

void TestNullPointersSafe() {
  FakeMemory empty_mem;
  HostStateContext host;
  const auto snap = ReadGameState<Base013StateTraits>(empty_mem, host);
  Check(snap.screen == ScreenKind::kMenu, "zeroed memory safely reads as kMenu without crashing");
  Check(snap.fighters[0].character_id == -1 && snap.fighters[1].character_id == -1, "uninitialized fighters invalid");
}

}  // namespace

int main() {
  TestScreenClassification();
  TestActiveFightRead<Base013StateTraits>("Base013");
  TestActiveFightRead<TitleUpdate023StateTraits>("TU023");
  TestNullPointersSafe();
  if (g_failures == 0) {
    std::printf("PASS test_rpc_state_tests\n");
    return 0;
  }
  std::printf("FAILED %d checks\n", g_failures);
  return 1;
}
