// GameRuntimeBridge: live IRuntimeBridge connecting the Test RPC dispatcher to the running guest.
// Only compiled into ssf2t_hd_remix when SSF2T_ENABLE_TEST_RPC is ON.

#include "title_update_image.h"  // must precede game_bridge.h for SSF2T_TITLE_UPDATE_IMAGE
#include "test_rpc/game_bridge.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/system/kernel_state.h>

#include "character/evil_ryu_moves.h"
#include "character/fighter_identity.h"
#include "character/ultra_fighters.h"
#include "game_files.h"
#include "guest_memory.h"
#include "netplay/guest_simulation.h"
#include "test_rpc/frame_capture.h"
#include "test_rpc/input_script.h"
#include "test_rpc/loopback_server.h"
#include "test_rpc/rpc_dispatcher.h"
#include "test_rpc/state_reader.h"
#include "updater/update_platform.h"

REXCVAR_DEFINE_INT32(test_rpc_port, -1, "SSF2T",
                     "Developer: dev-only loopback Test RPC server port. -1 disables, 0 = ephemeral, else explicit.");
REXCVAR_DEFINE_STRING(test_rpc_port_file, "", "SSF2T",
                      "Developer: file that receives the bound Test RPC server port as ASCII (ephemeral discovery).");
REXCVAR_DEFINE_STRING(test_rpc_token, "", "SSF2T",
                      "Developer: shared token every Test RPC request must echo in its top-level \"token\" field.");

namespace ssf2t::test_rpc {
namespace {

constexpr uint32_t kCommandTimeoutMs = 2000;
constexpr uint32_t kStepFrameBudgetMs = 34;  // two 60 Hz frames per stepped frame before step_frames gives up
constexpr uint32_t kPhysicalHeapStart = 0xE0000000u;
constexpr size_t kLogTailChunkBytes = 8192;

// True when every page of [host, host + length) is committed and readable, so a copy cannot fault.
bool HostRangeReadable(const uint8_t* host, size_t length) {
  const size_t page = rex::memory::page_size();
  const uintptr_t end = reinterpret_cast<uintptr_t>(host) + length;
  uintptr_t at = reinterpret_cast<uintptr_t>(host);
  while (at < end) {
    size_t region = end - at;
    rex::memory::PageAccess access = rex::memory::PageAccess::kNoAccess;
    if (!rex::memory::QueryProtect(reinterpret_cast<void*>(at), region, access) || region == 0 ||
        (uint32_t(access) & uint32_t(rex::memory::PageAccess::kReadOnly)) == 0) {
      return false;
    }
    at = at - at % page + region;  // the region is counted from the start of at's page
  }
  return true;
}

std::chrono::steady_clock::time_point BootTime() {
  static const std::chrono::steady_clock::time_point boot = std::chrono::steady_clock::now();
  return boot;
}

uint64_t UptimeMs() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - BootTime()).count());
}

GuestImageKind GuestImageKindOf(GuestVersion guest) {
  switch (guest) {
    case GuestVersion::kBase013: return GuestImageKind::kBase013;
    case GuestVersion::kTitleUpdate023: return GuestImageKind::kTitleUpdate023;
  }
  return GuestImageKind::kUnknown;
}

enum class SimCommand { kNone = 0, kCapture, kRestore, kChecksum };

struct PendingSimCommand {
  SimCommand kind = SimCommand::kNone;
  uint64_t generation = 0;  // distinguishes a stale completion from the current requester's
  bool done = false;
  bool ok = false;
  std::vector<uint8_t> capture;
  std::shared_ptr<const std::vector<uint8_t>> restore;
  uint32_t checksum = 0;
  std::string error;
};

const uint8_t* LiveMemoryBase() {
  auto* kernel = REX_KERNEL_STATE();
  if (!kernel || !kernel->memory()) return nullptr;
  return kernel->memory()->virtual_membase();
}

