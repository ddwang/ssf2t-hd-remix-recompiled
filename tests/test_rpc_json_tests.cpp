// Authoritative conformance tests for src/test_rpc/json_writer.{h,cpp} (W1-json).
// Workers must NOT weaken or delete checks in this file.

#include <cmath>
#include <cstdio>
#include <string>

#include "test_rpc/contracts.h"
#include "test_rpc/json_writer.h"
#include "updater/json.h"

namespace {

using namespace ssf2t::test_rpc;
namespace json = trg::update::json;

int g_failures = 0;

void Check(bool cond, const char* what) {
  if (cond) return;
  std::printf("FAIL: %s\n", what);
  ++g_failures;
}

void TestQuoteAndEscaping() {
  Check(JsonQuote("hello") == "\"hello\"", "plain string quote");
  Check(JsonQuote("a\"b\\c\nd\re\tf") == "\"a\\\"b\\\\c\\nd\\re\\tf\"", "escape quotes/backslash/whitespace");
  const std::string ctrl = JsonQuote(std::string(1, '\x01'));
  Check(ctrl == "\"\\u0001\"", "control char escaped as \\u00XX");
  const auto parsed = json::Parse(JsonQuote("line1\n\"quoted\"\\path\t\x07"));
  Check(parsed.has_value() && parsed->IsString(), "quoted string round-trips via updater::json::Parse");
  if (parsed && parsed->IsString()) {
    Check(parsed->AsString() == "line1\n\"quoted\"\\path\t\x07", "round-trip content exact");
  }
}

void TestJsonWriterRoundTrip() {
  JsonWriter w;
  w.BeginObject();
  w.Key("null_val");
  w.Null();
  w.Key("flag_t");
  w.Bool(true);
  w.Key("flag_f");
  w.Bool(false);
  w.Key("neg");
  w.Int(-42);
  w.Key("big");
  w.Uint(123456789012ULL);
  w.Key("dbl");
  w.Double(3.5);
  w.Key("str");
  w.String("ryu \"hadoken\"");
  w.Key("arr");
  w.BeginArray();
  w.Int(1);
  w.String("two");
  w.BeginObject();
  w.Key("nested");
  w.Bool(true);
  w.EndObject();
  w.EndArray();
  w.Key("raw");
  w.RawValue("{\"ok\":true}");
  w.EndObject();

  std::string err;
  const auto parsed = json::Parse(w.Take(), &err);
  Check(parsed.has_value() && parsed->IsObject(), "JsonWriter output parses cleanly");
  if (!parsed || !parsed->IsObject()) return;
  Check(parsed->Find("null_val") && parsed->Find("null_val")->IsNull(), "null_val");
  Check(parsed->Find("flag_t") && parsed->Find("flag_t")->AsBool() == true, "flag_t");
  Check(parsed->Find("flag_f") && parsed->Find("flag_f")->AsBool() == false, "flag_f");
  Check(parsed->Find("neg") && parsed->Find("neg")->AsInt64() == -42, "neg");
  Check(parsed->Find("big") && parsed->Find("big")->AsInt64() == 123456789012LL, "big");
  Check(parsed->Find("dbl") && std::abs(parsed->Find("dbl")->AsNumber() - 3.5) < 1e-6, "dbl");
  Check(parsed->Find("str") && parsed->Find("str")->AsString() == "ryu \"hadoken\"", "str");
  const auto* arr = parsed->Find("arr");
  Check(arr && arr->IsArray() && arr->AsArray().size() == 3, "array size 3");
  Check(arr && arr->At(0)->AsInt64() == 1, "array[0]");
  Check(arr && arr->At(1)->AsString() == "two", "array[1]");
  Check(arr && arr->At(2)->Find("nested")->AsBool() == true, "array[2].nested");
  const auto* raw = parsed->Find("raw");
  Check(raw && raw->IsObject() && raw->Find("ok")->AsBool() == true, "raw object");
}

void TestJsonWriterNonFiniteDouble() {
  JsonWriter w;
  w.BeginArray();
  w.Double(std::nan(""));
  w.Double(INFINITY);
  w.EndArray();
  const auto parsed = json::Parse(w.Take());
  Check(parsed.has_value() && parsed->IsArray() && parsed->AsArray().size() == 2,
        "NaN/Inf serialized as valid JSON (null)");
  if (parsed && parsed->IsArray() && parsed->AsArray().size() == 2) {
    Check(parsed->At(0)->IsNull() && parsed->At(1)->IsNull(), "NaN and Inf become null");
  }
}

void TestParseRpcRequests() {
  // Valid integer id + object params + token
  {
    auto r = ParseRpcRequest(R"({"jsonrpc":"2.0","id":7,"method":"get_state","params":{"verbose":true},"token":"sec"})");
    Check(r.request.has_value() && r.error_code == 0, "valid request with int id");
    if (r.request) {
      Check(r.request->has_id && r.request->raw_id == "7", "int raw_id preserved");
      Check(r.request->method == "get_state", "method parsed");
      Check(r.request->params.has_value() && r.request->params->IsObject(), "params object parsed");
      Check(r.request->token == "sec", "token parsed");
    }
  }
  // Valid string id with special chars
  {
    auto r = ParseRpcRequest(R"({"jsonrpc":"2.0","id":"req-1\"x","method":"ping"})");
    Check(r.request.has_value(), "valid string id");
    if (r.request) {
      Check(r.request->has_id && r.request->raw_id == "\"req-1\\\"x\"", "escaped string raw_id");
      Check(!r.request->params.has_value(), "absent params is nullopt");
    }
  }
  // Valid notification (no id)
  {
    auto r = ParseRpcRequest(R"({"jsonrpc":"2.0","method":"notify_test"})");
    Check(r.request.has_value() && !r.request->has_id, "notification has_id == false");
  }
  // Parse error
  {
    auto r = ParseRpcRequest("{bad json");
    Check(!r.request.has_value() && r.error_code == ErrorCode::kParseError, "malformed JSON -> kParseError");
  }
  // Wrong jsonrpc version
  {
    auto r = ParseRpcRequest(R"({"jsonrpc":"1.0","id":3,"method":"ping"})");
    Check(!r.request.has_value() && r.error_code == ErrorCode::kInvalidRequest, "wrong jsonrpc -> kInvalidRequest");
    Check(r.raw_id == "3", "error preserves raw_id when available");
  }
  // Missing / empty method
  {
    auto r = ParseRpcRequest(R"({"jsonrpc":"2.0","id":4,"method":""})");
    Check(!r.request.has_value() && r.error_code == ErrorCode::kInvalidRequest, "empty method -> kInvalidRequest");
  }
  // Invalid params type (scalar)
  {
    auto r = ParseRpcRequest(R"({"jsonrpc":"2.0","id":5,"method":"ping","params":123})");
    Check(!r.request.has_value() && r.error_code == ErrorCode::kInvalidRequest, "scalar params -> kInvalidRequest");
  }
  // Invalid id type (object)
  {
    auto r = ParseRpcRequest(R"({"jsonrpc":"2.0","id":{},"method":"ping"})");
    Check(!r.request.has_value() && r.error_code == ErrorCode::kInvalidRequest, "object id -> kInvalidRequest");
  }
}

