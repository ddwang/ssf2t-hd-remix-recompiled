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

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>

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
constexpr size_t kLogTailChunkBytes = 8192;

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

    const uint8_t* base = LiveMemoryBase();
    if (!base) return {};
    netplay::GuestMemory mem{base};

#if SSF2T_TITLE_UPDATE_IMAGE
    if (cb->guest == GuestVersion::kTitleUpdate023) {
      return ReadGameState<TitleUpdate023StateTraits>(mem, host);
    }
#endif
    return ReadGameState<Base013StateTraits>(mem, host);
  }

  void SetPaused(bool paused) override {
    paused_.store(paused, std::memory_order_relaxed);
    step_pending_.store(0, std::memory_order_relaxed);
  }

  void StepFrames(uint32_t count, GameStateSnapshot* out_state) override {
    const uint64_t target = step_consumed_.load(std::memory_order_relaxed) + count;
    step_pending_.fetch_add(count, std::memory_order_relaxed);
    if (paused_.load(std::memory_order_relaxed)) {
      // Wait (bounded) for the fight thread to consume these tokens so the returned state is post-step.
      // Leftover tokens stay queued and keep stepping after this call returns.
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kCommandTimeoutMs);
      while (step_consumed_.load(std::memory_order_relaxed) < target &&
             std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
    if (out_state) *out_state = ReadState();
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

  bool SendUiKey(std::string_view key, uint32_t hold_frames) override {
    (void)key;
    (void)hold_frames;
    return false;  // no UI-key callback is wired up in the real game
  }

  std::optional<std::string> GetCvar(std::string_view name) override {
    const std::string value = rex::cvar::GetFlagByName(std::string(name));
    if (value.empty()) return std::nullopt;
    return value;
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
    if (uint64_t(guest_address) + length > 0xFFFF'FFFFull) {
      if (error) *error = "address range out of bounds";
      return false;
    }
    out.resize(length);
    std::memcpy(out.data(), GuestHost(base, guest_address), length);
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

  bool TriggerLauncherPlay(std::string* error) override {
    if (error) *error = "launcher play callback unavailable";
    return false;  // no launcher-play callback is wired up in the real game
  }

  void RequestQuit() override {
    const auto cb = SnapshotCallbacks();
    if (cb->request_quit) cb->request_quit();
  }

  // Called from netplay_hook.cpp's FightStep hook. Services any pending snapshot command, enforces the pause/step
  // gate, and injects queued P1/P2 inputs only on frames that actually advance.
  template <typename G>
  bool OnFightStep(PPCContext& ctx, uint8_t* base, const netplay::GuestCalls& calls) {
    ServicePendingCommand<G>(ctx, base, calls);

    if (paused_.load(std::memory_order_relaxed)) {
      uint32_t pending = step_pending_.load(std::memory_order_relaxed);
      while (pending > 0 && !step_pending_.compare_exchange_weak(pending, pending - 1, std::memory_order_relaxed)) {
      }
      if (pending == 0) {
        return true;  // freeze: skip the fight step and preserve queued inputs
      }
      step_consumed_.fetch_add(1, std::memory_order_relaxed);  // this call consumes one step token
    }

    WriteInjectedInputs<G>(base);
    return false;
  }

 private:
  std::shared_ptr<const AppBridgeCallbacks> SnapshotCallbacks() const {
    std::lock_guard lock(callbacks_mutex_);
    return callbacks_;
  }

  mutable std::mutex callbacks_mutex_;
  std::shared_ptr<const AppBridgeCallbacks> callbacks_;
  std::atomic<bool> paused_{false};
  std::atomic<uint32_t> step_pending_{0};
  std::atomic<uint64_t> step_consumed_{0};

  mutable std::mutex input_mutex_;
  InputScriptQueue inputs_;

  std::mutex sim_mutex_;
  std::condition_variable sim_cv_;
  PendingSimCommand sim_pending_;
  uint64_t next_sim_generation_ = 0;  // guarded by sim_mutex_

  static void WriteInputWord(uint8_t* base, uint32_t table, uint32_t player, uint16_t word) {
    const uint32_t entry = table + player * netplay::kInputEntryStride;
    const uint32_t previous = LoadBE32(base, entry + netplay::kInputCurrentOffset);
    StoreBE<uint32_t>(base, entry + netplay::kInputCurrentOffset, static_cast<uint32_t>(word));
    StoreBE<uint32_t>(base, entry + netplay::kInputPreviousOffset, previous);
  }

  template <typename G>
  void WriteInjectedInputs(uint8_t* base) {
    std::lock_guard lock(input_mutex_);
    for (int side = 0; side < 2; ++side) {
      const std::optional<uint16_t> word = inputs_.PopFrame(side);
      if (!word) continue;
      const uint32_t tables[] = {G::kInputTable, G::kControllerInputTable};
      for (const uint32_t table : tables) WriteInputWord(base, table, uint32_t(side), *word);
    }
  }

  template <typename G>
  void ServicePendingCommand(PPCContext& ctx, uint8_t* base, const netplay::GuestCalls& calls) {
    PendingSimCommand cmd;
    {
      std::lock_guard lock(sim_mutex_);
      if (sim_pending_.kind == SimCommand::kNone) return;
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
        if (!cmd.ok) cmd.error = "restore failed (no active fight or bad blob)";
        break;
      case SimCommand::kChecksum:
        cmd.checksum = sim.Checksum();
        cmd.ok = true;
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
                            [this, generation] { return sim_pending_.done && sim_pending_.generation == generation; })) {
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
bool OnGameFightStep(PPCContext& ctx, uint8_t* base, const netplay::GuestCalls& calls) {
  auto bridge = g_bridge.load();
  if (!bridge) return false;
  return bridge->OnFightStep<G>(ctx, base, calls);
}

void OnGameFramePump() {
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
  // Wake any wait_until call BEFORE joining the LoopbackServer thread so Stop() never hangs.
  if (auto disp = g_dispatcher.load()) {
    disp->CancelWaiters();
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

template bool OnGameFightStep<netplay::Base013Netplay>(PPCContext&, uint8_t*, const netplay::GuestCalls&);
#if SSF2T_TITLE_UPDATE_IMAGE
template bool OnGameFightStep<netplay::TitleUpdate023Netplay>(PPCContext&, uint8_t*, const netplay::GuestCalls&);
#endif

}  // namespace ssf2t::test_rpc
