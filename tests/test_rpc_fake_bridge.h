#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "test_rpc/contracts.h"
#include "test_rpc/input_script.h"
#include "test_rpc/rpc_dispatcher.h"

namespace ssf2t::test_rpc::testing {

struct FakeBridgeOptions {
  BuildInfo build_info;
  std::vector<uint8_t> memory;
  std::array<uint8_t, 4> frame_rgba = {0x80, 0x80, 0x80, 0x80};
  std::vector<std::string> log_lines = {"line1", "line2", "line3"};
  uint32_t checksum_prefix = 0xABCD0000u;
  std::function<void()> on_quit;
};

// Shared configurable IRuntimeBridge test double used by both test_rpc_dispatcher_tests and
// test_rpc_fake_game_server (cross-language C++ <-> Python MCP tests).
class FakeRuntimeBridge final : public IRuntimeBridge {
 public:
  explicit FakeRuntimeBridge(FakeBridgeOptions opts = {}) : opts_(std::move(opts)) {
    state_.guest = GuestImageKind::kBase013;
    state_.screen = ScreenKind::kFightActive;
    state_.frame = 100;
    state_.fight_active = true;
    state_.wins_to_beat = 2;
    state_.fighters[0].character_id = 0;
    state_.fighters[0].character_name = "Ryu";
    state_.fighters[0].identity_name = "ryu";
    state_.fighters[0].facing_right = true;
    state_.fighters[1].character_id = 4;
    state_.fighters[1].character_name = "Ken";
    state_.fighters[1].identity_name = "ken";
    state_.fighters[1].facing_right = false;
    cvars_["ssf2t_show_move_overlay"] = "false";
    cvars_["ssf2t_fight_area"] = "original";
    if (opts_.memory.empty()) {
      opts_.memory.assign(64, 0xAB);
      opts_.memory[0] = 0x12;
      opts_.memory[1] = 0x34;
    }
  }

  void SetDispatcher(RpcDispatcher* d) { dispatcher_ = d; }

  BuildInfo GetBuildInfo() override { return opts_.build_info; }

  GameStateSnapshot ReadState() override {
    std::lock_guard<std::mutex> lock(mu_);
    return state_;
  }

  void SetPaused(bool paused) override {
    std::lock_guard<std::mutex> lock(mu_);
    state_.paused = paused;
  }

  void StepFrames(uint32_t count, GameStateSnapshot* out_state) override {
    std::vector<GameStateSnapshot> ticks;
    {
      std::lock_guard<std::mutex> lock(mu_);
      for (uint32_t i = 0; i < count; ++i) {
        ++state_.frame;
        auto p1 = input_queue_.PopFrame(0);
        if (p1 && (*p1 & kBtnHP)) {
          state_.fighters[0].move_label = "Hadoken";
        } else if (p1 && (*p1 & kBtnLP)) {
          state_.fighters[0].move_label = "LP";
        }
        ticks.push_back(state_);
      }
      if (out_state) *out_state = state_;
    }
    if (dispatcher_) {
      for (const auto& s : ticks) dispatcher_->OnFrameTick(s);
    }
  }

  bool QueueFightInputs(int side, const std::vector<InputHoldStep>& steps, bool replace) override {
    std::lock_guard<std::mutex> lock(mu_);
    return input_queue_.Enqueue(side, steps, replace);
  }

  void ClearFightInputs(int side) override {
    std::lock_guard<std::mutex> lock(mu_);
    input_queue_.Clear(side);
  }

  size_t PendingFightInputFrames(int side) override {
    std::lock_guard<std::mutex> lock(mu_);
    return input_queue_.RemainingFrames(side);
  }

  bool SendUiKey(std::string_view key, uint32_t hold_frames) override {
    std::lock_guard<std::mutex> lock(mu_);
    last_ui_key_ = std::string(key);
    last_ui_hold_ = hold_frames;
    return !key.empty();
  }

  std::optional<std::string> GetCvar(std::string_view name) override {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = cvars_.find(std::string(name));
    return it == cvars_.end() ? std::nullopt : std::optional<std::string>(it->second);
  }

  bool SetCvar(std::string_view name, std::string_view value, std::string* error) override {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = cvars_.find(std::string(name));
    if (it == cvars_.end()) {
      if (error) *error = "unknown cvar";
      return false;
    }
    it->second = std::string(value);
    return true;
  }

  std::vector<std::pair<std::string, std::string>> ListCvars(std::string_view prefix) override {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& [k, v] : cvars_) {
      if (prefix.empty() || std::string_view(k).starts_with(prefix)) out.emplace_back(k, v);
    }
    return out;
  }

  bool ReadGuestMemory(uint32_t guest_address, uint32_t length, std::vector<uint8_t>& out,
                       std::string* error) override {
    if (guest_address < 0x83000000u || length == 0 || length > opts_.memory.size()) {
      if (error) *error = "out of range";
      return false;
    }
    out.assign(opts_.memory.begin(), opts_.memory.begin() + length);
    return true;
  }

  bool CaptureLiveSnapshot(std::vector<uint8_t>& blob, uint32_t* checksum, std::string* error) override {
    (void)error;
    std::lock_guard<std::mutex> lock(mu_);
    blob = {uint8_t(state_.frame & 0xFF), uint8_t((state_.frame >> 8) & 0xFF), 0xAA, 0x55};
    if (checksum) *checksum = opts_.checksum_prefix | (state_.frame & 0xFFFFu);
    return true;
  }

  bool RestoreLiveSnapshot(const std::shared_ptr<const std::vector<uint8_t>>& blob, std::string* error) override {
    std::lock_guard<std::mutex> lock(mu_);
    if (!blob || blob->size() != 4) {
      if (error) *error = "bad blob size";
      return false;
    }
    state_.frame = uint32_t((*blob)[0]) | (uint32_t((*blob)[1]) << 8);
    return true;
  }

  std::optional<uint32_t> ComputeFightChecksum() override {
    std::lock_guard<std::mutex> lock(mu_);
    return opts_.checksum_prefix | (state_.frame & 0xFFFFu);
  }

  bool CaptureFrame(FrameImage& out, std::string* error) override {
    (void)error;
    out.width = 4;
    out.height = 4;
    out.bgra = false;
    out.pixels.resize(4 * 4 * 4);
    for (size_t i = 0; i < 16; ++i) {
      for (size_t c = 0; c < 4; ++c) out.pixels[i * 4 + c] = opts_.frame_rgba[c];
    }
    return true;
  }

  std::vector<std::string> GetRecentLogs(size_t max_lines) override {
    if (max_lines > 0 && opts_.log_lines.size() > max_lines) {
      return std::vector<std::string>(opts_.log_lines.end() - static_cast<ptrdiff_t>(max_lines),
                                      opts_.log_lines.end());
    }
    return opts_.log_lines;
  }

  bool TriggerLauncherPlay(std::string* error) override {
    (void)error;
    launcher_play_called_ = true;
    return true;
  }

  void RequestQuit() override {
    quit_called_ = true;
    if (opts_.on_quit) opts_.on_quit();
  }

  std::string last_ui_key_;
  uint32_t last_ui_hold_ = 0;
  bool launcher_play_called_ = false;
  bool quit_called_ = false;

 private:
  FakeBridgeOptions opts_;
  std::mutex mu_;
  GameStateSnapshot state_;
  InputScriptQueue input_queue_;
  std::map<std::string, std::string> cvars_;
  RpcDispatcher* dispatcher_ = nullptr;
};

}  // namespace ssf2t::test_rpc::testing
