#include "ScalarWrite.hpp"
#include "InspectorValue.hpp"
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
namespace RunnerEditor {
// ---- Wire grammar -------------------------------------------------------------------------
// Free-text fields carry a leading '=' so an empty string is representable, then
// percent-encoding of every byte outside [A-Za-z0-9._~-]. Tokens are separated by one space;
// nothing is ever interpreted as GML, a path or a command.
static bool Unreserved(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '~' || c == '-';
}
std::string EncodeMutateField(std::string_view text) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string out = "=";
    for (unsigned char c : text) {
        if (Unreserved(c)) out += static_cast<char>(c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}
static int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
static bool DecodeField(std::string_view token, std::string& out) {
    if (token.empty() || token[0] != '=') return false;
    out.clear();
    for (size_t i = 1; i < token.size(); ++i) {
        const auto c = static_cast<unsigned char>(token[i]);
        if (c == '%') {
            if (i + 2 >= token.size()) return false;
            const int hi = HexDigit(token[i+1]), lo = HexDigit(token[i+2]);
            if (hi < 0 || lo < 0) return false;
            const char decoded = static_cast<char>(hi * 16 + lo);
            if (decoded == '\0') return false; // runner strings are C strings
            out += decoded; i += 2;
        } else if (Unreserved(c)) out += static_cast<char>(c);
        else return false;
    }
    // Field text must be valid UTF-8 and within the preview bound to be comparable.
    return out.size() <= InspectorTextBytes && InspectText(out) == out;
}
static bool Token(std::string_view& line, std::string_view& token) {
    if (line.empty()) return false;
    const auto space = line.find(' ');
    token = line.substr(0, space);
    line = space == std::string_view::npos ? std::string_view{} : line.substr(space + 1);
    return !token.empty() && (space == std::string_view::npos || !line.empty());
}
static bool Nonce(std::string_view text) {
    return text.size() == MutateNonceHex && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
static bool RequestId(std::string_view text) {
    return !text.empty() && text.size() <= MutateRequestIdMax &&
        std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-'; });
}
static bool InstanceId(std::string_view text, int32_t& id) {
    if (text.empty() || text.size() > 10 || (text.size() > 1 && text[0] == '0')) return false;
    int64_t n = 0;
    for (char c : text) { if (c < '0' || c > '9') return false; n = n * 10 + (c - '0'); }
    if (n > 2147483647) return false;
    id = static_cast<int32_t>(n); return true;
}
bool ParseMutateRequest(std::string_view line, MutateRequest& result) {
    if (line.empty() || line.size() > MutateMaxRequest || line.back() != '\n') return false;
    line.remove_suffix(1);
    if (line.find_first_of("\r\n\t") != std::string_view::npos) return false;
    MutateRequest parsed;
    std::string_view op;
    if (!Token(line, op)) return false;
    if (op == "session") { if (!line.empty()) return false; parsed.op = MutateOp::Session; result = parsed; return true; }
    std::string_view nonce, id;
    if (!Token(line, nonce) || !Token(line, id) || !Nonce(nonce) || !RequestId(id)) return false;
    parsed.nonce = nonce; parsed.requestId = id;
    if (op == "status") { if (!line.empty()) return false; parsed.op = MutateOp::Status; result = parsed; return true; }
    if (op != "write") return false;
    parsed.op = MutateOp::Write;
    std::string_view room, target, object, source, name, type, expected, value;
    if (!Token(line, room) || !Token(line, target) || !Token(line, object) || !Token(line, source) || !Token(line, name) ||
        !Token(line, type) || !Token(line, expected) || !Token(line, value) || !line.empty()) return false;
    if (!DecodeField(room, parsed.room) || !DecodeField(object, parsed.object) || !DecodeField(name, parsed.name) ||
        !DecodeField(expected, parsed.expected) || !DecodeField(value, parsed.value)) return false;
    if (parsed.name.empty() || parsed.name.size() > 256) return false;
    if (target == "global") { parsed.target = -1; if (!parsed.object.empty()) return false; }
    else if (!InstanceId(target, parsed.target) || parsed.object.empty()) return false;
    if (source == "builtin") parsed.builtin = true;
    else if (source != "dynamic") return false;
    if (parsed.builtin && parsed.target < 0) return false; // global builtins are not in Tier B
    if (ScalarTypeFromName(type) == ScalarType::None) return false;
    parsed.type = type;
    result = std::move(parsed);
    return true;
}

// ---- Scalar values --------------------------------------------------------------------------
ScalarType ScalarTypeFromName(std::string_view type) {
    if (type == "real") return ScalarType::Real;
    if (type == "int32") return ScalarType::Int32;
    if (type == "int64") return ScalarType::Int64;
    if (type == "bool") return ScalarType::Bool;
    if (type == "string") return ScalarType::String;
    return ScalarType::None;
}
template <typename T> static bool Whole(std::string_view text, T& value) {
    if (text.empty() || text.size() > 64 || text[0] == '+') return false;
    const auto r = std::from_chars(text.data(), text.data() + text.size(), value);
    return r.ec == std::errc{} && r.ptr == text.data() + text.size();
}
bool ParseScalar(ScalarType type, std::string_view text, ScalarValue& result, const char*& error) {
    ScalarValue parsed; parsed.type = type;
    switch (type) {
    case ScalarType::Real: {
        // Plain decimal or exponent notation only; no hex floats, NaN or infinities.
        if (text.find_first_not_of("0123456789.eE-+") != std::string_view::npos || !Whole(text, parsed.real) || !std::isfinite(parsed.real)) {
            error = "Expected a finite decimal number"; return false;
        }
        if (parsed.real == 0) parsed.real = 0; // canonical +0
        break;
    }
    case ScalarType::Int32: {
        int32_t n;
        if (!Whole(text, n)) { error = "Expected a whole number from -2147483648 to 2147483647"; return false; }
        parsed.integer = n; break;
    }
    case ScalarType::Int64: {
        int64_t n;
        if (!Whole(text, n)) { error = "Expected a whole number in the int64 range"; return false; }
        parsed.integer = n; break;
    }
    case ScalarType::Bool:
        if (text == "true") parsed.boolean = true;
        else if (text != "false") { error = "Expected true or false"; return false; }
        break;
    case ScalarType::String:
        if (text.size() > ScalarMaxString) { error = "String is too long (511 bytes maximum)"; return false; }
        if (text.find('\0') != std::string_view::npos || InspectText(text) != text) { error = "String must be valid UTF-8 without NUL"; return false; }
        parsed.text = text; break;
    default: error = "Type is read-only"; return false;
    }
    result = std::move(parsed);
    return true;
}
std::string DisplayScalar(const ScalarValue& value) {
    switch (value.type) {
    case ScalarType::Real: return DisplayInspectValue(0, std::bit_cast<uint64_t>(value.real)).value;
    case ScalarType::Int32: return DisplayInspectValue(7, static_cast<uint32_t>(static_cast<int32_t>(value.integer))).value;
    case ScalarType::Int64: return DisplayInspectValue(10, static_cast<uint64_t>(value.integer)).value;
    case ScalarType::Bool: return value.boolean ? "true" : "false";
    case ScalarType::String: return value.text;
    default: return {};
    }
}
static constexpr const char* WritableBuiltins[] = {
    "x", "y", "depth", "visible", "image_index", "image_speed", "image_xscale", "image_yscale",
    "image_angle", "image_alpha", "image_blend", "speed", "direction", "hspeed", "vspeed"
};
bool WritableBuiltin(std::string_view name) {
    return std::any_of(std::begin(WritableBuiltins), std::end(WritableBuiltins), [name](const char* n) { return name == n; });
}
const char* ScalarReadOnlyReason(const InspectItem& item) {
    if (ScalarTypeFromName(item.type) == ScalarType::None) return "Type is not a Tier B scalar";
    if (item.builtin && !WritableBuiltin(item.name)) return "Built-in has no verified scalar setter";
    if (item.type == "string" && item.value.size() > ScalarMaxString) return "String preview is truncated";
    if (item.name.empty() || item.name.size() > 256) return "Name cannot be addressed";
    return nullptr;
}

// ---- Responses ------------------------------------------------------------------------------
static std::string Typed(const InspectItem& item) {
    return "{\"type\":" + InspectJsonString(item.type.substr(0, 64)) + ",\"value\":" + InspectJsonString(item.value) + "}";
}
std::string EncodeMutateResponse(const MutateResponse& v) {
    const char* op = v.op == MutateOp::Session ? "session" : v.op == MutateOp::Status ? "status" : "write";
    std::string json = std::string("{\"protocol\":3,\"pid\":") + std::to_string(v.pid) + ",\"op\":\"" + op + "\"";
    if (v.op == MutateOp::Session) {
        json += ",\"nonce\":" + (v.nonce.empty() ? std::string("null") : InspectJsonString(v.nonce)) +
            ",\"runnerType\":" + InspectJsonString(v.runnerType) +
            ",\"writeScalars\":" + (v.writeScalars ? "true" : "false") + ",\"writeBuiltins\":" + (v.writeBuiltins ? "true" : "false");
    } else {
        const char* outcome = v.outcome == MutateOutcome::Applied ? "applied" : v.outcome == MutateOutcome::Unknown ? "unknown" : "rejected";
        json += ",\"request\":" + InspectJsonString(v.requestId) + ",\"outcome\":\"" + outcome + "\"" +
            ",\"code\":" + (v.code.empty() ? std::string("null") : InspectJsonString(v.code)) +
            ",\"duplicate\":" + (v.duplicate ? "true" : "false") +
            ",\"before\":" + (v.hasBefore ? Typed(v.before) : "null") + ",\"after\":" + (v.hasAfter ? Typed(v.after) : "null") +
            ",\"matches\":" + (v.matches ? "true" : "false") +
            ",\"backend\":" + (v.backend.empty() ? std::string("null") : InspectJsonString(v.backend)) +
            ",\"runnerType\":" + InspectJsonString(v.runnerType) +
            ",\"room\":" + (v.hasRoom ? InspectJsonString(v.room) : "null");
    }
    json += ",\"sampledAt\":" + std::to_string(v.sampledAt) + ",\"error\":" + (v.error.empty() ? std::string("null") : InspectJsonString(v.error)) + "}\n";
    return json.size() <= MutateMaxResponse ? json : std::string{};
}
MutateResponse MutateTransportResponse(const MutateRequest& request, MutateOutcome outcome, const char* code, const char* error) {
    MutateResponse r;
    r.op = request.op == MutateOp::Session ? MutateOp::Session : request.op;
    r.requestId = request.requestId; r.outcome = outcome; r.code = code ? code : ""; r.error = error ? error : "";
    return r;
}
}
