#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "online/protocol.h"

namespace ssf2t::test_rpc {

inline constexpr int kProtocolVersion = 1;
inline constexpr size_t kMaxNdjsonLineBytes = 1024 * 1024;  // 1 MiB safety cap

// Standard JSON-RPC 2.0 + app error codes.
namespace ErrorCode {
inline constexpr int kParseError = -32700;
inline constexpr int kInvalidRequest = -32600;
inline constexpr int kMethodNotFound = -32601;
inline constexpr int kInvalidParams = -32602;
inline constexpr int kInternalError = -32603;
inline constexpr int kUnauthorized = -32001;
inline constexpr int kTimeout = -32002;
inline constexpr int kNotAvailable = -32003;
inline constexpr int kSnapshotError = -32004;
inline constexpr int kOutOfBounds = -32005;
}  // namespace ErrorCode

enum class GuestImageKind : uint8_t {
  kUnknown = 0,
  kBase013 = 1,
  kTitleUpdate023 = 2,
};

inline constexpr const char* GuestImageName(GuestImageKind kind) {
  switch (kind) {
    case GuestImageKind::kBase013: return online::kGuestBase013;
    case GuestImageKind::kTitleUpdate023: return online::kGuestTu023;
    case GuestImageKind::kUnknown: break;
  }
  return "unknown";
}

// One shared error-out helper: writes `message` into `error` when the caller supplied one.
inline void SetError(std::string* error, std::string_view message) {
  if (error != nullptr) {
    *error = std::string(message);
  }
}

enum class ScreenKind : uint8_t {
  kUnknown = 0,
  kLauncher = 1,
  kMenu = 2,
  kCharacterSelect = 3,
  kVsScreen = 4,
  kFightIntro = 5,
  kFightActive = 6,
  kRoundOver = 7,
  kMatchOver = 8,
};

inline constexpr const char* ScreenKindName(ScreenKind screen) {
  switch (screen) {
    case ScreenKind::kLauncher: return "launcher";
    case ScreenKind::kMenu: return "menu";
    case ScreenKind::kCharacterSelect: return "char_select";
    case ScreenKind::kVsScreen: return "vs";
    case ScreenKind::kFightIntro: return "fight_intro";
    case ScreenKind::kFightActive: return "fight_active";
    case ScreenKind::kRoundOver: return "round_over";
    case ScreenKind::kMatchOver: return "match_over";
    case ScreenKind::kUnknown: break;
  }
  return "unknown";
}

// Guest input word bits: the directions are the CPS pad order the game reads (character/akuma_navigation.cpp,
// MirrorDirections in character/evil_ryu_moves.h). The kicks follow the punches here (checked live); the game moves
// them to 0x100, 0x200 and 0x400 in the fighter's own input history, where kAllKicks in evil_ryu_moves.h reads them.
inline constexpr uint16_t kDirRight = 0x0001;
inline constexpr uint16_t kDirLeft = 0x0002;
inline constexpr uint16_t kDirDown = 0x0004;
inline constexpr uint16_t kDirUp = 0x0008;
inline constexpr uint16_t kBtnLP = 0x0010;
inline constexpr uint16_t kBtnMP = 0x0020;
inline constexpr uint16_t kBtnHP = 0x0040;
inline constexpr uint16_t kBtnLK = 0x0080;
inline constexpr uint16_t kBtnMK = 0x0100;
inline constexpr uint16_t kBtnHK = 0x0200;
inline constexpr uint16_t kBtnStart = 0x8000;  // the pad poll sets it for Start and the input decode tests it

struct FighterState {
  int character_id = -1;
  std::string character_name;
  std::string identity_name;  // "ryu", "evil_ryu", "ken", "violent_ken", "guest"
  int round_wins = 0;
  uint8_t action_state = 0;
  uint8_t action_step = 0;
  uint8_t move_id = 0;
  uint8_t button = 0;
  uint8_t strength = 0;
  uint8_t stance = 0;
  bool airborne = false;
  uint16_t projectile = 0;
  std::string move_label;
  bool facing_right = true;  // default P1=true, P2=false unless overridden
  std::optional<int32_t> health;
  std::optional<int32_t> super_meter;
  std::optional<int32_t> pos_x;
  std::optional<int32_t> pos_y;
};

struct OverlayState {
  bool launcher_open = false;
  bool modal_open = false;
  bool achievements_open = false;
  bool move_overlay_enabled = false;
  bool ping_display_enabled = false;
  bool frame_counter_enabled = false;
  bool infinite_time_active = false;
};

struct NetplayState {
  bool active = false;
  std::string role;  // "off", "host", "join", "online"
  int ping_ms = -1;
  uint32_t rollback_frames = 0;
};

struct GameStateSnapshot {
  GuestImageKind guest = GuestImageKind::kUnknown;
  ScreenKind screen = ScreenKind::kUnknown;
  uint32_t frame = 0;
  bool paused = false;
  bool fight_active = false;
  uint32_t state_function = 0;
  uint16_t main_mode = 0;
  uint16_t game_mode = 0;
  uint16_t match_step = 0;
  uint8_t global_game_mode = 0;
  bool match_over_flag = false;
  int wins_to_beat = 0;
  float camera_x = 0.0f;
  std::array<FighterState, 2> fighters{};
  OverlayState overlays{};
  NetplayState netplay{};
};

struct InputHoldStep {
  uint16_t word = 0;
  uint32_t frames = 1;
};

struct EventRecord {
  uint64_t seq = 0;
  uint32_t frame = 0;
  std::string type;    // "screen_changed", "move_started", "round_won", "match_over", "custom"
  int side = -1;       // 0 for P1, 1 for P2, -1 if global
  std::string detail;  // e.g. move label or screen name
  std::string previous;
};

struct WaitPredicate {
  std::optional<ScreenKind> screen;
  std::optional<bool> fight_active;
  std::optional<bool> modal_open;
  std::optional<uint32_t> min_frame;
  std::optional<int> fighter_side;          // 0 or 1
  std::optional<std::string> move_label;    // exact match on fighters[side].move_label
  std::optional<int> min_round_wins;        // fighters[side].round_wins >= value
};

struct CropRect {
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t width = 0;
  uint32_t height = 0;
};

struct FrameImage {
  uint32_t width = 0;
  uint32_t height = 0;
  bool bgra = false;               // false = RGBA8, true = BGRA8
  std::vector<uint8_t> pixels;     // width * height * 4
};

struct BuildInfo {
  std::string product = "Super Street Fighter II Turbo HD Remix";
  std::string version;
  std::string build_config;
  GuestImageKind guest = GuestImageKind::kUnknown;
  uint32_t pid = 0;
  uint64_t uptime_ms = 0;
};

struct SnapshotHeader {
  uint32_t magic = 0x53534E50;  // "SSNP"
  uint16_t format_version = 1;
  uint8_t guest = 0;            // GuestImageKind
  uint8_t reserved = 0;
  uint32_t checksum = 0;
  uint32_t payload_bytes = 0;
};

// Abstract bridge decoupling the RPC dispatcher from the live ReXGlue/game runtime.
// Production implements GameRuntimeBridge; unit/integration tests implement FakeRuntimeBridge.
class IRuntimeBridge {
 public:
  virtual ~IRuntimeBridge() = default;

