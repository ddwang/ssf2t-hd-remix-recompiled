#include "test_rpc/json_writer.h"

#include "test_rpc/contracts.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ssf2t::test_rpc {
namespace {

// max_digits10 significant digits round-trip every double exactly.
constexpr int kDoublePrecision = std::numeric_limits<double>::max_digits10;

constexpr char kHexDigits[] = "0123456789abcdef";

// Formats a finite double as a valid JSON number in the neutral (classic) locale. Non-finite values
// never reach here: callers map them to `null`, which JSON has no number for.
std::string FormatFiniteDouble(double value) {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out.precision(kDoublePrecision);
  out << value;
  return out.str();
}

// Raw JSON text for a JSON-RPC `id` member. Returns an empty string when the value is not a valid
// RPC id (bool, array or object). Integer ids keep their exact decimal form; string ids are
// re-quoted with JsonQuote; null and non-integer numbers are rendered as JSON literals.
std::string IdToRawJson(const trg::update::json::Value& id) {
  using trg::update::json::Value;
  switch (id.type()) {
    case Value::Type::kString:
      return JsonQuote(id.AsString());
    case Value::Type::kNumber:
      if (const std::optional<std::int64_t> integer = id.AsInt64()) {
        return std::to_string(*integer);
      }
      return FormatFiniteDouble(id.AsNumber());
    case Value::Type::kNull:
      return "null";
    default:
      return {};
  }
}

void AppendJsonQuoted(std::string& out, std::string_view text) {
  const size_t needed = out.size() + text.size() + 2;
  if (needed > out.capacity()) {
    out.reserve(std::max(out.capacity() * 2, needed));
  }
  out += '"';
  for (const char ch : text) {
    switch (ch) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default: {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (byte < 0x20) {
          out += "\\u00";
          out += kHexDigits[byte >> 4];
          out += kHexDigits[byte & 0x0F];
        } else {
          out += ch;
        }
        break;
      }
    }
  }
  out += '"';
}

}  // namespace

std::string JsonQuote(std::string_view text) {
  std::string out;
  AppendJsonQuoted(out, text);
  return out;
}

void JsonWriter::BeforeValue() {
  if (stack_.empty()) {
    return;  // A lone top-level value needs no separator.
  }
  Frame& top = stack_.back();
  // expecting_value means the key of this value was just written, so no comma is needed.
  if (top.has_elements && !top.expecting_value) {
    out_ += ',';
  }
  top.has_elements = true;
  top.expecting_value = false;
}

void JsonWriter::BeginObject() {
  BeforeValue();
  out_ += '{';
  stack_.push_back(Frame{true, false, false});
}

void JsonWriter::EndObject() {
  if (!stack_.empty()) {
    stack_.pop_back();
  }
  out_ += '}';
}

void JsonWriter::BeginArray() {
  BeforeValue();
  out_ += '[';
  stack_.push_back(Frame{false, false, false});
}

void JsonWriter::EndArray() {
  if (!stack_.empty()) {
    stack_.pop_back();
  }
  out_ += ']';
}

void JsonWriter::Key(std::string_view name) {
  // Callers always write keys inside an object frame (BeginObject first).
  Frame& top = stack_.back();
  if (top.has_elements && !top.expecting_value) {
    out_ += ',';
  }
  top.expecting_value = true;
  AppendJsonQuoted(out_, name);
  out_ += ':';
}

void JsonWriter::Null() {
  BeforeValue();
  out_ += "null";
}

void JsonWriter::Bool(bool value) {
  BeforeValue();
  out_ += value ? "true" : "false";
}

void JsonWriter::Int(int64_t value) {
  BeforeValue();
  out_ += std::to_string(value);
}

void JsonWriter::Uint(uint64_t value) {
  BeforeValue();
  out_ += std::to_string(value);
}