// Reads the last `max_lines` lines from `path` by scanning backward in chunks from EOF.
std::vector<std::string> ReadLogTail(const std::filesystem::path& path, size_t max_lines) {
  std::vector<std::string> lines;
  if (max_lines == 0 || path.empty()) return lines;
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) return lines;

  const std::streamoff file_size = file.tellg();
  if (file_size <= 0) return lines;

  std::streamoff pos = file_size;
  std::vector<std::string> chunks;
  size_t total_bytes = 0;
  size_t newlines = 0;

  while (pos > 0 && newlines <= max_lines) {
    const size_t to_read =
        static_cast<size_t>(std::min<std::streamoff>(pos, static_cast<std::streamoff>(kLogTailChunkBytes)));
    pos -= static_cast<std::streamoff>(to_read);
    file.seekg(pos, std::ios::beg);
    std::string chunk(to_read, '\0');
    if (!file.read(chunk.data(), static_cast<std::streamsize>(to_read))) break;
    for (const char ch : chunk) {
      if (ch == '\n') ++newlines;
    }
    total_bytes += chunk.size();
    chunks.push_back(std::move(chunk));
  }

  std::string tail;
  tail.reserve(total_bytes);
  for (auto it = chunks.rbegin(); it != chunks.rend(); ++it) {
    tail.append(*it);
  }

  size_t start = 0;
  if (pos > 0) {
    const size_t first_nl = tail.find('\n');
    if (first_nl != std::string::npos) start = first_nl + 1;
  }
  while (start < tail.size()) {
    size_t end = tail.find('\n', start);
    if (end == std::string::npos) end = tail.size();
    size_t line_end = end;
    if (line_end > start && tail[line_end - 1] == '\r') --line_end;
    lines.emplace_back(tail.data() + start, line_end - start);
    start = end + 1;
  }
  if (lines.size() > max_lines) {
    lines.erase(lines.begin(), lines.end() - static_cast<std::ptrdiff_t>(max_lines));
  }
  return lines;
}

}  // namespace

// ---------------------------------------------------------------------------
// GameRuntimeBridge
// ---------------------------------------------------------------------------

class GameRuntimeBridge final : public IRuntimeBridge {
 public:
  explicit GameRuntimeBridge(AppBridgeCallbacks callbacks)
      : callbacks_(std::make_shared<const AppBridgeCallbacks>(std::move(callbacks))) {}

  void SetCallbacks(AppBridgeCallbacks callbacks) {
    auto next = std::make_shared<const AppBridgeCallbacks>(std::move(callbacks));
    std::lock_guard lock(callbacks_mutex_);
    callbacks_ = std::move(next);
  }

  BuildInfo GetBuildInfo() override {
    const auto cb = SnapshotCallbacks();
    BuildInfo info;
    info.version = SSF2T_PORT_VERSION;
    info.build_config = SSF2T_BUILD_CONFIG;
    info.guest = GuestImageKindOf(cb->guest);
    info.pid = static_cast<uint32_t>(trg::update::CurrentProcessId());
    info.uptime_ms = UptimeMs();
    return info;
  }

  GameStateSnapshot ReadState() override {
    const auto cb = SnapshotCallbacks();
    HostStateContext host;
    host.paused = paused_.load(std::memory_order_relaxed);
    if (cb->read_overlays) host.overlays = cb->read_overlays();
    host.ultra_fighters_enabled = character::UltraFightersEnabled();
    for (int side = 0; side < 2; ++side) {
      host.requested_identity[size_t(side)] = character::RequestedIdentity(side);
      host.host_move[size_t(side)] = character::GlobalHostMoves().For(side).kind;
      host.fake_hadoken[size_t(side)] = fake_hadoken_[side].load(std::memory_order_relaxed);
    }

    // The launcher runs before the guest has memory; ReadGameState reports it without reading any.
    const uint8_t* base = LiveMemoryBase();
    if (!base && !host.overlays.launcher_open) return {};
    netplay::GuestMemory mem{base};

    GameStateSnapshot state;
#if SSF2T_TITLE_UPDATE_IMAGE
    if (cb->guest == GuestVersion::kTitleUpdate023) {
      state = ReadGameState<TitleUpdate023StateTraits>(mem, host);
    } else
#endif
    {
      state = ReadGameState<Base013StateTraits>(mem, host);
    }
    // While held, the fight loop counts each frame just before OnFightStep uncounts it; report the settled count.
    if (const uint64_t held = held_frame_.load(); held != kNoHeldFrame && state.frame == uint32_t(held) + 1) {
      state.frame = uint32_t(held);
    }
    return state;
  }

