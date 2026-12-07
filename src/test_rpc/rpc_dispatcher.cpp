// JSON-RPC 2.0 NDJSON dispatcher wiring the Test RPC wire protocol
// to the Test RPC components (event bus, snapshot store, input scripting, PNG encoder,
// state serializer) and the live runtime via IRuntimeBridge.

#include "test_rpc/rpc_dispatcher.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "online/protocol.h"
#include "test_rpc/atomic_file.h"
#include "test_rpc/contracts.h"
#include "test_rpc/event_bus.h"
#include "test_rpc/input_script.h"
#include "test_rpc/json_writer.h"
#include "test_rpc/png_encoder.h"
#include "test_rpc/snapshot_store.h"
#include "test_rpc/state_reader.h"
#include "updater/json.h"

namespace ssf2t::test_rpc {
namespace {

using JsonValue = trg::update::json::Value;

constexpr std::string_view kMethodNames[] = {
    "ping",
    "get_capabilities",
    "get_build_info",
    "get_state",
    "pause",
    "resume",
    "step_frames",
    "queue_inputs",
    "send_macro",
    "send_ui_key",
    "clear_inputs",
    "get_input_queue",
    "wait_until",
    "get_events",
    "clear_events",
    "save_snapshot",
    "load_snapshot",
    "list_snapshots",
    "delete_snapshot",
    "get_checksum",
    "get_cvar",
    "set_cvar",
    "list_cvars",
    "read_guest_memory",
    "get_recent_logs",
    "capture_frame",
    "launcher_play",
    "request_quit",
};

constexpr uint64_t kMaxMemoryReadBytes = 65536;
constexpr uint64_t kMaxStepFrames = 3600;
constexpr uint64_t kDefaultWaitTimeoutMs = 5000;
constexpr uint64_t kMaxWaitTimeoutMs = 60000;

// ---------------------------------------------------------------------------
// Response & parameter extraction helpers
// ---------------------------------------------------------------------------

std::string InvalidParams(const RpcRequest& req, std::string_view message) {
  return FormatRpcError(req.raw_id, ErrorCode::kInvalidParams, message);
}

std::string MissingParam(const RpcRequest& req, std::string_view name) {
  return FormatRpcError(req.raw_id, ErrorCode::kInvalidParams,
                        "missing required parameter '" + std::string(name) + "'");
}

std::string InternalError(const RpcRequest& req, std::string_view message) {
  return FormatRpcError(req.raw_id, ErrorCode::kInternalError, message);
}

std::string SnapshotError(const RpcRequest& req, std::string_view prefix, std::string_view detail) {
  if (detail.empty()) return FormatRpcError(req.raw_id, ErrorCode::kSnapshotError, prefix);
  return FormatRpcError(req.raw_id, ErrorCode::kSnapshotError, std::string(prefix) + ": " + std::string(detail));
}

enum class FieldStatus { kMissing, kOk, kInvalid };

const JsonValue* ParamsAsObject(const RpcRequest& req, std::string& err) {
  if (!req.params.has_value()) return nullptr;
  if (!req.params->IsObject()) {
    err = "\"params\" must be a JSON object";
    return nullptr;
  }
  return &*req.params;
}

FieldStatus ReadStringField(const JsonValue* obj, std::string_view key, std::string& out, std::string& err) {
  if (obj == nullptr) return FieldStatus::kMissing;
  const JsonValue* value = obj->Find(key);
  if (value == nullptr) return FieldStatus::kMissing;
  if (!value->IsString()) {
    err = "parameter '" + std::string(key) + "' must be a string";
    return FieldStatus::kInvalid;
  }
  out = value->AsString();
  return FieldStatus::kOk;
}

FieldStatus ReadBoolField(const JsonValue* obj, std::string_view key, bool& out, std::string& err) {
  if (obj == nullptr) return FieldStatus::kMissing;
  const JsonValue* value = obj->Find(key);
  if (value == nullptr) return FieldStatus::kMissing;
  if (!value->IsBool()) {
    err = "parameter '" + std::string(key) + "' must be a boolean";
    return FieldStatus::kInvalid;
  }
  out = value->AsBool();
  return FieldStatus::kOk;
}

FieldStatus ReadUintField(const JsonValue* obj, std::string_view key, uint64_t& out, std::string& err) {
  if (obj == nullptr) return FieldStatus::kMissing;
  const JsonValue* value = obj->Find(key);
  if (value == nullptr) return FieldStatus::kMissing;
  const std::optional<int64_t> integer = value->AsInt64();
  if (!integer.has_value() || *integer < 0) {
    err = "parameter '" + std::string(key) + "' must be a non-negative integer";
    return FieldStatus::kInvalid;
  }
  out = static_cast<uint64_t>(*integer);
  return FieldStatus::kOk;
}

FieldStatus ReadIntField(const JsonValue* obj, std::string_view key, int64_t& out, std::string& err) {
  if (obj == nullptr) return FieldStatus::kMissing;
  const JsonValue* value = obj->Find(key);
  if (value == nullptr) return FieldStatus::kMissing;
  const std::optional<int64_t> integer = value->AsInt64();
  if (!integer.has_value()) {
    err = "parameter '" + std::string(key) + "' must be an integer";
    return FieldStatus::kInvalid;
  }
  out = *integer;
  return FieldStatus::kOk;
}

bool FitsUint32(uint64_t value, std::string_view key, std::string& err) {
  if (value > std::numeric_limits<uint32_t>::max()) {
    err = "parameter '" + std::string(key) + "' is out of the supported range";
    return false;
  }
  return true;
}

bool ReadRequiredStringField(const RpcRequest& req, const JsonValue* params, std::string_view key, std::string& out,
                             std::string& out_error_response) {
  std::string err;
  const FieldStatus status = ReadStringField(params, key, out, err);
  if (status == FieldStatus::kInvalid) {
    out_error_response = InvalidParams(req, err);
    return false;
  }
  if (status == FieldStatus::kMissing) {
    out_error_response = MissingParam(req, key);
    return false;
  }
  return true;
}

bool ReadRequiredSideAndFacing(const RpcRequest& req, const JsonValue* params, IRuntimeBridge& bridge, int& out_side,
                               bool& out_facing_right, std::string& out_error_response) {
  std::string err;
  int64_t side_value = 0;
  const FieldStatus side_status = ReadIntField(params, "side", side_value, err);
  if (side_status == FieldStatus::kInvalid) {
    out_error_response = InvalidParams(req, err);
    return false;
  }
  if (side_status == FieldStatus::kMissing) {
    out_error_response = MissingParam(req, "side");
    return false;
  }
  if (side_value != 0 && side_value != 1) {
    out_error_response = InvalidParams(req, "parameter 'side' must be 0 or 1");
    return false;
  }
  out_side = static_cast<int>(side_value);

  const FieldStatus facing_status = ReadBoolField(params, "facing_right", out_facing_right, err);
  if (facing_status == FieldStatus::kInvalid) {
    out_error_response = InvalidParams(req, err);
    return false;
  }
  if (facing_status == FieldStatus::kMissing) {
    out_facing_right = bridge.ReadState().fighters[static_cast<size_t>(out_side)].facing_right;
  }
  return true;
}

bool ParseInputStep(const JsonValue& step, bool facing_right, InputHoldStep& out_step, std::string& err) {
  if (!step.IsObject()) {
    err = "each entry of 'steps' must be an object";
    return false;
  }

  uint64_t frames_u64 = 1;
  const FieldStatus frames_status = ReadUintField(&step, "frames", frames_u64, err);
  if (frames_status == FieldStatus::kInvalid) return false;
  if (frames_status == FieldStatus::kOk &&
      !FitsUint32(frames_u64, "frames", err)) {
    return false;
  }

  uint16_t word = 0;
  if (const JsonValue* tokens_value = step.Find("tokens")) {
    if (!tokens_value->IsArray()) {
      err = "'tokens' must be an array of strings";
      return false;
    }
    std::vector<std::string> tokens;
    tokens.reserve(tokens_value->AsArray().size());
    for (const JsonValue& token : tokens_value->AsArray()) {
      if (!token.IsString()) {
        err = "input tokens must be strings";
        return false;
      }
      tokens.push_back(token.AsString());
    }
    const std::optional<uint16_t> parsed = ParseInputTokens(tokens, facing_right, &err);
    if (!parsed.has_value()) {
      if (err.empty()) err = "invalid input tokens";
      return false;
    }
    word = *parsed;
  } else if (const JsonValue* word_value = step.Find("word")) {
    const std::optional<int64_t> raw = word_value->AsInt64();
    if (!raw.has_value() || *raw < 0) {
      err = "parameter 'word' must be a non-negative integer";
      return false;
    }
    if (*raw > 0xFFFF) {
      err = "parameter 'word' must fit in 16 bits";
      return false;
    }
    word = static_cast<uint16_t>(*raw);
  } else {
    err = "each step requires either 'tokens' or 'word'";
    return false;
  }

  out_step = InputHoldStep{word, static_cast<uint32_t>(frames_u64)};
  return true;
}

bool ScreenKindFromName(std::string_view name, ScreenKind* out) {
  static constexpr ScreenKind kAllKinds[] = {
      ScreenKind::kLauncher,  ScreenKind::kMenu,        ScreenKind::kCharacterSelect,
      ScreenKind::kVsScreen,  ScreenKind::kFightIntro,  ScreenKind::kFightActive,
      ScreenKind::kRoundOver, ScreenKind::kMatchOver,   ScreenKind::kUnknown,
  };
  for (const ScreenKind kind : kAllKinds) {
    if (name == ScreenKindName(kind)) {
      *out = kind;
      return true;
    }
  }
  return false;
}

std::string QueueInputsResultJson(uint64_t queued_frames, size_t pending_frames) {
  JsonWriter writer;
  writer.BeginObject();
  writer.Key("queued_frames");
  writer.Uint(queued_frames);
  writer.Key("pending_frames");
  writer.Uint(pending_frames);
  writer.EndObject();
  return writer.Take();
}

void WriteSnapshotInfo(JsonWriter& writer, const SnapshotInfo& info) {
  writer.BeginObject();
  writer.Key("name");
  writer.String(info.name);
  writer.Key("guest");
  writer.String(GuestImageName(info.guest));
  writer.Key("checksum");
  writer.Uint(info.checksum);
  writer.Key("bytes");
  writer.Uint(info.payload_bytes);
  writer.EndObject();
}

void WriteCvarEntry(JsonWriter& writer, std::string_view name, std::string_view value) {
  writer.BeginObject();
  writer.Key("name");
  writer.String(name);
  writer.Key("value");
  writer.String(value);
  writer.EndObject();
}

struct ScopedWaiterCount {
  std::atomic<uint32_t>& counter;
  explicit ScopedWaiterCount(std::atomic<uint32_t>& c) : counter(c) {
    counter.fetch_add(1, std::memory_order_acq_rel);
  }
  ~ScopedWaiterCount() { counter.fetch_sub(1, std::memory_order_acq_rel); }
};

}  // namespace

// ---------------------------------------------------------------------------
// RpcDispatcher
// ---------------------------------------------------------------------------

RpcDispatcher::RpcDispatcher(IRuntimeBridge& bridge, RpcDispatcherConfig config)
    : bridge_(bridge), config_(std::move(config)), events_(256) {}

std::string RpcDispatcher::HandleLine(std::string_view line) {
  const RpcParseResult parsed = ParseRpcRequest(line);
  if (!parsed.request.has_value()) {
    return FormatRpcError(parsed.raw_id, parsed.error_code, parsed.error_message);
  }

  const RpcRequest& req = *parsed.request;
  if (!config_.auth_token.empty() && req.token != config_.auth_token) {
    return FormatRpcError(req.raw_id, ErrorCode::kUnauthorized, "unauthorized");
  }

  const std::string response = DispatchRequest(req);
  return req.has_id ? response : std::string();
}

std::string RpcDispatcher::DispatchRequest(const RpcRequest& req) {
  std::string params_error;
  const JsonValue* params = ParamsAsObject(req, params_error);
  if (!params_error.empty()) {
    return InvalidParams(req, params_error);
  }

  if (auto r = HandleCoreMethod(req)) return std::move(*r);
  if (auto r = HandleSimControlMethod(req, params)) return std::move(*r);
  if (auto r = HandleInputMethod(req, params)) return std::move(*r);
  if (req.method == "wait_until") return HandleWaitUntil(req, params);
  if (auto r = HandleEventMethod(req, params)) return std::move(*r);
  if (auto r = HandleSnapshotMethod(req, params)) return std::move(*r);
  if (auto r = HandleCvarAndMemoryMethod(req, params)) return std::move(*r);
  if (req.method == "capture_frame") return HandleCaptureFrame(req, params);

  return FormatRpcError(req.raw_id, ErrorCode::kMethodNotFound, "unknown method: " + req.method);
}

std::optional<std::string> RpcDispatcher::HandleCoreMethod(const RpcRequest& req) {
  if (req.method == "ping") {
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("pong");
    writer.Bool(true);
    writer.Key("protocol_version");
    writer.Int(kProtocolVersion);
    writer.EndObject();
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  if (req.method == "get_capabilities") {
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("protocol_version");
    writer.Int(kProtocolVersion);
    writer.Key("methods");
    writer.BeginArray();
    for (const std::string_view name : kMethodNames) {
      writer.String(name);
    }
    writer.EndArray();
    writer.EndObject();
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  if (req.method == "get_build_info") {
    const BuildInfo info = bridge_.GetBuildInfo();
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("product");
    writer.String(info.product);
    writer.Key("version");
    writer.String(info.version);
    writer.Key("build_config");
    writer.String(info.build_config);
    writer.Key("guest");
    writer.String(GuestImageName(info.guest));
    writer.Key("pid");
    writer.Uint(info.pid);
    writer.Key("uptime_ms");
    writer.Uint(info.uptime_ms);
    writer.EndObject();
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  if (req.method == "get_state") {
    return FormatRpcResult(req.raw_id, SerializeGameStateJson(bridge_.ReadState()));
  }

  if (req.method == "launcher_play") {
    std::string launch_error;
    if (!bridge_.TriggerLauncherPlay(&launch_error)) {
      return InternalError(req, launch_error.empty() ? "launcher play failed" : launch_error);
    }
    return FormatRpcResult(req.raw_id, R"({"triggered":true})");
  }

  if (req.method == "request_quit") {
    bridge_.RequestQuit();
    return FormatRpcResult(req.raw_id, R"({"quitting":true})");
  }

  return std::nullopt;
}

std::optional<std::string> RpcDispatcher::HandleSimControlMethod(const RpcRequest& req, const JsonValue* params) {
  if (req.method == "pause" || req.method == "resume") {
    const bool paused = (req.method == "pause");
    bridge_.SetPaused(paused);
    return FormatRpcResult(req.raw_id, paused ? R"({"paused":true})" : R"({"paused":false})");
  }

  if (req.method == "step_frames") {
    std::string err;
    uint64_t count = 1;
    if (ReadUintField(params, "count", count, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }
    if (count < 1 || count > kMaxStepFrames) {
      return InvalidParams(req, "parameter 'count' must be between 1 and 3600");
    }
    GameStateSnapshot state{};
    bridge_.StepFrames(static_cast<uint32_t>(count), &state);
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("stepped");
    writer.Uint(count);
    writer.Key("state");
    writer.RawValue(SerializeGameStateJson(state));
    writer.EndObject();
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  return std::nullopt;
}

std::optional<std::string> RpcDispatcher::HandleInputMethod(const RpcRequest& req, const JsonValue* params) {
  std::string err;

  if (req.method == "queue_inputs") {
    int side = 0;
    bool facing_right = true;
    std::string side_err;
    if (!ReadRequiredSideAndFacing(req, params, bridge_, side, facing_right, side_err)) {
      return side_err;
    }

    const JsonValue* steps_value = params == nullptr ? nullptr : params->Find("steps");
    if (steps_value == nullptr) return MissingParam(req, "steps");
    if (!steps_value->IsArray()) return InvalidParams(req, "parameter 'steps' must be an array");

    bool replace = false;
    if (ReadBoolField(params, "replace", replace, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }

    std::vector<InputHoldStep> steps;
    steps.reserve(steps_value->AsArray().size());
    uint64_t total_frames = 0;
    for (const JsonValue& step_json : steps_value->AsArray()) {
      InputHoldStep step{};
      if (!ParseInputStep(step_json, facing_right, step, err)) {
        return InvalidParams(req, err);
      }
      if (step.frames > 0) {
        steps.push_back(step);
        total_frames += step.frames;
      }
    }

    if (!bridge_.QueueFightInputs(side, steps, replace)) {
      return InternalError(req, "queue_inputs failed");
    }
    return FormatRpcResult(req.raw_id, QueueInputsResultJson(total_frames, bridge_.PendingFightInputFrames(side)));
  }

  if (req.method == "send_macro") {
    int side = 0;
    bool facing_right = true;
    std::string side_err;
    if (!ReadRequiredSideAndFacing(req, params, bridge_, side, facing_right, side_err)) {
      return side_err;
    }

    std::string macro;
    if (!ReadRequiredStringField(req, params, "macro", macro, err)) return err;

    std::string button;
    if (ReadStringField(params, "button", button, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }

    uint64_t charge_frames = 0;
    if (ReadUintField(params, "charge_frames", charge_frames, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }
    if (!FitsUint32(charge_frames, "charge_frames", err)) {
      return InvalidParams(req, err);
    }

    uint64_t step_frames = 2;
    if (ReadUintField(params, "step_frames", step_frames, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }
    if (!FitsUint32(step_frames, "step_frames", err)) {
      return InvalidParams(req, err);
    }

    bool replace = false;
    if (ReadBoolField(params, "replace", replace, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }

    std::string compile_error;
    const std::optional<std::vector<InputHoldStep>> steps = CompileMotionMacro(
        macro, button, facing_right, static_cast<uint32_t>(charge_frames), static_cast<uint32_t>(step_frames),
        &compile_error);
    if (!steps.has_value()) {
      return InvalidParams(req, compile_error.empty() ? "macro compilation failed" : compile_error);
    }

    uint64_t total_frames = 0;
    for (const InputHoldStep& step : *steps) total_frames += step.frames;
    if (!bridge_.QueueFightInputs(side, *steps, replace)) {
      return InternalError(req, "send_macro failed");
    }
    return FormatRpcResult(req.raw_id, QueueInputsResultJson(total_frames, bridge_.PendingFightInputFrames(side)));
  }

  if (req.method == "send_ui_key") {
    std::string key;
    if (!ReadRequiredStringField(req, params, "key", key, err)) return err;
    if (key.empty()) return InvalidParams(req, "parameter 'key' must not be empty");

    uint64_t hold_frames = 2;
    if (ReadUintField(params, "hold_frames", hold_frames, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }
    if (!FitsUint32(hold_frames, "hold_frames", err)) {
      return InvalidParams(req, err);
    }

    if (!bridge_.SendUiKey(key, static_cast<uint32_t>(hold_frames))) {
      return InternalError(req, "send_ui_key failed");
    }
    return FormatRpcResult(req.raw_id, R"({"sent":true})");
  }

  if (req.method == "clear_inputs") {
    int64_t side = -1;
    if (ReadIntField(params, "side", side, err) == FieldStatus::kInvalid) return InvalidParams(req, err);
    if (side < -1 || side > 1) return InvalidParams(req, "parameter 'side' must be -1, 0 or 1");
    bridge_.ClearFightInputs(static_cast<int>(side));
    return FormatRpcResult(req.raw_id, R"({"cleared":true})");
  }

  if (req.method == "get_input_queue") {
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("p1_pending_frames");
    writer.Uint(bridge_.PendingFightInputFrames(0));
    writer.Key("p2_pending_frames");
    writer.Uint(bridge_.PendingFightInputFrames(1));
    writer.EndObject();
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  return std::nullopt;
}

std::string RpcDispatcher::HandleWaitUntil(const RpcRequest& req, const JsonValue* params) {
  std::string err;
  WaitPredicate predicate;

  std::string screen_name;
  switch (ReadStringField(params, "screen", screen_name, err)) {
    case FieldStatus::kInvalid: return InvalidParams(req, err);
    case FieldStatus::kOk: {
      ScreenKind screen = ScreenKind::kUnknown;
      if (!ScreenKindFromName(screen_name, &screen)) {
        return InvalidParams(req, "parameter 'screen' is not a known screen name");
      }
      predicate.screen = screen;
      break;
    }
    case FieldStatus::kMissing: break;
  }

  bool flag = false;
  switch (ReadBoolField(params, "fight_active", flag, err)) {
    case FieldStatus::kInvalid: return InvalidParams(req, err);
    case FieldStatus::kOk: predicate.fight_active = flag; break;
    case FieldStatus::kMissing: break;
  }
  switch (ReadBoolField(params, "modal_open", flag, err)) {
    case FieldStatus::kInvalid: return InvalidParams(req, err);
    case FieldStatus::kOk: predicate.modal_open = flag; break;
    case FieldStatus::kMissing: break;
  }

  uint64_t min_frame = 0;
  switch (ReadUintField(params, "min_frame", min_frame, err)) {
    case FieldStatus::kInvalid: return InvalidParams(req, err);
    case FieldStatus::kOk:
      if (!FitsUint32(min_frame, "min_frame", err)) {
        return InvalidParams(req, err);
      }
      predicate.min_frame = static_cast<uint32_t>(min_frame);
      break;
    case FieldStatus::kMissing: break;
  }

  int64_t side = 0;
  switch (ReadIntField(params, "side", side, err)) {
    case FieldStatus::kInvalid: return InvalidParams(req, err);
    case FieldStatus::kOk:
      if (side != 0 && side != 1) return InvalidParams(req, "parameter 'side' must be 0 or 1");
      predicate.fighter_side = static_cast<int>(side);
      break;
    case FieldStatus::kMissing: break;
  }

  std::string move_label;
  switch (ReadStringField(params, "move_label", move_label, err)) {
    case FieldStatus::kInvalid: return InvalidParams(req, err);
    case FieldStatus::kOk: predicate.move_label = std::move(move_label); break;
    case FieldStatus::kMissing: break;
  }

  int64_t min_wins = 0;
  switch (ReadIntField(params, "min_round_wins", min_wins, err)) {
    case FieldStatus::kInvalid: return InvalidParams(req, err);
    case FieldStatus::kOk: predicate.min_round_wins = static_cast<int>(min_wins); break;
    case FieldStatus::kMissing: break;
  }

  uint64_t timeout_ms = kDefaultWaitTimeoutMs;
  if (ReadUintField(params, "timeout_ms", timeout_ms, err) == FieldStatus::kInvalid) {
    return InvalidParams(req, err);
  }
  if (timeout_ms > kMaxWaitTimeoutMs) timeout_ms = kMaxWaitTimeoutMs;

  // Fast path: check current state before registering a waiter.
  GameStateSnapshot observed = bridge_.ReadState();
  bool matched = MatchesPredicate(observed, predicate);

  if (!matched) {
    ScopedWaiterCount waiter_guard(active_waiters_);
    // Re-check once after registering waiter so we never miss a tick that raced us.
    observed = bridge_.ReadState();
    matched = MatchesPredicate(observed, predicate);
    if (!matched) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
      std::unique_lock<std::mutex> lock(wait_mutex_);
      uint64_t seen_ticks = tick_counter_;
      while (!matched && !cancel_waiters_) {
        if (tick_counter_ != seen_ticks) {
          seen_ticks = tick_counter_;
          observed = last_tick_state_;
          matched = MatchesPredicate(observed, predicate);
          if (matched) break;
        }
        if (wait_cv_.wait_until(lock, deadline) == std::cv_status::timeout &&
            std::chrono::steady_clock::now() >= deadline) {
          break;
        }
      }
    }
  }

  JsonWriter writer;
  writer.BeginObject();
  writer.Key("matched");
  writer.Bool(matched);
  writer.Key("state");
  writer.RawValue(SerializeGameStateJson(observed));
  writer.EndObject();
  return FormatRpcResult(req.raw_id, writer.Take());
}

std::optional<std::string> RpcDispatcher::HandleEventMethod(const RpcRequest& req, const JsonValue* params) {
  if (req.method == "get_events") {
    std::string err;
    uint64_t since_seq = 0;
    if (ReadUintField(params, "since_seq", since_seq, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }
    uint64_t max_count = 0;
    if (ReadUintField(params, "max_count", max_count, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }

    const std::vector<EventRecord> events = events_.Since(since_seq, static_cast<size_t>(max_count));
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("latest_seq");
    writer.Uint(events_.LatestSeq());
    writer.Key("events");
    writer.BeginArray();
    for (const EventRecord& event : events) {
      writer.BeginObject();
      writer.Key("seq");
      writer.Uint(event.seq);
      writer.Key("frame");
      writer.Uint(event.frame);
      writer.Key("type");
      writer.String(event.type);
      writer.Key("side");
      writer.Int(event.side);
      writer.Key("detail");
      writer.String(event.detail);
      writer.Key("previous");
      writer.String(event.previous);
      writer.EndObject();
    }
    writer.EndArray();
    writer.EndObject();
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  if (req.method == "clear_events") {
    events_.Clear();
    return FormatRpcResult(req.raw_id, R"({"cleared":true})");
  }

  return std::nullopt;
}

std::optional<std::string> RpcDispatcher::HandleSnapshotMethod(const RpcRequest& req, const JsonValue* params) {
  std::string err;

  if (req.method == "save_snapshot") {
    std::string name;
    if (!ReadRequiredStringField(req, params, "name", name, err)) return err;
    if (!SnapshotStore::IsValidName(name)) {
      return InvalidParams(req, "parameter 'name' is not a valid snapshot name");
    }

    std::string path;
    if (ReadStringField(params, "path", path, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }

    const GuestImageKind guest = bridge_.ReadState().guest;
    std::vector<uint8_t> blob;
    uint32_t checksum = 0;
    std::string capture_error;
    if (!bridge_.CaptureLiveSnapshot(blob, &checksum, &capture_error)) {
      return SnapshotError(req, "snapshot capture failed", capture_error);
    }

    const size_t blob_bytes = blob.size();
    if (!path.empty()) {
      std::string file_error;
      if (!SnapshotStore::SaveToFile(path, guest, checksum, blob, &file_error)) {
        return SnapshotError(req, "failed saving snapshot file", file_error);
      }
    }

    std::string store_error;
    if (!snapshots_.Put(name, guest, checksum, std::move(blob), &store_error)) {
      return SnapshotError(req, "failed storing snapshot", store_error);
    }

    JsonWriter writer;
    WriteSnapshotInfo(writer, SnapshotInfo{name, guest, checksum, blob_bytes});
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  if (req.method == "load_snapshot") {
    std::string name;
    const FieldStatus name_status = ReadStringField(params, "name", name, err);
    if (name_status == FieldStatus::kInvalid) return InvalidParams(req, err);
    std::string path;
    if (ReadStringField(params, "path", path, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }
    if (name_status == FieldStatus::kMissing && path.empty()) {
      return InvalidParams(req, "either 'name' or 'path' is required");
    }

    const GuestImageKind guest = bridge_.ReadState().guest;
    std::shared_ptr<const StoredSnapshot> stored;
    std::string load_error;
    if (!path.empty()) {
      stored = SnapshotStore::LoadFromFile(path, guest, &load_error);
      if (!stored) {
        return SnapshotError(req, "failed loading snapshot file", load_error);
      }
    } else {
      stored = snapshots_.Get(name, guest, &load_error);
      if (!stored) {
        return FormatRpcError(req.raw_id, ErrorCode::kNotAvailable,
                              load_error.empty() ? "snapshot not available" : load_error);
      }
    }

    std::string restore_error;
    if (!bridge_.RestoreLiveSnapshot(stored->blob, &restore_error)) {
      return SnapshotError(req, "failed restoring snapshot", restore_error);
    }

    JsonWriter writer;
    writer.BeginObject();
    writer.Key("loaded");
    writer.Bool(true);
    writer.Key("checksum");
    writer.Uint(stored->info.checksum);
    writer.EndObject();
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  if (req.method == "list_snapshots") {
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("snapshots");
    writer.BeginArray();
    for (const SnapshotInfo& info : snapshots_.List()) {
      WriteSnapshotInfo(writer, info);
    }
    writer.EndArray();
    writer.EndObject();
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  if (req.method == "delete_snapshot") {
    std::string name;
    if (!ReadRequiredStringField(req, params, "name", name, err)) return err;
    return FormatRpcResult(req.raw_id, snapshots_.Delete(name) ? R"({"deleted":true})" : R"({"deleted":false})");
  }

  if (req.method == "get_checksum") {
    const std::optional<uint32_t> checksum = bridge_.ComputeFightChecksum();
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("available");
    writer.Bool(checksum.has_value());
    writer.Key("checksum");
    writer.Uint(checksum.value_or(0));
    writer.EndObject();
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  return std::nullopt;
}

std::optional<std::string> RpcDispatcher::HandleCvarAndMemoryMethod(const RpcRequest& req, const JsonValue* params) {
  std::string err;

  if (req.method == "get_cvar") {
    std::string name;
    if (!ReadRequiredStringField(req, params, "name", name, err)) return err;
    const std::optional<std::string> value = bridge_.GetCvar(name);
    if (!value.has_value()) {
      return FormatRpcError(req.raw_id, ErrorCode::kNotAvailable, "unknown cvar: " + name);
    }
    JsonWriter writer;
    WriteCvarEntry(writer, name, *value);
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  if (req.method == "set_cvar") {
    std::string name;
    if (!ReadRequiredStringField(req, params, "name", name, err)) return err;
    std::string value;
    if (!ReadRequiredStringField(req, params, "value", value, err)) return err;

    std::string set_error;
    if (!bridge_.SetCvar(name, value, &set_error)) {
      return InternalError(req, set_error.empty() ? "set_cvar failed" : set_error);
    }
    JsonWriter writer;
    WriteCvarEntry(writer, name, value);
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  if (req.method == "list_cvars") {
    std::string prefix;
    if (ReadStringField(params, "prefix", prefix, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("cvars");
    writer.BeginArray();
    for (const auto& [name, value] : bridge_.ListCvars(prefix)) {
      WriteCvarEntry(writer, name, value);
    }
    writer.EndArray();
    writer.EndObject();
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  if (req.method == "read_guest_memory") {
    uint64_t address = 0;
    const FieldStatus addr_status = ReadUintField(params, "address", address, err);
    if (addr_status == FieldStatus::kInvalid) return InvalidParams(req, err);
    if (addr_status == FieldStatus::kMissing) return MissingParam(req, "address");

    uint64_t length = 0;
    const FieldStatus len_status = ReadUintField(params, "length", length, err);
    if (len_status == FieldStatus::kInvalid) return InvalidParams(req, err);
    if (len_status == FieldStatus::kMissing) return MissingParam(req, "length");

    if (address > std::numeric_limits<uint32_t>::max()) {
      return InvalidParams(req, "parameter 'address' must fit in 32 bits");
    }
    if (length < 1 || length > kMaxMemoryReadBytes) {
      return InvalidParams(req, "parameter 'length' must be between 1 and 65536");
    }

    std::vector<uint8_t> bytes;
    std::string read_error;
    if (!bridge_.ReadGuestMemory(static_cast<uint32_t>(address), static_cast<uint32_t>(length), bytes, &read_error)) {
      return FormatRpcError(req.raw_id, ErrorCode::kOutOfBounds,
                            read_error.empty() ? "failed reading guest memory" : read_error);
    }

    JsonWriter writer;
    writer.BeginObject();
    writer.Key("address");
    writer.Uint(address);
    writer.Key("length");
    writer.Uint(length);
    writer.Key("hex");
    writer.String(online::HexOf(bytes));
    writer.EndObject();
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  if (req.method == "get_recent_logs") {
    uint64_t max_lines = 50;
    if (ReadUintField(params, "max_lines", max_lines, err) == FieldStatus::kInvalid) {
      return InvalidParams(req, err);
    }
    max_lines = std::min<uint64_t>(max_lines, 1000);
    JsonWriter writer;
    writer.BeginObject();
    writer.Key("lines");
    writer.BeginArray();
    for (const std::string& line : bridge_.GetRecentLogs(static_cast<size_t>(max_lines))) {
      writer.String(line);
    }
    writer.EndArray();
    writer.EndObject();
    return FormatRpcResult(req.raw_id, writer.Take());
  }

  return std::nullopt;
}

std::string RpcDispatcher::HandleCaptureFrame(const RpcRequest& req, const JsonValue* params) {
  std::string err;
  FrameImage image{};
  std::string capture_error;
  if (!bridge_.CaptureFrame(image, &capture_error)) {
    return InternalError(req, capture_error.empty() ? "frame capture failed" : capture_error);
  }

  const JsonValue* crop = params == nullptr ? nullptr : params->Find("crop");
  if (crop != nullptr && !crop->IsNull()) {
    if (!crop->IsObject()) return InvalidParams(req, "parameter 'crop' must be an object");
    CropRect rect{};
    struct CropField {
      std::string_view key;
      uint32_t* target;
    } fields[] = {{"x", &rect.x}, {"y", &rect.y}, {"width", &rect.width}, {"height", &rect.height}};
    for (const CropField& field : fields) {
      uint64_t value = 0;
      const FieldStatus status = ReadUintField(crop, field.key, value, err);
      if (status == FieldStatus::kMissing) return MissingParam(req, field.key);
      if (status == FieldStatus::kInvalid) return InvalidParams(req, err);
      if (!FitsUint32(value, field.key, err)) {
        return InvalidParams(req, err);
      }
      *field.target = static_cast<uint32_t>(value);
    }
    std::string crop_error;
    std::optional<FrameImage> cropped = CropFrame(image, rect, &crop_error);
    if (!cropped.has_value()) {
      return InvalidParams(req, crop_error.empty() ? "invalid crop rectangle" : crop_error);
    }
    image = std::move(*cropped);
  }

  std::string output_path;
  if (ReadStringField(params, "output_path", output_path, err) == FieldStatus::kInvalid) {
    return InvalidParams(req, err);
  }
  bool include_base64 = true;
  if (ReadBoolField(params, "include_base64", include_base64, err) == FieldStatus::kInvalid) {
    return InvalidParams(req, err);
  }

  std::vector<uint8_t> png;
  std::string encode_error;
  if (!EncodePng(image, png, &encode_error)) {
    return InternalError(req, encode_error.empty() ? "PNG encoding failed" : encode_error);
  }

  if (!output_path.empty()) {
    std::string write_error;
    if (!WriteFileAtomic(output_path, png.data(), png.size(), nullptr, 0, &write_error)) {
      return InternalError(req, write_error);
    }
  }

  JsonWriter writer;
  writer.BeginObject();
  writer.Key("width");
  writer.Uint(image.width);
  writer.Key("height");
  writer.Uint(image.height);
  writer.Key("bytes");
  writer.Uint(png.size());
  if (include_base64) {
    writer.Key("png_base64");
    writer.String(Base64Encode(png));
  }
  writer.EndObject();
  return FormatRpcResult(req.raw_id, writer.Take());
}

void RpcDispatcher::OnFrameTick(const GameStateSnapshot& state) {
  {
    std::lock_guard<std::mutex> lock(diff_mutex_);
    diff_detector_.Observe(state, events_);
  }
  if (active_waiters_.load(std::memory_order_acquire) == 0) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(wait_mutex_);
    last_tick_state_ = state;
    ++tick_counter_;
  }
  wait_cv_.notify_all();
}

void RpcDispatcher::CancelWaiters() {
  {
    std::lock_guard<std::mutex> lock(wait_mutex_);
    cancel_waiters_ = true;
  }
  wait_cv_.notify_all();
}

}  // namespace ssf2t::test_rpc
