#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>

#include "character/evil_ryu_moves.h"
#include "character/fighter_identity.h"
#include "game_files.h"
#include "guest_memory.h"
#include "localization/active_language.h"
#include "localization/game_text.h"
#include "localization/ui_text.h"
#include "netplay/fight_snapshot.h"

namespace rex::ui {
class ImGuiDrawer;
class ImmediateDrawer;
}  // namespace rex::ui

namespace ssf2t {

inline constexpr char kMoveOverlayKey[] = "F5";

// What a fighter is doing, read from its fighter. The offsets are the same in both game images.
struct FighterAction {
  int character = -1;
  uint8_t state = 0;
  uint8_t step = 0;
  uint8_t move = 0;
  uint8_t button = 0;
  uint8_t strength = 0;
  uint8_t stance = 0;
  uint8_t airborne = 0;
  uint16_t projectile = 0;
  character::HostMoveKind host_move = character::HostMoveKind::kNone;
};

inline constexpr uint32_t kActionStateOffset = 0x03;
inline constexpr uint32_t kActionStepOffset = 0x04;
inline constexpr uint32_t kActionButtonOffset = 0x186;
inline constexpr uint32_t kActionStrengthOffset = 0x187;
inline constexpr uint32_t kActionStanceOffset = 0x188;
inline constexpr uint32_t kActionAirborneOffset = 0x181;
inline constexpr uint32_t kActionProjectileOffset = 0x1D4;

inline constexpr uint8_t kStateCrouch = 2;
inline constexpr uint8_t kStateJump = 4;
inline constexpr uint8_t kStateBlock = 8;
inline constexpr uint8_t kStateNormal = 10;
inline constexpr uint8_t kStateSpecial = 12;
inline constexpr uint8_t kStateHit = 14;
inline constexpr uint8_t kJumpAttackStep = 6;
inline constexpr uint8_t kHitStunStep = 2;
inline constexpr uint8_t kKickButton = 2;
inline constexpr uint8_t kCrouchStance = 2;
inline constexpr uint8_t kAirStance = 4;
inline constexpr uint8_t kFireballStep = 4;
inline constexpr uint8_t kSpecialFollowUpStep = 6;
inline constexpr uint8_t kRekkaThirdStep = 8;

// Each character keeps its special-move id (even, so the index is id / 2) at its own fighter byte. The names are the
// game's own move list text (CMD_* in the string table), checked in the game per id. Evil Ryu and Violent Ken run on
// Ryu's and Ken's fighters, and their own moves are named by HostMoveName.
struct CharacterSpecials {
  uint32_t offset = 0;
  std::array<std::string_view, 8> names;
};
inline constexpr std::array<CharacterSpecials, online::kCharacterCount> kSpecials = {{
    {0x88, {"Hadoken", "Hurricane Kick", "Shoryuken", "Red Hadoken", "Super"}},  // Ryu
    {0x80, {"Torpedo", "Hundred Hand Slap", "Flying Butt", "Super", "Ochio Throw"}},  // E. Honda
    {0x86, {"Horizontal Roll", "Electricity", "Vertical Roll", "Rainbow Roll", "Super", "Forward Hop", "Back Hop"}},  // Blanka
    {0x8B, {"Sonic Boom", "Flash Kick", "Super"}},  // Guile
    {0x88, {"Hadoken", "Hurricane Kick", "Shoryuken", "Super", "Special Kick 2", "Special Kick 1", "Special Kick 3"}},  // Ken
    {0x86, {"Spinning Bird Kick", "Lightning Legs", "Kikoken", "Up Kick", "Super"}},  // Chun-Li
    {0x96, {"Slow Lariat", "Spinning Piledrive", "Running Grab", "Fast Lariat", "Super", "Green Hand"}},  // Zangief
    {0x92, {"Yoga Fire", "Yoga Flame", "Teleport", "Super", "Upward Yoga Flame"}},  // Dhalsim
    {0x98, {"Psycho Crusher", "Scissor Kicks", "Head Stomp", "Devil's Reverse", "Super"}},  // M. Bison
    {0x98, {"High Tiger", "Tiger Uppercut", "Low Tiger", "Tiger Knee", "Super"}},  // Sagat
    {0x87, {"Straight Rush", "Dashing Upper", "Turn Around Punch", "Buffalo Headbutt", "Super", "Low Rush",
            "Alt Dashing Upper"}},  // Balrog
    {0x94, {"Roll", "Off-the-Wall", "Double Backflip", "Off the Wall Rocket", "Single Backflip", "Super",
            "Flip Kick"}},  // Vega
    {0x90, {"Thrust Kick", "Cannon Drill", "Spinning Backfist", "Super", "Hooligan Throw"}},  // Cammy
    {0x8B, {"Hawk Uppercut", "Hawk Dive", "Storm Hammer", "Super"}},  // T.Hawk
    {0x98, {"Rekka Punch", "Flame Kick", "Super", "Flying Kicks"}},  // Fei Long
    {0x90, {"Dread Kick", "Machine Gun Upper", "Max Out", "Up Kick", "Super"}},  // Dee Jay
    {0x88, {"Hadoken", "Hurricane Kick", "Shoryuken", "Red Hadoken", "Teleport", "Super"}},  // Akuma
}};

inline std::string_view SpecialName(int character, uint8_t move) {
  if (character < 0 || size_t(character) >= kSpecials.size() || move % 2 != 0) return {};
  const auto& names = kSpecials[size_t(character)].names;
  return move / 2 < names.size() ? names[move / 2] : std::string_view{};
}

// The game's name for a special the id alone doesn't tell apart, checked in the game per character.
inline std::string_view SpecialVariantName(const FighterAction& a) {
  switch (a.character) {
    case character::kRyuGuestCharacter:  // A fake Hadoken throws no fireball.
      if (a.move == 0 && a.step >= kFireballStep && a.projectile == 0) return "Fake Hadoken";
      break;
    case character::kKenGuestCharacter:  // The overhead follows any of the three Special Kicks.
      if (a.move >= 8 && a.move <= 12 && a.step == kSpecialFollowUpStep) return "Overhead Kick";
      break;
    case 14:  // Fei Long: each Rekka hit is its own step.
      if (a.move != 0) break;
      if (a.step == kRekkaThirdStep) return "Rekka Punch 3";
      if (a.step == kSpecialFollowUpStep) return "Rekka Punch 2";
      return "Rekka Punch 1";
    case character::kAkumaGuestCharacter:
      if (a.move == 0 && a.airborne != 0) return "Air Fireball";
      break;
  }
  return SpecialName(a.character, a.move);
}

// Evil Ryu's and Violent Ken's own moves, which the host runs on Ryu's and Ken's fighters. Not checked in the game:
// their assets aren't on the test machine.
inline std::string_view HostMoveName(character::HostMoveKind kind) {
  switch (kind) {
    case character::HostMoveKind::kTeleport:
      return "Ashura Senku";
    case character::HostMoveKind::kRagingDemon:
      return "Shun Goku Satsu";
    case character::HostMoveKind::kSenpuKyaku:
      return "Senpu Kyaku";
    case character::HostMoveKind::kRasetsu:
      return "Rasetsukyaku";
    case character::HostMoveKind::kInazuma:
      return "Inazuma Kick";
    case character::HostMoveKind::kShinbu:
      return "Shinbu Messatsu";
    case character::HostMoveKind::kNone:
      break;
  }
  return {};
}

// "HP", "MK": the attack button by strength (0, 2, 4) and punch or kick.
inline std::string AttackButton(uint8_t button, uint8_t strength) {
  const char level = strength >= 4 ? 'H' : strength >= 2 ? 'M' : 'L';
  return std::string{level, button == kKickButton ? 'K' : 'P'};
}

// `english` in the active language. Move names use the game's own translated move list (its CMD_* rows, matched by the
// CRC-32 of the English name); the overlay's other words use the UI text table.
inline std::string ShownText(const std::string& english) {
  if (!localization::PortugueseBrazilSelected()) return english;
  static const auto move_names = [] {
    std::unordered_map<uint32_t, std::string> names;
    for (const localization::GameTextRow& row : localization::PortugueseBrazilGameText().rows) {
      if (row.id.starts_with("CMD_") && !row.keep_english) names.emplace(row.english_crc, row.text);
    }
    return names;
  }();
  const auto name = move_names.find(localization::Crc32(english));
  return name != move_names.end() ? name->second : Tr(english);
}

// The overlay text for one fighter, in the active language: a named special, the normal's stance and button, or the
// fighter's stance. Empty while the fighter stands, walks or recovers.
inline std::string MoveLabel(const FighterAction& a) {
  if (const std::string_view host = HostMoveName(a.host_move); !host.empty()) return ShownText(std::string(host));
  switch (a.state) {
    case kStateCrouch:
      return ShownText("Crouching");
    case kStateJump:
      return a.step == kJumpAttackStep ? ShownText("Jumping") + " " + AttackButton(a.button, a.strength)
                                       : ShownText("Jumping");
    case kStateBlock:
      return ShownText("Blocking");
    case kStateNormal:
      if (a.character == 7 && a.stance == kAirStance) {  // Dhalsim's drills
        return ShownText(a.button == kKickButton ? "Drill" : "Head-First Drill");
      }
      return ShownText(a.stance == kCrouchStance ? "Crouching" : "Standing") + " " + AttackButton(a.button, a.strength);
    case kStateSpecial: {
      const std::string_view name = SpecialVariantName(a);
      return ShownText(name.empty() ? "Special" : std::string(name));
    }
    case kStateHit:
      return ShownText(a.step == kHitStunStep ? "Hit" : "Knocked down");
    default:
      return {};
  }
}

template <typename Memory>
FighterAction ReadFighterAction(const Memory& memory, uint32_t fighter) {
  FighterAction a;
  a.character = netplay::FighterCharacter(memory, fighter);
  a.state = memory.U8(fighter + kActionStateOffset);
  a.step = memory.U8(fighter + kActionStepOffset);
  if (a.character >= 0) a.move = memory.U8(fighter + kSpecials[size_t(a.character)].offset);
  a.button = memory.U8(fighter + kActionButtonOffset);
  a.strength = memory.U8(fighter + kActionStrengthOffset);
  a.stance = memory.U8(fighter + kActionStanceOffset);
  a.airborne = memory.U8(fighter + kActionAirborneOffset);
  a.projectile = memory.U16(fighter + kActionProjectileOffset);
  return a;
}

// Adds the move text under each player name, in the game's own font, and its F5 toggle.
void CreateMoveOverlay(rex::ui::ImGuiDrawer* drawer, rex::ui::ImmediateDrawer* immediate_drawer,
                       const std::filesystem::path& game_dir, GuestVersion guest);

}  // namespace ssf2t
