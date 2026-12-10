#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "test_rpc/contracts.h"
#include "test_rpc/event_bus.h"
#include "test_rpc/json_writer.h"
#include "test_rpc/snapshot_store.h"

namespace ssf2t::test_rpc {

struct RpcDispatcherConfig {
  std::string auth_token;  // If non-empty, every request must include matching top-level "token".
};

// Routes NDJSON JSON-RPC 2.0 requests to the Test RPC components and an IRuntimeBridge.
class RpcDispatcher {
 public:
  RpcDispatcher(IRuntimeBridge& bridge, RpcDispatcherConfig config = {});

  // Handles one JSON-RPC 2.0 NDJSON line and returns a JSON response string (or empty for notifications).
  std::string HandleLine(std::string_view line);

  // Called once per simulated/UI frame to feed StateDiffDetector and wake active wait_until callers.
  void OnFrameTick(const GameStateSnapshot& state);

  // Wakes any blocked wait_until call cleanly during shutdown.
  void CancelWaiters();

 private:
  std::string DispatchRequest(const RpcRequest& req);
  std::optional<std::string> HandleCoreMethod(const RpcRequest& req);
  std::optional<std::string> HandleSimControlMethod(const RpcRequest& req, const trg::update::json::Value* params);
  std::optional<std::string> HandleInputMethod(const RpcRequest& req, const trg::update::json::Value* params);
  std::string HandleWaitUntil(const RpcRequest& req, const trg::update::json::Value* params);
  std::optional<std::string> HandleEventMethod(const RpcRequest& req, const trg::update::json::Value* params);
  std::optional<std::string> HandleSnapshotMethod(const RpcRequest& req, const trg::update::json::Value* params);
  std::optional<std::string> HandleCvarAndMemoryMethod(const RpcRequest& req, const trg::update::json::Value* params);
  std::string HandleCaptureFrame(const RpcRequest& req, const trg::update::json::Value* params);

  IRuntimeBridge& bridge_;
  RpcDispatcherConfig config_;
  EventBus events_;
  std::mutex diff_mutex_;
  StateDiffDetector diff_detector_;
  SnapshotStore snapshots_;

  std::atomic<uint32_t> active_waiters_{0};
  std::mutex wait_mutex_;
  std::condition_variable wait_cv_;
  bool cancel_waiters_ = false;
  uint64_t tick_counter_ = 0;
  GameStateSnapshot last_tick_state_{};
};

}  // namespace ssf2t::test_rpc
