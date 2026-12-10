#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "updater/json.h"

namespace ssf2t::test_rpc {

// Escapes and wraps `text` in double quotes as a valid RFC 8259 JSON string.
std::string JsonQuote(std::string_view text);

// Minimal deterministic JSON builder.
class JsonWriter {
 public:
  void BeginObject();
  void EndObject();
  void BeginArray();
  void EndArray();

  void Key(std::string_view name);

  void Null();
  void Bool(bool value);
  void Int(int64_t value);
  void Uint(uint64_t value);
  void Double(double value);
  void String(std::string_view value);
  // Appends an already-valid raw JSON fragment (object, array, or scalar).
  void RawValue(std::string_view raw_json);

  std::string Take() { return std::move(out_); }

 private:
  void BeforeValue();

  std::string out_;
  // Active container stack: each frame tracks object vs array and comma/colon state.
  struct Frame {
    bool is_object = false;
    bool has_elements = false;
    bool expecting_value = false;
  };
  std::vector<Frame> stack_;
};

// Parsed JSON-RPC 2.0 request envelope.
struct RpcRequest {
  // Raw JSON encoding of the request `id` (e.g. "1", "\"abc\"", "null"), or empty if notification (no id).
  std::string raw_id;
  bool has_id = false;
  std::string method;
  std::optional<trg::update::json::Value> params;
  std::string token;  // Optional top-level "token" field for loopback auth.
};

struct RpcParseResult {
  std::optional<RpcRequest> request;
  int error_code = 0;
  std::string error_message;
  std::string raw_id = "null";
};

// Parses one NDJSON line as a JSON-RPC 2.0 request.
// Enforces {"jsonrpc":"2.0", "method":"<non-empty string>", optional "id" (string|number|null), optional "params" (object|array)}.
RpcParseResult ParseRpcRequest(std::string_view line);

// Formats a JSON-RPC 2.0 success response. `result_json` must be valid raw JSON.
std::string FormatRpcResult(std::string_view raw_id, std::string_view result_json);

// Formats a JSON-RPC 2.0 error response.
std::string FormatRpcError(std::string_view raw_id, int code, std::string_view message,
                           std::string_view data_json = {});

}  // namespace ssf2t::test_rpc