void TestFormatResponses() {
  const std::string ok = FormatRpcResult("42", R"({"pong":true})");
  const auto p_ok = json::Parse(ok);
  Check(p_ok.has_value() && p_ok->IsObject(), "FormatRpcResult valid JSON");
  if (p_ok && p_ok->IsObject()) {
    Check(p_ok->Find("jsonrpc") && p_ok->Find("jsonrpc")->AsString() == "2.0", "result jsonrpc 2.0");
    Check(p_ok->Find("id") && p_ok->Find("id")->AsInt64() == 42, "result id 42");
    Check(p_ok->Find("result") && p_ok->Find("result")->Find("pong")->AsBool() == true, "result payload");
    Check(p_ok->Find("error") == nullptr, "result has no error field");
  }

  const std::string err = FormatRpcError("\"abc\"", ErrorCode::kInvalidParams, "bad \"arg\"", R"({"field":"side"})");
  const auto p_err = json::Parse(err);
  Check(p_err.has_value() && p_err->IsObject(), "FormatRpcError valid JSON");
  if (p_err && p_err->IsObject()) {
    Check(p_err->Find("id") && p_err->Find("id")->AsString() == "abc", "error id preserved");
    const auto* e = p_err->Find("error");
    Check(e && e->IsObject(), "error object present");
    Check(e && e->Find("code")->AsInt64() == ErrorCode::kInvalidParams, "error code");
    Check(e && e->Find("message")->AsString() == "bad \"arg\"", "error message");
    Check(e && e->Find("data") && e->Find("data")->Find("field")->AsString() == "side", "error data");
  }
}

}  // namespace

int main() {
  TestQuoteAndEscaping();
  TestJsonWriterRoundTrip();
  TestJsonWriterNonFiniteDouble();
  TestParseRpcRequests();
  TestFormatResponses();
  if (g_failures == 0) {
    std::printf("PASS test_rpc_json_tests\n");
    return 0;
  }
  std::printf("FAILED %d checks\n", g_failures);
  return 1;
}
