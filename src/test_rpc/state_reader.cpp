#include "test_rpc/state_reader.h"

#include "test_rpc/json_writer.h"

namespace ssf2t::test_rpc {
namespace {

// ---------------------------------------------------------------------------
// JSON serialization helpers
// ---------------------------------------------------------------------------

void WriteOptionalInt(JsonWriter& writer, std::string_view key, const std::optional<int32_t>& value) {
  writer.Key(key);
  if (value) {
    writer.Int(*value);
  } else {
    writer.Null();
  }
}

void WriteFighterJson(JsonWriter& writer, const FighterState& fighter) {
  writer.BeginObject();
  writer.Key("character_id");
  writer.Int(fighter.character_id);
  writer.Key("character_name");
  writer.String(fighter.character_name);
  writer.Key("identity_name");
  writer.String(fighter.identity_name);
  writer.Key("round_wins");
  writer.Int(fighter.round_wins);
  writer.Key("action_state");
  writer.Uint(fighter.action_state);
  writer.Key("action_step");
  writer.Uint(fighter.action_step);
  writer.Key("move_id");
  writer.Uint(fighter.move_id);
  writer.Key("button");
  writer.Uint(fighter.button);
  writer.Key("strength");
  writer.Uint(fighter.strength);
  writer.Key("stance");
  writer.Uint(fighter.stance);
  writer.Key("airborne");
  writer.Bool(fighter.airborne);
  writer.Key("projectile");
  writer.Uint(fighter.projectile);
  writer.Key("move_label");
  writer.String(fighter.move_label);
  writer.Key("facing_right");
  writer.Bool(fighter.facing_right);
  WriteOptionalInt(writer, "health", fighter.health);
  WriteOptionalInt(writer, "super_meter", fighter.super_meter);
  WriteOptionalInt(writer, "pos_x", fighter.pos_x);
  WriteOptionalInt(writer, "pos_y", fighter.pos_y);
  writer.EndObject();
}

void WriteOverlaysJson(JsonWriter& writer, const OverlayState& overlays) {
  writer.BeginObject();
  writer.Key("launcher_open");
  writer.Bool(overlays.launcher_open);
  writer.Key("modal_open");
  writer.Bool(overlays.modal_open);
  writer.Key("achievements_open");
  writer.Bool(overlays.achievements_open);
  writer.Key("move_overlay_enabled");
  writer.Bool(overlays.move_overlay_enabled);
  writer.Key("ping_display_enabled");
  writer.Bool(overlays.ping_display_enabled);
  writer.Key("frame_counter_enabled");
  writer.Bool(overlays.frame_counter_enabled);
  writer.Key("infinite_time_active");
  writer.Bool(overlays.infinite_time_active);
  writer.EndObject();
}

void WriteNetplayJson(JsonWriter& writer, const NetplayState& netplay) {
  writer.BeginObject();
  writer.Key("active");
  writer.Bool(netplay.active);
  writer.Key("role");
  writer.String(netplay.role);
  writer.Key("ping_ms");
  writer.Int(netplay.ping_ms);
  writer.Key("rollback_frames");
  writer.Uint(netplay.rollback_frames);
  writer.EndObject();
}

}  // namespace

// ---------------------------------------------------------------------------
// ClassifyScreen
// ---------------------------------------------------------------------------

ScreenKind ClassifyScreen(bool launcher_open, uint32_t state_function, uint32_t fight_loop_addr,
                          bool fight_work_valid, uint16_t game_mode, uint16_t match_step, bool fight_active_flag,
                          bool match_over_flag) {
  if (launcher_open) {
    return ScreenKind::kLauncher;
  }
  if (state_function != fight_loop_addr || !fight_work_valid) {
    return ScreenKind::kMenu;
  }
  if (match_over_flag || match_step == kMatchStepVictory) {
    return ScreenKind::kMatchOver;
  }
  if (game_mode == kGameModeMatch) {
    if (match_step == kMatchStepVersus) {
      return ScreenKind::kVsScreen;
    }
    if (match_step == 10) {
      return fight_active_flag ? ScreenKind::kFightActive : ScreenKind::kFightIntro;
    }
    if (match_step > 10 && match_step < kMatchStepVictory) {
      return ScreenKind::kRoundOver;
    }
    if (match_step < kMatchStepVersus) {
      return ScreenKind::kCharacterSelect;
    }
    return ScreenKind::kFightIntro;
  }
  // In the fight loop but not a match (e.g. character select).
  return ScreenKind::kCharacterSelect;
}

// ---------------------------------------------------------------------------
// ReadFighterStateFromRaw
// ---------------------------------------------------------------------------

FighterState ReadFighterStateFromRaw(int side, int guest_character, bool hidden_flag, bool fighter_started,
                                     int round_wins, uint8_t action_state, uint8_t action_step, uint8_t move_id,
                                     uint8_t button, uint8_t strength, uint8_t stance, uint8_t airborne,
                                     uint16_t projectile, bool facing_right, const HostStateContext& host) {
  FighterState out;
  out.round_wins = round_wins;
  out.action_state = action_state;
  out.action_step = action_step;
  out.move_id = move_id;
  out.button = button;
  out.strength = strength;
  out.stance = stance;
  out.airborne = airborne != 0;
  out.projectile = projectile;

  const int resolved_guest = ResolveGuestCharacter(guest_character, hidden_flag);

  const character::FighterIdentity identity =
      character::StartedFighterIdentity(fighter_started, guest_character, hidden_flag, host.ultra_fighters_enabled,
                                        host.requested_identity[size_t(side)]);

  int character_id = resolved_guest;
  if (identity == character::FighterIdentity::kEvilRyu) {
    character_id = online::kEvilRyuCharacter;
  } else if (identity == character::FighterIdentity::kViolentKen) {
    character_id = online::kViolentKenCharacter;
  }
  out.character_id = character_id;

  const char* name = online::CharacterName(character_id);
  out.character_name = name != nullptr ? name : "";
  out.identity_name = character::IdentityName(identity);

  out.facing_right = facing_right;

  FighterAction a;
  a.character = resolved_guest;
  a.state = action_state;
  a.step = action_step;
  a.move = move_id;
  a.button = button;
  a.strength = strength;
  a.stance = stance;
  a.airborne = airborne;
  a.fake_hadoken = host.fake_hadoken[size_t(side)];
  a.host_move = host.host_move[size_t(side)];

  if (resolved_guest >= 0 || a.host_move != character::HostMoveKind::kNone) {
    out.move_label = MoveLabel(a);
  }
  return out;
}

// ---------------------------------------------------------------------------
// SerializeGameStateJson
// ---------------------------------------------------------------------------

std::string SerializeGameStateJson(const GameStateSnapshot& state) {
  JsonWriter writer;
  writer.BeginObject();

  writer.Key("guest");
  writer.String(GuestImageName(state.guest));
  writer.Key("screen");
  writer.String(ScreenKindName(state.screen));
  writer.Key("frame");
  writer.Uint(state.frame);
  writer.Key("paused");
  writer.Bool(state.paused);
  writer.Key("fight_active");
  writer.Bool(state.fight_active);
  writer.Key("state_function");
  writer.Uint(state.state_function);
  writer.Key("main_mode");
  writer.Uint(state.main_mode);
  writer.Key("game_mode");
  writer.Uint(state.game_mode);
  writer.Key("match_step");
  writer.Uint(state.match_step);
  writer.Key("global_game_mode");
  writer.Uint(state.global_game_mode);
  writer.Key("match_over_flag");
  writer.Bool(state.match_over_flag);
  writer.Key("wins_to_beat");
  writer.Int(state.wins_to_beat);
  writer.Key("camera_x");
  writer.Double(state.camera_x);

  writer.Key("fighters");
  writer.BeginArray();
  for (const FighterState& fighter : state.fighters) {
    WriteFighterJson(writer, fighter);
  }
  writer.EndArray();

  writer.Key("overlays");
  WriteOverlaysJson(writer, state.overlays);

  writer.Key("netplay");
  WriteNetplayJson(writer, state.netplay);

  writer.EndObject();
  return writer.Take();
}

}  // namespace ssf2t::test_rpc