void JsonWriter::Double(double value) {
  BeforeValue();
  // JSON has no representation for NaN or infinity; null is the conventional stand-in.
  out_ += std::isfinite(value) ? FormatFiniteDouble(value) : "null";
}

void JsonWriter::String(std::string_view value) {
  BeforeValue();
  AppendJsonQuoted(out_, value);
}

void JsonWriter::RawValue(std::string_view raw_json) {
  BeforeValue();
  out_.append(raw_json);
}

RpcParseResult ParseRpcRequest(std::string_view line) {
  RpcParseResult result;

  std::string parse_error;
  const std::optional<trg::update::json::Value> parsed =
      trg::update::json::Parse(line, &parse_error);
  if (!parsed) {
    result.error_code = ErrorCode::kParseError;
    result.error_message = parse_error.empty() ? "malformed JSON" : parse_error;
    return result;
  }

  const trg::update::json::Value& root = *parsed;
  if (!root.IsObject()) {
    result.error_code = ErrorCode::kInvalidRequest;
    result.error_message = "the request payload must be a JSON object";
    return result;
  }

  // Look up and validate `id` once so error responses can echo valid ids without re-scanning.
  const trg::update::json::Value* id = root.Find("id");
  std::string raw_id;
  if (id != nullptr) {
    raw_id = IdToRawJson(*id);
    if (!raw_id.empty()) {
      result.raw_id = raw_id;
    }
  }

  const trg::update::json::Value* version = root.Find("jsonrpc");
  if (!version || !version->IsString() || version->AsString() != "2.0") {
    result.error_code = ErrorCode::kInvalidRequest;
    result.error_message = "missing or invalid \"jsonrpc\" version";
    return result;
  }

  const trg::update::json::Value* method = root.Find("method");
  if (!method || !method->IsString() || method->AsString().empty()) {
    result.error_code = ErrorCode::kInvalidRequest;
    result.error_message = "missing or empty \"method\"";
    return result;
  }

  const trg::update::json::Value* params = root.Find("params");
  if (params != nullptr && !params->IsObject() && !params->IsArray()) {
    result.error_code = ErrorCode::kInvalidRequest;
    result.error_message = "\"params\" must be an object or an array";
    return result;
  }

  if (id != nullptr && raw_id.empty()) {
    result.error_code = ErrorCode::kInvalidRequest;
    result.error_message = "\"id\" must be a string, a number or null";
    return result;
  }

  RpcRequest request;
  request.method = method->AsString();
  if (id != nullptr) {
    request.has_id = true;
    request.raw_id = std::move(raw_id);
  }
  if (params != nullptr) {
    request.params = *params;
  }
  if (const trg::update::json::Value* token = root.Find("token")) {
    if (token->IsString()) {
      request.token = token->AsString();
    }
  }

  result.request = std::move(request);
  return result;
}

std::string FormatRpcResult(std::string_view raw_id, std::string_view result_json) {
  const std::string_view id_text = raw_id.empty() ? std::string_view("null") : raw_id;
  std::string out;
  out.reserve(id_text.size() + result_json.size() + 36);
  out.append("{\"jsonrpc\":\"2.0\",\"id\":");
  out.append(id_text);
  out.append(",\"result\":");
  out.append(result_json);
  out.push_back('}');
  return out;
}

std::string FormatRpcError(std::string_view raw_id, int code, std::string_view message,
                           std::string_view data_json) {
  JsonWriter writer;
  writer.BeginObject();
  writer.Key("jsonrpc");
  writer.String("2.0");
  writer.Key("id");
  writer.RawValue(raw_id.empty() ? std::string_view("null") : raw_id);
  writer.Key("error");
  writer.BeginObject();
  writer.Key("code");
  writer.Int(code);
  writer.Key("message");
  writer.String(message);
  if (!data_json.empty()) {
    writer.Key("data");
    writer.RawValue(data_json);
  }
  writer.EndObject();
  writer.EndObject();
  return writer.Take();
}

}  // namespace ssf2t::test_rpc