  virtual BuildInfo GetBuildInfo() = 0;
  virtual GameStateSnapshot ReadState() = 0;

  virtual void SetPaused(bool paused) = 0;
  // Steps a paused fight `count` frames and returns how many it stepped (0 when not paused or no fight is running).
  virtual uint32_t StepFrames(uint32_t count, GameStateSnapshot* out_state) = 0;

  virtual bool QueueFightInputs(int side, const std::vector<InputHoldStep>& steps, bool replace) = 0;
  virtual void ClearFightInputs(int side) = 0;  // side < 0 clears both
  virtual size_t PendingFightInputFrames(int side) = 0;

  virtual std::optional<std::string> GetCvar(std::string_view name) = 0;
  virtual bool SetCvar(std::string_view name, std::string_view value, std::string* error) = 0;
  virtual std::vector<std::pair<std::string, std::string>> ListCvars(std::string_view prefix) = 0;

  virtual bool ReadGuestMemory(uint32_t guest_address, uint32_t length, std::vector<uint8_t>& out,
                               std::string* error) = 0;

  virtual bool CaptureLiveSnapshot(std::vector<uint8_t>& blob, uint32_t* checksum, std::string* error) = 0;
  virtual bool RestoreLiveSnapshot(const std::shared_ptr<const std::vector<uint8_t>>& blob, std::string* error) = 0;
  virtual std::optional<uint32_t> ComputeFightChecksum() = 0;

  virtual bool CaptureFrame(FrameImage& out, std::string* error) = 0;
  virtual std::vector<std::string> GetRecentLogs(size_t max_lines) = 0;

  virtual void RequestQuit() = 0;
};

}  // namespace ssf2t::test_rpc
