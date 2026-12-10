#include "test_rpc/input_script.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ssf2t::test_rpc {
namespace {

// ASCII-only case folding; input tokens are ASCII by contract.
std::string AsciiFold(std::string_view text, bool upper) {
  std::string out(text);
  for (char& c : out) {
    if (upper) {
      if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    } else if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return out;
}

constexpr uint16_t Or(uint16_t a, uint16_t b) { return static_cast<uint16_t>(a | b); }

uint16_t ForwardBit(bool facing_right) { return facing_right ? kDirRight : kDirLeft; }
uint16_t BackBit(bool facing_right) { return facing_right ? kDirLeft : kDirRight; }

// Resolves a single uppercase button ("LP".."HK") or group ("3P"/"3K") to its bits.
std::optional<uint16_t> ButtonBitsUpper(std::string_view upper) {
  if (upper == "LP") return kBtnLP;
  if (upper == "MP") return kBtnMP;
  if (upper == "HP") return kBtnHP;
  if (upper == "LK") return kBtnLK;
  if (upper == "MK") return kBtnMK;
  if (upper == "HK") return kBtnHK;
  if (upper == "3P") return Or(Or(kBtnLP, kBtnMP), kBtnHP);
  if (upper == "3K") return Or(Or(kBtnLK, kBtnMK), kBtnHK);
  return std::nullopt;
}

// `upper_token` must already be ASCII-uppercased.
std::optional<uint16_t> DecodeToken(std::string_view upper_token, bool facing_right) {
  const uint16_t fwd = ForwardBit(facing_right);
  const uint16_t back = BackBit(facing_right);

  // Absolute directions.
  if (upper_token == "U" || upper_token == "UP") return kDirUp;
  if (upper_token == "D" || upper_token == "DOWN") return kDirDown;
  if (upper_token == "L" || upper_token == "LEFT") return kDirLeft;
  if (upper_token == "R" || upper_token == "RIGHT") return kDirRight;
  if (upper_token == "UL") return Or(kDirUp, kDirLeft);
  if (upper_token == "UR") return Or(kDirUp, kDirRight);
  if (upper_token == "DL") return Or(kDirDown, kDirLeft);
  if (upper_token == "DR") return Or(kDirDown, kDirRight);

  // Facing-relative directions.
  if (upper_token == "F" || upper_token == "FORWARD") return fwd;
  if (upper_token == "B" || upper_token == "BACK") return back;
  if (upper_token == "DF") return Or(kDirDown, fwd);
  if (upper_token == "DB") return Or(kDirDown, back);
  if (upper_token == "UF") return Or(kDirUp, fwd);
  if (upper_token == "UB") return Or(kDirUp, back);

  // Buttons and groups.
  if (const auto btn = ButtonBitsUpper(upper_token)) return *btn;
  if (upper_token == "START") return kBtnStart;

  // Neutral.
  if (upper_token == "N" || upper_token == "NEUTRAL" || upper_token == "NONE") return uint16_t{0};

  return std::nullopt;
}

std::vector<InputHoldStep> MakeSteps(std::initializer_list<uint16_t> words, uint32_t held_frames) {
  std::vector<InputHoldStep> steps;
  steps.reserve(words.size());
  for (const uint16_t word : words) {
    steps.push_back(InputHoldStep{word, held_frames});
  }
  return steps;
}

}  // namespace

std::optional<uint16_t> ParseInputTokens(const std::vector<std::string>& tokens, bool facing_right,
                                         std::string* error) {
  uint16_t word = 0;
  for (const std::string& token : tokens) {
    const std::optional<uint16_t> decoded = DecodeToken(AsciiFold(token, true), facing_right);
    if (!decoded.has_value()) {
      if (error != nullptr) {
        *error = "unknown input token '" + token + "'";
      }
      return std::nullopt;
    }
    word = Or(word, *decoded);
  }
  return word;
}

std::optional<std::vector<InputHoldStep>> CompileMotionMacro(std::string_view macro_name,
                                                             std::string_view button, bool facing_right,
                                                             uint32_t charge_frames, uint32_t step_frames,
                                                             std::string* error) {
  const std::string macro = AsciiFold(macro_name, false);
  const uint32_t held_frames = std::max<uint32_t>(1, step_frames);
  const uint32_t charge = (charge_frames == 0) ? 45u : charge_frames;
  const uint16_t fwd = ForwardBit(facing_right);
  const uint16_t back = BackBit(facing_right);

  auto fail = [&](const std::string& message) -> std::optional<std::vector<InputHoldStep>> {
    if (error != nullptr) {
      *error = message;
    }
    return std::nullopt;
  };

  // Raging Demon ignores the button argument: LP, N, LP, N, F, LK, HP.
  if (macro == "raging_demon") {
    return MakeSteps({kBtnLP, 0, kBtnLP, 0, fwd, kBtnLK, kBtnHP}, held_frames);
  }

  // Ashura Senku: F, D, DF+3P/3K (forward) or B, D, DB+3P/3K (back version).
  if (macro == "ashura_senku") {
    std::string press_name = AsciiFold(button, true);
    bool back_version = false;
    if (press_name.empty()) {
      press_name = "3P";
    }
    if (press_name.starts_with("BACK_")) {
      back_version = true;
      press_name = press_name.substr(5);
    }
    const std::optional<uint16_t> press = ButtonBitsUpper(press_name);
    if (!press.has_value()) {
      return fail("ashura_senku button must be '3P', '3K', 'back_3P' or 'back_3K'");
    }
    const uint16_t dir = back_version ? back : fwd;
    return MakeSteps({dir, kDirDown, Or(Or(kDirDown, dir), *press)}, held_frames);
  }

  // Remaining macros all end with (or are) a button press.
  const std::optional<uint16_t> press = ButtonBitsUpper(AsciiFold(button, true));
  if (!press.has_value()) {
    return fail("unknown button '" + std::string(button) + "' for macro '" + macro + "'");
  }
  const uint16_t btn = *press;

  if (macro == "charge_bf") {
    return std::vector<InputHoldStep>{{back, charge}, {Or(fwd, btn), held_frames}};
  }
  if (macro == "charge_du") {
    return std::vector<InputHoldStep>{{kDirDown, charge}, {Or(kDirUp, btn), held_frames}};
  }
  if (macro == "qcf") {
    return MakeSteps({kDirDown, Or(kDirDown, fwd), Or(fwd, btn)}, held_frames);
  }
  if (macro == "qcb") {
    return MakeSteps({kDirDown, Or(kDirDown, back), Or(back, btn)}, held_frames);
  }
  if (macro == "dp") {
    return MakeSteps({fwd, kDirDown, Or(Or(kDirDown, fwd), btn)}, held_frames);
  }
  if (macro == "hcf") {
    return MakeSteps({back, Or(kDirDown, back), kDirDown, Or(kDirDown, fwd), Or(fwd, btn)}, held_frames);
  }
  if (macro == "hcb") {
    return MakeSteps({fwd, Or(kDirDown, fwd), kDirDown, Or(kDirDown, back), Or(back, btn)}, held_frames);
  }
  if (macro == "360") {
    return MakeSteps({fwd, Or(kDirDown, fwd), kDirDown, Or(kDirDown, back), back, Or(kDirUp, back),
                      Or(kDirUp, btn)},
                     held_frames);
  }
  if (macro == "super_qcf2") {
    return MakeSteps({kDirDown, Or(kDirDown, fwd), fwd, 0, kDirDown, Or(kDirDown, fwd), Or(fwd, btn)}, held_frames);
  }
  return fail("unknown motion macro '" + std::string(macro_name) + "'");
}

bool InputScriptQueue::Enqueue(int side, const std::vector<InputHoldStep>& steps, bool replace) {
  if (side < 0 || side > 1) return false;
  if (replace) Clear(side);
  SideQueue& queue = sides_[static_cast<size_t>(side)];
  for (const InputHoldStep& step : steps) {
    if (step.frames == 0) continue;
    queue.total_frames += step.frames;
    queue.steps.push_back(step);
  }
  return true;
}

void InputScriptQueue::Clear(int side) {
  auto reset = [](SideQueue& queue) {
    queue.steps.clear();
    queue.head_index = 0;
    queue.head_remaining = 0;
    queue.total_frames = 0;
  };
  if (side < 0) {
    reset(sides_[0]);
    reset(sides_[1]);
  } else if (side == 0 || side == 1) {
    reset(sides_[static_cast<size_t>(side)]);
  }
}

std::optional<uint16_t> InputScriptQueue::PopFrame(int side) {
  if (side < 0 || side > 1) return std::nullopt;
  SideQueue& queue = sides_[static_cast<size_t>(side)];
  if (queue.total_frames == 0) return std::nullopt;
  while (queue.head_remaining == 0) {
    if (queue.head_index >= queue.steps.size()) return std::nullopt;
    queue.head_remaining = queue.steps[queue.head_index].frames;
    ++queue.head_index;
  }
  --queue.head_remaining;
  --queue.total_frames;
  const uint16_t word = queue.steps[queue.head_index - 1].word;
  if (queue.total_frames == 0) {
    queue.steps.clear();
    queue.head_index = 0;
  }
  return word;
}

size_t InputScriptQueue::RemainingFrames(int side) const {
  if (side < 0 || side > 1) return 0;
  return sides_[static_cast<size_t>(side)].total_frames;
}

}  // namespace ssf2t::test_rpc