  void SetPaused(bool paused) override {
    paused_.store(paused, std::memory_order_relaxed);
    step_pending_.store(0, std::memory_order_relaxed);
  }

  uint32_t StepFrames(uint32_t count, GameStateSnapshot* out_state) override {
    uint32_t stepped = 0;
    if (paused_.load(std::memory_order_relaxed)) {
      // A frame counts once the fight step after it begins, so its frame tail has run and the fight is held again.
      step_epoch_.fetch_add(1);  // a frame an earlier call left in flight does not count for this one
      const uint64_t start = steps_done_.load(std::memory_order_acquire);
      step_pending_.fetch_add(count);
      const auto deadline = std::chrono::steady_clock::now() +
                            std::chrono::milliseconds(kCommandTimeoutMs + uint64_t(count) * kStepFrameBudgetMs);
      while (steps_done_.load(std::memory_order_acquire) - start < count && !cancelled_.load() &&
             std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      // No fight is running or it ended: drop the frames it never took instead of stepping them later.
      step_pending_.store(0, std::memory_order_relaxed);
      stepped = uint32_t(std::min<uint64_t>(count, steps_done_.load(std::memory_order_acquire) - start));
    }
    if (out_state) *out_state = ReadState();
    return stepped;
  }

  // Unblocks StepFrames and snapshot requests so the server thread can be joined.
  void Cancel() {
    {
      std::lock_guard lock(sim_mutex_);
      cancelled_.store(true);
    }
    sim_cv_.notify_all();
  }

  bool QueueFightInputs(int side, const std::vector<InputHoldStep>& steps, bool replace) override {
    std::lock_guard lock(input_mutex_);
    return inputs_.Enqueue(side, steps, replace);
  }

  void ClearFightInputs(int side) override {
    std::lock_guard lock(input_mutex_);
    inputs_.Clear(side);
  }

  size_t PendingFightInputFrames(int side) override {
    std::lock_guard lock(input_mutex_);
    return inputs_.RemainingFrames(side);
  }

  std::optional<std::string> GetCvar(std::string_view name) override {
    if (!rex::cvar::GetFlagInfo(name)) return std::nullopt;
    return rex::cvar::GetFlagByName(name);
  }

  bool SetCvar(std::string_view name, std::string_view value, std::string* error) override {
    if (!rex::cvar::SetFlagByName(std::string(name), std::string(value))) {
      if (error) *error = "unknown or invalid cvar '" + std::string(name) + "'";
      return false;
    }
    if (error) error->clear();
    return true;
  }

  std::vector<std::pair<std::string, std::string>> ListCvars(std::string_view prefix) override {
    static constexpr const char* kKnown[] = {
        "ssf2t_show_frame_counter",  "ssf2t_show_fps",          "ssf2t_show_render_resolution",
        "ssf2t_infinite_time",       "ssf2t_online_enabled",    "ssf2t_netplay_role",
        "ssf2t_enable_akuma",        "ssf2t_show_move_overlay",
    };
    std::vector<std::pair<std::string, std::string>> out;
    for (const char* name : kKnown) {
      if (prefix.empty() || std::string_view(name).starts_with(prefix)) {
        out.emplace_back(name, rex::cvar::GetFlagByName(name));
      }
    }
    return out;
  }

  bool ReadGuestMemory(uint32_t guest_address, uint32_t length, std::vector<uint8_t>& out,
                       std::string* error) override {
    const uint8_t* base = LiveMemoryBase();
    if (!base) {
      if (error) *error = "kernel memory unavailable";
      return false;
    }
    if (length == 0 || length > 65536u) {
      if (error) *error = "length out of range";
      return false;
    }
    const uint64_t end = uint64_t(guest_address) + length;
    if (end + GuestHostOffset(guest_address) > 0x1'0000'0000ull) {
      if (error) *error = "address range out of bounds";
      return false;
    }
    // The physical heap sits at a host offset, so a range across its start is not contiguous on the host.
    if (guest_address < kPhysicalHeapStart && end > kPhysicalHeapStart) {
      if (error) *error = "address range crosses the physical heap start 0xE0000000";
      return false;
    }
    const uint8_t* host = GuestHost(base, guest_address);
    if (!HostRangeReadable(host, length)) {
      if (error) *error = "address range is not mapped readable guest memory";
      return false;
    }
    out.assign(host, host + length);
    return true;
  }

  bool CaptureLiveSnapshot(std::vector<uint8_t>& blob, uint32_t* checksum, std::string* error) override {
    return RequestSimCommand(
        SimCommand::kCapture, {},
        [&](PendingSimCommand& cmd) {
          blob = std::move(cmd.capture);
          if (checksum) *checksum = cmd.checksum;
        },
        error);
  }

  bool RestoreLiveSnapshot(const std::shared_ptr<const std::vector<uint8_t>>& blob, std::string* error) override {
    return RequestSimCommand(SimCommand::kRestore, blob, [](PendingSimCommand&) {}, error);
  }

  std::optional<uint32_t> ComputeFightChecksum() override {
    std::string error;
    uint32_t checksum = 0;
    if (!RequestSimCommand(SimCommand::kChecksum, {},
                           [&](PendingSimCommand& cmd) { checksum = cmd.checksum; }, &error)) {
      return std::nullopt;
    }
    return checksum;
  }

  bool CaptureFrame(FrameImage& out, std::string* error) override {
    const auto cb = SnapshotCallbacks();
    if (!cb->native_window_handle) {
      if (error) *error = "no native window handle";
      return false;
    }
    return CaptureNativeWindowClientArea(cb->native_window_handle(), out, error);
  }

  std::vector<std::string> GetRecentLogs(size_t max_lines) override {
    const auto cb = SnapshotCallbacks();
    if (!cb->active_log_file) return {};
    return ReadLogTail(cb->active_log_file(), max_lines);
  }

  // The quit waits for QuitIfRequested, which the server calls once the request's reply has been sent.
  void RequestQuit() override { quit_requested_.store(true); }

  void QuitIfRequested() {
    if (!quit_requested_.exchange(false)) return;
    const auto cb = SnapshotCallbacks();
    if (cb->request_quit) cb->request_quit();
  }

  // Called from netplay_hook.cpp's FightStep hook for offline fights. Services any pending snapshot command, enforces
  // the pause/step gate, and sets queued P1/P2 inputs only on frames that actually advance.
  template <typename G>
  FightStepAction OnFightStep(PPCContext& ctx, uint8_t* base, const netplay::GuestCalls& calls) {
    ServicePendingCommand<G>(ctx, base, calls);

    // The stepped frame, its frame tail included, is complete. One stepped for an earlier StepFrames call (the fight
    // left the loop mid-step and the call timed out) is not counted.
    const bool step_done = step_in_flight_ && step_in_flight_epoch_ == step_epoch_.load();
    step_in_flight_ = false;
    bool hold = false;
    if (paused_.load(std::memory_order_relaxed)) {
      uint32_t pending = step_pending_.load();
      while (pending > 0 && !step_pending_.compare_exchange_weak(pending, pending - 1)) {
      }
      hold = pending == 0;
      if (!hold) {
        step_in_flight_ = true;
        step_in_flight_epoch_ = step_epoch_.load();
      }
    }
    // The fight loop counts a frame just before this step; a held frame is uncounted, as under the game's own pause.
    // Uncount it before publishing the step, so StepFrames reads the frame it stopped on.
    if (hold) {
      const uint32_t frame = LoadBE32(base, G::kFrameCounter) - 1;
      StoreBE32(base, G::kFrameCounter, frame);
      held_frame_.store(frame);
      RestartPace<G>(base);
    }
    if (step_done) steps_done_.fetch_add(1, std::memory_order_release);
    if (hold) return FightStepAction::kHold;  // queued inputs wait for a frame that advances

    SetInjectedInputs<G>(ctx, base, calls);
    return FightStepAction::kRun;
  }

  // Called from netplay_hook.cpp's FightStep hook after the step.
  template <typename G>
  void OnFightStepped(const uint8_t* base, bool held) {
    if (!held) held_frame_.store(kNoHeldFrame);
    TrackFakeHadokens<G>(base);
  }

 private:
  // Follows the fight's fake Hadokens for move_label, as the move overlay does, whether or not it is shown.
  template <typename G>
  void TrackFakeHadokens(const uint8_t* base) {
    const netplay::GuestMemory mem{base};
    const uint32_t block = mem.U32(G::kFighterBlockPointer);
    if (!netplay::PlausibleGuestPointer(block)) return;
    for (int side = 0; side < 2; ++side) {
      const uint32_t fighter = block + netplay::kFighterOffsets[side];
      FighterAction a;
      a.character = netplay::FighterCharacter(mem, fighter);
      a.state = mem.U8(fighter + 0x03);
      a.step = mem.U8(fighter + 0x04);
      if (a.character >= 0) a.move = mem.U8(fighter + kSpecials[size_t(a.character)].offset);
      const bool marked = mem.U8(G::kFakeHadokenMarks + uint32_t(side)) != 0;
      fake_hadoken_[side].store(fake_hadokens_[side].Update(a, marked), std::memory_order_relaxed);
    }
  }

  // The frame tail runs undrawn frames until the frames it counted match the time on its timer. Restart both on a held
  // frame, as the game does on each frame of its own pause; otherwise the fight runs fast after a resume to make up
  // for the time it was held. The timer is {f64 seconds per tick, u64 start tick}.
  template <typename G>
  static void RestartPace(uint8_t* base) {
    constexpr uint64_t kTimerTickSeconds = 0x3E55798EE2308C3A;  // 1 / 50 MHz
    if (LoadBE64(base, G::kPaceTimer) != kTimerTickSeconds) return;  // not the timer: leave it alone
    StoreBE32(base, G::kPaceCounter, 0);
    StoreBE64(base, G::kPaceTimer + 8, rex::chrono::Clock::QueryGuestTickCount());
  }

  std::shared_ptr<const AppBridgeCallbacks> SnapshotCallbacks() const {
    std::lock_guard lock(callbacks_mutex_);
    return callbacks_;
  }

  mutable std::mutex callbacks_mutex_;
  std::shared_ptr<const AppBridgeCallbacks> callbacks_;
  std::atomic<bool> paused_{false};
  std::atomic<bool> cancelled_{false};
  std::atomic<bool> quit_requested_{false};
  std::atomic<uint32_t> step_pending_{0};
  std::atomic<uint64_t> steps_done_{0};
  std::atomic<uint64_t> step_epoch_{0};  // bumped by each StepFrames call
  static constexpr uint64_t kNoHeldFrame = ~0ull;
  std::atomic<uint64_t> held_frame_{kNoHeldFrame};  // the frame count the fight is held at
  bool step_in_flight_ = false;          // guest thread only
  uint64_t step_in_flight_epoch_ = 0;    // guest thread only
  FakeHadokenTracker fake_hadokens_[2];  // guest thread only
  std::atomic<bool> fake_hadoken_[2]{};
  uint8_t release_frames_[2] = {};       // guest thread only: neutral frames left after a side's queue ran out

  mutable std::mutex input_mutex_;
  InputScriptQueue inputs_;

  std::mutex sim_mutex_;
  std::condition_variable sim_cv_;
  PendingSimCommand sim_pending_;
  uint64_t next_sim_generation_ = 0;  // guarded by sim_mutex_

  // Sets queued words through the game's own set-input command, as the rollback core does. The command's input decode
  // derives the input table's pressed and released edges from the word it decoded last frame, and fighters take their
  // edges from the game's per-frame input history (kInputHistoryStep), so a held button presses once and both sides
  // can be set in one frame (checked live: a 60-frame LP hold gives one jab, and a 1-frame P1 tap still jabs while P2
  // is injected on the same frame).
  //
  // Once a side's queue runs out, it gets no buttons for two frames: the first releases what was held and the second
  // clears that released edge. The frame tail refreshes only a side with a controller, so without this a side with
  // none keeps its last injected word and edges (checked live: Arcade's P2 kept a tap's pressed and released bits).
  template <typename G>
  void SetInjectedInputs(PPCContext& ctx, uint8_t* base, const netplay::GuestCalls& calls) {
    std::optional<uint16_t> words[2];
    {
      std::lock_guard lock(input_mutex_);
      for (int side = 0; side < 2; ++side) words[side] = inputs_.PopFrame(side);
    }
    for (int side = 0; side < 2; ++side) {
      if (words[side]) {
        release_frames_[side] = 2;
      } else if (release_frames_[side] > 0) {
        words[side] = 0;
        --release_frames_[side];
      }
    }
    if (!words[0] && !words[1]) return;
    netplay::GuestSimulation<G> sim(ctx, base, calls);
    for (uint32_t side = 0; side < 2; ++side) {
      if (words[side]) sim.SetInput(side, *words[side], sim.TableWord(side, netplay::kInputCurrentOffset));
    }
  }

  template <typename G>
  void ServicePendingCommand(PPCContext& ctx, uint8_t* base, const netplay::GuestCalls& calls) {
    PendingSimCommand cmd;
    {
      std::lock_guard lock(sim_mutex_);
      if (sim_pending_.kind == SimCommand::kNone || sim_pending_.done) return;
      cmd = std::move(sim_pending_);
      sim_pending_ = PendingSimCommand{};
    }

    netplay::GuestSimulation<G> sim(ctx, base, calls, netplay::FrameKind::kSimStep);
    cmd.done = true;
    cmd.ok = false;
    switch (cmd.kind) {
      case SimCommand::kCapture: {
        std::vector<uint8_t> blob;
        cmd.ok = sim.Save(blob);
        if (cmd.ok) {
          cmd.capture = std::move(blob);
          cmd.checksum = sim.Checksum();
        } else {
          cmd.error = "no active fight to capture";
        }
        break;
      }
      case SimCommand::kRestore:
        cmd.ok = cmd.restore && sim.Load(*cmd.restore);
        cmd.restore.reset();
        if (cmd.ok) {
          // Nothing is known of how a restored Hadoken began.
          for (FakeHadokenTracker& tracker : fake_hadokens_) tracker = {};
          TrackFakeHadokens<G>(base);
        }
        if (!cmd.ok) cmd.error = "restore failed (no active fight or bad blob)";
        break;
      case SimCommand::kChecksum:
        cmd.ok = netplay::PointerUsable(LoadBE32(base, G::kSnapshotPointer));
        if (cmd.ok) {
          cmd.checksum = sim.Checksum();
        } else {
          cmd.error = "no active fight to checksum";
        }
        break;
      case SimCommand::kNone:
        break;
    }
    {
      std::lock_guard lock(sim_mutex_);
      // Publish only into an empty slot or our own generation's slot. If the requester timed out and a
      // newer request was installed meanwhile, drop this stale completion instead of overwriting it.
      if (sim_pending_.kind == SimCommand::kNone || sim_pending_.generation == cmd.generation) {
        sim_pending_ = std::move(cmd);
      }
    }
    sim_cv_.notify_all();
  }

  template <typename OnResult>
  bool RequestSimCommand(SimCommand kind, std::shared_ptr<const std::vector<uint8_t>> payload, OnResult on_result,
                         std::string* error) {
    uint64_t generation = 0;
    {
      std::lock_guard lock(sim_mutex_);
      if (sim_pending_.kind != SimCommand::kNone && !sim_pending_.done) {
        if (error) *error = "another snapshot operation is in progress";
        return false;
      }
      sim_pending_ = PendingSimCommand{};
      sim_pending_.kind = kind;
      sim_pending_.generation = ++next_sim_generation_;
      generation = sim_pending_.generation;
      sim_pending_.restore = std::move(payload);
    }

    PendingSimCommand finished;
    {
      std::unique_lock lock(sim_mutex_);
      if (!sim_cv_.wait_for(lock, std::chrono::milliseconds(kCommandTimeoutMs),
                            [this, generation] {
                              return cancelled_.load() || (sim_pending_.done && sim_pending_.generation == generation);
                            }) ||
          !sim_pending_.done || sim_pending_.generation != generation) {
        if (sim_pending_.generation == generation) {
          sim_pending_ = PendingSimCommand{};
        }
        if (error) *error = "no active fight";
        return false;
      }
      finished = std::move(sim_pending_);
      sim_pending_ = PendingSimCommand{};
    }
    if (!finished.ok) {
      if (error) *error = finished.error.empty() ? "snapshot operation failed" : finished.error;
      return false;
    }
    on_result(finished);
    return true;
  }
};

// ---------------------------------------------------------------------------
// Free hook functions (declared in game_bridge.h)
// ---------------------------------------------------------------------------

namespace {
std::mutex g_lifecycle_mutex;
// Shared ownership so a guest-thread hook that already loaded a bridge/dispatcher
// keeps it alive across StopGameTestRpc instead of dereferencing freed memory.
std::atomic<std::shared_ptr<GameRuntimeBridge>> g_bridge;
std::atomic<std::shared_ptr<RpcDispatcher>> g_dispatcher;
LoopbackServer* g_server = nullptr;  // guarded by g_lifecycle_mutex
}  // namespace

template <typename G>
FightStepAction OnGameFightStep(PPCContext& ctx, uint8_t* base, const netplay::GuestCalls& calls) {
  auto bridge = g_bridge.load();
  if (!bridge) return FightStepAction::kRun;
  return bridge->OnFightStep<G>(ctx, base, calls);
}

template <typename G>
void OnGameFightStepped(const uint8_t* base, bool held) {
  if (auto bridge = g_bridge.load()) bridge->OnFightStepped<G>(base, held);
}

void OnGamePresentedFrame() {
  auto dispatcher = g_dispatcher.load();
  auto bridge = g_bridge.load();
  if (!dispatcher || !bridge) return;
  dispatcher->OnFrameTick(bridge->ReadState());
}

void StartGameTestRpc(AppBridgeCallbacks callbacks) {
  std::lock_guard lock(g_lifecycle_mutex);

  const int32_t port = REXCVAR_GET(test_rpc_port);
  const std::string port_file = REXCVAR_GET(test_rpc_port_file);
  if (port < 0 && port_file.empty()) return;

  if (g_server && g_server->IsRunning()) {
    if (auto bridge = g_bridge.load()) {
      bridge->SetCallbacks(std::move(callbacks));
    }
    return;
  }

  auto bridge = std::make_shared<GameRuntimeBridge>(std::move(callbacks));
  RpcDispatcherConfig dispatcher_config;
  dispatcher_config.auth_token = REXCVAR_GET(test_rpc_token);
  auto dispatcher = std::make_shared<RpcDispatcher>(*bridge, dispatcher_config);
  auto server = std::make_unique<LoopbackServer>();

  LoopbackServerConfig server_config;
  server_config.port = static_cast<uint16_t>(port >= 0 ? port : 0);
  if (!port_file.empty()) server_config.port_file = port_file;
  GameRuntimeBridge* raw_bridge = bridge.get();
  server_config.after_line = [raw_bridge] { raw_bridge->QuitIfRequested(); };

  std::string error;
  RpcDispatcher* raw_dispatcher = dispatcher.get();
  if (!server->Start(server_config, [raw_dispatcher](std::string_view line) { return raw_dispatcher->HandleLine(line); },
                     &error)) {
    REXLOG_ERROR("Test RPC server failed to start: {}", error);
    return;
  }

  const uint16_t bound_port = server->BoundPort();
  g_server = server.release();
  g_dispatcher.store(dispatcher);
  g_bridge.store(bridge);
  REXLOG_INFO("Test RPC server listening on 127.0.0.1:{}", bound_port);
}

void StopGameTestRpc() {
  std::lock_guard lock(g_lifecycle_mutex);
  // Wake any blocked wait_until, step_frames or snapshot call BEFORE joining the LoopbackServer thread.
  if (auto disp = g_dispatcher.load()) {
    disp->CancelWaiters();
  }
  if (auto bridge = g_bridge.load()) {
    bridge->Cancel();
  }
  if (g_server) {
    g_server->Stop();
    delete g_server;
    g_server = nullptr;
  }
  // Drop the global references; objects delete when in-flight guest-thread hooks release their copies.
  g_dispatcher.exchange(nullptr);
  g_bridge.exchange(nullptr);
}

template FightStepAction OnGameFightStep<netplay::Base013Netplay>(PPCContext&, uint8_t*, const netplay::GuestCalls&);
template void OnGameFightStepped<netplay::Base013Netplay>(const uint8_t*, bool);
#if SSF2T_TITLE_UPDATE_IMAGE
template void OnGameFightStepped<netplay::TitleUpdate023Netplay>(const uint8_t*, bool);
template FightStepAction OnGameFightStep<netplay::TitleUpdate023Netplay>(PPCContext&, uint8_t*,
                                                                         const netplay::GuestCalls&);
#endif

}  // namespace ssf2t::test_rpc
