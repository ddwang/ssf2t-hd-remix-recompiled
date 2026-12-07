#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "test_rpc/contracts.h"

namespace ssf2t::test_rpc {

// Parses a list of symbolic input tokens into a single InputWord bitmask.
// Supported tokens (case-insensitive):
//   Absolute directions: "U"/"UP", "D"/"DOWN", "L"/"LEFT", "R"/"RIGHT", "UL", "UR", "DL", "DR"
//   Facing-relative directions: "F"/"FORWARD", "B"/"BACK", "DF", "DB", "UF", "UB"
//   Buttons: "LP", "MP", "HP", "LK", "MK", "HK", "3P", "3K", "START"
//   Neutral: "N"/"NEUTRAL"/"NONE"
// Returns std::nullopt and writes `error` on any unknown token.
std::optional<uint16_t> ParseInputTokens(const std::vector<std::string>& tokens, bool facing_right,
                                         std::string* error = nullptr);

// Compiles a named fighting-game motion macro into frame-accurate InputHoldSteps.
// Supported macro names (case-insensitive):
//   "qcf"          (D, DF, F+btn)
//   "qcb"          (D, DB, B+btn)
//   "dp"           (F, D, DF+btn)
//   "hcf"          (B, DB, D, DF, F+btn)
//   "hcb"          (F, DF, D, DB, B+btn)
//   "360"          (F, DF, D, DB, B, UB, U+btn)
//   "charge_bf"    (hold B for charge_frames, then F+btn)
//   "charge_du"    (hold D for charge_frames, then U+btn)
//   "super_qcf2"   (D, DF, F, N, D, DF, F+btn)
//   "raging_demon" (LP, N, LP, N, F, LK, HP)  -- ignores button arg
//   "ashura_senku" (F, D, DF+3P or B, D, DB+3P depending on button "3P"/"3K"/"back_3P"/"back_3K")
// `button` is e.g. "HP", "LP", "LK", "HK", "3P", "3K" (may be empty for raging_demon).
// `charge_frames` defaults to 45 when 0.
// `step_frames` is how many frames each motion step is held (default 2, minimum 1).
std::optional<std::vector<InputHoldStep>> CompileMotionMacro(std::string_view macro_name, std::string_view button,
                                                             bool facing_right, uint32_t charge_frames = 45,
                                                             uint32_t step_frames = 2, std::string* error = nullptr);

// Per-player deterministic frame-by-frame input queue.
class InputScriptQueue {
 public:
  // Enqueues steps for `side` (0 or 1). If `replace` is true, existing steps for `side` are cleared first.
  // Ignores steps with frames == 0. Returns false if `side` is out of range.
  bool Enqueue(int side, const std::vector<InputHoldStep>& steps, bool replace = false);

  // Clears pending inputs for `side` (0 or 1), or both sides if `side < 0`.
  void Clear(int side = -1);

  // Consumes and returns the next frame's InputWord for `side`, or std::nullopt if the queue is empty.
  std::optional<uint16_t> PopFrame(int side);

  // Returns total remaining frames queued for `side` (0 if out of range).
  size_t RemainingFrames(int side) const;

 private:
  struct SideQueue {
    std::vector<InputHoldStep> steps;
    size_t head_index = 0;
    uint32_t head_remaining = 0;
    size_t total_frames = 0;
  };
  std::array<SideQueue, 2> sides_{};
};

}  // namespace ssf2t::test_rpc
