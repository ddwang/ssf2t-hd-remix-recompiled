#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <string>

#include "character/evil_ryu_moves.h"
#include "character/fighter_identity.h"
#include "fight_area.h"
#include "guest_memory.h"
#include "move_overlay.h"
#include "netplay/fight_snapshot.h"
#include "netplay/guest_netplay.h"
#include "online/fight_telemetry.h"
#include "test_rpc/contracts.h"

namespace ssf2t::test_rpc {

// Host-side context that doesn't live in guest RAM (overlays, pause state, netplay status, and the Ultra fighter
// identity and host-run moves that move_overlay.cpp also reads from the host).
struct HostStateContext {
  bool paused = false;
  OverlayState overlays{};
  NetplayState netplay{};
  bool ultra_fighters_enabled = false;
  std::array<character::FighterIdentity, 2> requested_identity{character::FighterIdentity::kGuest,
                                                               character::FighterIdentity::kGuest};
  std::array<character::HostMoveKind, 2> host_move{character::HostMoveKind::kNone, character::HostMoveKind::kNone};
  std::array<bool, 2> fake_hadoken{};
};

// The fighter's facing byte: nonzero while it faces right (ultra_moves_hook.cpp kFacing).
inline constexpr uint32_t kFacingOffset = 0x12;

// Trait bundles pairing netplay + fight addresses for each guest image.
struct Base013StateTraits {
  using Netplay = netplay::Base013Netplay;
  using Fight = Base013Fight;
  static constexpr GuestImageKind kKind = GuestImageKind::kBase013;
};

struct TitleUpdate023StateTraits {
  using Netplay = netplay::TitleUpdate023Netplay;
  using Fight = TitleUpdate023Fight;
  static constexpr GuestImageKind kKind = GuestImageKind::kTitleUpdate023;
};

// Resolves the guest roster character id (Akuma when hidden flag is set, else guest_character if in range, else -1).
inline constexpr int ResolveGuestCharacter(int guest_character, bool hidden_flag) {
  if (hidden_flag) return online::kAkumaCharacter;
  if (online::IsGuestCharacter(guest_character)) return guest_character;
  return -1;
}

// Pure screen classification logic from host/guest state words.
ScreenKind ClassifyScreen(bool launcher_open, uint32_t state_function, uint32_t fight_loop_addr,
                          bool fight_work_valid, uint16_t game_mode, uint16_t match_step, bool fight_active_flag,
                          bool match_over_flag);

// Reads one fighter's action/identity/wins from guest memory.
FighterState ReadFighterStateFromRaw(int side, int guest_character, bool hidden_flag, bool fighter_started,
                                     int round_wins, uint8_t action_state, uint8_t action_step, uint8_t move_id,
                                     uint8_t button, uint8_t strength, uint8_t stance, uint8_t airborne,
                                     uint16_t projectile, bool facing_right, const HostStateContext& host);

// Generic guest memory concept: must provide U8(uint32_t), U16(uint32_t), U32(uint32_t).
template <typename Traits, typename Memory>
GameStateSnapshot ReadGameState(const Memory& mem, const HostStateContext& host) {
  using N = typename Traits::Netplay;
  using F = typename Traits::Fight;

  GameStateSnapshot out;
  out.guest = Traits::kKind;
  out.fighters[1].facing_right = false;  // P2 default; the started-fighter path below overrides both sides
  out.paused = host.paused;
  out.overlays = host.overlays;
  out.netplay = host.netplay;

  if (host.overlays.launcher_open) {
    out.screen = ScreenKind::kLauncher;
    return out;
  }

  out.state_function = mem.U32(N::kStateFunction);
  out.frame = mem.U32(N::kFrameCounter);
  out.global_game_mode = mem.U8(N::kGameMode);
  out.fight_active = mem.U8(F::kFightActiveFlag) != 0;

  const uint32_t cam_bits = mem.U32(F::kFightCameraX);
  out.camera_x = std::bit_cast<float>(cam_bits);

  // Outside the fight loop the fight work and fighter block hold the last fight's leftovers, as move_overlay.cpp also
  // assumes.
  const bool in_fight_loop = out.state_function == N::kFightLoop;
  const uint32_t work = in_fight_loop ? mem.U32(N::kFightWork) : 0;
  const bool work_valid = netplay::PlausibleGuestPointer(work);
  if (work_valid) {
    out.main_mode = mem.U16(work + kMainModeOffset);
    out.game_mode = mem.U16(work + kGameModeOffset);
    out.match_step = mem.U16(work + kMatchStepOffset);
    out.wins_to_beat = int(mem.U16(work + netplay::kWinsToBeatOffset) & 0xFF);
    out.match_over_flag = mem.U8(work + netplay::kMatchOverFlagOffset) != 0;
  }

  out.screen = ClassifyScreen(host.overlays.launcher_open, out.state_function, N::kFightLoop, work_valid,
                              out.game_mode, out.match_step, out.fight_active, out.match_over_flag);

  const uint32_t block = in_fight_loop ? mem.U32(N::kFighterBlockPointer) : 0;
  if (netplay::PlausibleGuestPointer(block)) {
    for (int side = 0; side < 2; ++side) {
      const uint32_t fighter = block + netplay::kFighterOffsets[side];
      const bool started = mem.U8(fighter) != 0;
      const int guest_char = int(int8_t(mem.U8(fighter + netplay::kCharacterOffset)));
      const bool hidden = mem.U8(fighter + netplay::kHiddenCharacterOffset) != 0;
      const int wins = int(int8_t(mem.U8(fighter + netplay::kRoundWinsOffset)));
      const uint8_t action_state = mem.U8(fighter + 0x03);
      const uint8_t action_step = mem.U8(fighter + 0x04);
      const uint8_t button = mem.U8(fighter + 0x186);
      const uint8_t strength = mem.U8(fighter + 0x187);
      const uint8_t stance = mem.U8(fighter + 0x188);
      const uint8_t airborne = mem.U8(fighter + 0x181);
      const uint16_t projectile = mem.U16(fighter + 0x1D4);

      const int resolved_guest = ResolveGuestCharacter(guest_char, hidden);
      uint8_t move_id = 0;
      if (resolved_guest >= 0 && size_t(resolved_guest) < kSpecials.size()) {
        move_id = mem.U8(fighter + kSpecials[size_t(resolved_guest)].offset);
      }

      const bool facing_right = started ? mem.U8(fighter + kFacingOffset) != 0 : side == 0;
      out.fighters[size_t(side)] =
          ReadFighterStateFromRaw(side, guest_char, hidden, started, wins < 0 ? 0 : wins, action_state, action_step,
                                  move_id, button, strength, stance, airborne, projectile, facing_right, host);
    }
  }
  return out;
}

// Serializes GameStateSnapshot into a JSON object string.
std::string SerializeGameStateJson(const GameStateSnapshot& state);

}  // namespace ssf2t::test_rpc
