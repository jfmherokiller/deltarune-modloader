#pragma once
// Tier B scalar writes (LIVE_INSPECTOR_PLAN.md, ROADMAP 13): wire grammar, value parsing and
// writability rules. Pure data: no YYTK, no engine access. The game-thread half is ScalarWriter.
#include "InspectorProtocol.hpp"
#include <cstdint>
#include <string>
#include <string_view>
namespace RunnerEditor {
constexpr size_t MutateMaxRequest = 2048, MutateMaxResponse = 4096, MutateNonceHex = 32, MutateRequestIdMax = 64;
// Longest string a write may set: the read path previews 512 bytes, so anything at or over
// that cannot be compared or read back exactly.
constexpr size_t ScalarMaxString = InspectorTextBytes - 1;

enum class MutateOp { Session, Write, Status };
// One request line. Free-text fields are '='-prefixed and percent-encoded (see ScalarWrite.cpp).
//   session
//   status <nonce> <requestId>
//   write <nonce> <requestId> =<room> <global|instanceId> =<object> <dynamic|builtin> =<name> <type> =<expected> =<value>
struct MutateRequest {
    MutateOp op = MutateOp::Session;
    std::string nonce, requestId, room, object, name, type, expected, value;
    int32_t target = -1; // -1 = global namespace
    bool builtin = false;
};
bool ParseMutateRequest(std::string_view line, MutateRequest& result);
// The editor's encoder, kept here so the native tests can round-trip the grammar.
std::string EncodeMutateField(std::string_view text);

// In-scope scalar types. Everything else (array, struct, pointer, reference, undefined,
// null, unset, unsupported) is read-only.
enum class ScalarType { None, Real, Int32, Int64, Bool, String };
ScalarType ScalarTypeFromName(std::string_view type);
struct ScalarValue {
    ScalarType type = ScalarType::None;
    double real = 0;
    int64_t integer = 0; // Int32 and Int64
    bool boolean = false;
    std::string text;
};
// Strict parse of editor text for the field's current type. No coercion between types.
bool ParseScalar(ScalarType type, std::string_view text, ScalarValue& result, const char*& error);
// The display string the read path would show for this value (same formatting as InspectorValue).
std::string DisplayScalar(const ScalarValue& value);

// Built-in instance variables with a verified setter route that are safe as plain scalars.
// id/object_index/persistent/sprite_index stay read-only: structural or resource references.
bool WritableBuiltin(std::string_view name);
// nullptr if the field may be written; otherwise the read-only reason shown in the editor.
const char* ScalarReadOnlyReason(const InspectItem& item);

enum class MutateOutcome { Applied, Rejected, Unknown };
struct MutateResponse {
    MutateOp op = MutateOp::Write;
    uint32_t pid = 0;
    std::string requestId, nonce, room, error, code, backend, runnerType = "unknown";
    MutateOutcome outcome = MutateOutcome::Rejected;
    bool duplicate = false, matches = false, hasBefore = false, hasAfter = false, hasRoom = false;
    bool writeScalars = false, writeBuiltins = false; // session only
    InspectItem before, after;
    uint64_t sampledAt = 0;
};
std::string EncodeMutateResponse(const MutateResponse& value);
// Worker-side answers that never reached the game thread (busy/expired/malformed) or whose
// outcome is unknown (dispatched but not completed before the transport deadline).
MutateResponse MutateTransportResponse(const MutateRequest& request, MutateOutcome outcome, const char* code, const char* error);
}
