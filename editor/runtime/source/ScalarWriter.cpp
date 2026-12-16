#include "ScalarWriter.hpp"
#include "InspectorSampler.hpp"
#include <YYToolkit/YYTK_Shared.hpp>
#include <cstring>
#include <string_view>
namespace RunnerEditor {
using namespace YYTK;
using namespace Aurie;

static RValue MakeRValue(const ScalarValue& value) {
    switch (value.type) {
    case ScalarType::Real: return RValue(value.real);
    case ScalarType::Int32: {
        RValue r; r.m_i64 = static_cast<int64_t>(static_cast<uint32_t>(static_cast<int32_t>(value.integer)));
        r.m_Kind = VALUE_INT32; return r;
    }
    case ScalarType::Int64: { RValue r; r.m_i64 = value.integer; r.m_Kind = VALUE_INT64; return r; }
    case ScalarType::Bool: return RValue(value.boolean);
    case ScalarType::String: return RValue(std::string_view(value.text)); // engine-owned copy (YYCreateString)
    default: return RValue();
    }
}

// Shared GML route. Dynamic members go through the runner's own variable_*_set built-ins and
// built-ins through YYTK SetBuiltin (the same table GetBuiltin reads), so the engine handles
// RValue ownership, copy-on-write and string refcounts exactly as GML assignment would.
// Reads use GetInstanceMember/GetBuiltin, i.e. the inspector's own sources.
class GmlVariableBackend : public ScalarBackend {
public:
    bool Read(YYTKInterface* y, const ScalarTarget& t, const MutateRequest& q, InspectItem& out, const char*& error) override {
        if (q.builtin) {
            RValue value;
            if (!AurieSuccess(y->GetBuiltin(q.name.c_str(), t.instance, NULL_INDEX, value))) { error = "Built-in unavailable"; return false; }
            out = DisplayRunnerValue(q.name.c_str(), value, true); return true;
        }
        RValue* member = nullptr;
        const auto status = y->GetInstanceMember(RValue(t.instance), q.name.c_str(), member);
        if (status == AURIE_ACCESS_DENIED) { error = "Name is a built-in, not a dynamic variable; refresh"; return false; }
        if (!AurieSuccess(status) || !member) { error = "Variable no longer exists; refresh"; return false; }
        out = DisplayRunnerValue(q.name.c_str(), *member, false); return true;
    }
    bool Write(YYTKInterface* y, const ScalarTarget& t, const MutateRequest& q, const ScalarValue& v, const char*& error) override {
        RValue value = MakeRValue(v), result;
        if (q.builtin) {
            if (!AurieSuccess(y->SetBuiltin(q.name.c_str(), t.instance, NULL_INDEX, value))) { error = "SetBuiltin refused the write"; return false; }
            return true;
        }
        const RValue name(std::string_view(q.name));
        const auto status = t.global
            ? y->CallBuiltinEx(result, "variable_global_set", nullptr, nullptr, {name, value})
            // A real instance ID is accepted by every GMS2 runtime, including those whose
            // instance IDs are references; the instance was re-resolved just before this call.
            : y->CallBuiltinEx(result, "variable_instance_set", t.instance, t.instance, {RValue(static_cast<double>(t.id)), name, value});
        if (!AurieSuccess(status)) { error = t.global ? "variable_global_set unavailable" : "variable_instance_set unavailable"; return false; }
        return true;
    }
};

// VM (bytecode) runners: compiled scripts read variables through the same instance/global
// tables, so a write is visible to the next bytecode read. Live-verified on DELTARUNE Chapter 2
// (VM, Proton; t_30fbe37e): all five types on globals and instances, and all 15 builtins, were
// observed by GML on the next step, so the shared route needs no override here either.
class VmScalarBackend final : public GmlVariableBackend {
public:
    const char* Name() const override { return "vm/gml-variable"; }
};
// YYC (native) runners: generated C++ still stores instance variables and globals in the
// runner's variable maps and built-ins in CInstance fields, which these routes write. Values a
// compiled event already copied into C++ locals keep their old value until it re-reads them.
// Live-verified on Dwarf Eats Mountain 1.1.0 (YYC, runner 2024.14, Wine; t_a7e203cc): globals,
// instance members and builtins were read by the compiled game code on the next step (no
// caching seen), so the shared route needs no override. If a build inlines or caches a
// variable class, override Read/Write here rather than in the transport.
class YycScalarBackend final : public GmlVariableBackend {
public:
    const char* Name() const override { return "yyc/gml-variable"; }
};
ScalarBackend* ScalarBackendFor(RunnerType runner) {
    static VmScalarBackend vm;
    static YycScalarBackend yyc;
    return runner == RunnerType::VM ? static_cast<ScalarBackend*>(&vm) : runner == RunnerType::YYC ? &yyc : nullptr;
}

static bool SameNonce(std::string_view a, std::string_view b) {
    if (a.size() != b.size() || a.empty()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}
const MutateResponse* ScalarWriter::Find(const std::string& requestId) const {
    for (const auto& r : recent_) if (!r.requestId.empty() && r.requestId == requestId) return &r;
    return nullptr;
}
void ScalarWriter::Remember(const MutateResponse& response) {
    recent_[next_] = response; next_ = (next_ + 1) % recent_.size();
}
static void Reject(MutateResponse& r, const char* code, const char* error) {
    r.outcome = MutateOutcome::Rejected; r.code = code; r.error = error;
}
void ScalarWriter::Apply(YYTKInterface* y, ScalarBackend* backend, const MutateRequest& q, MutateResponse& r) {
    // 1. Context: same room the editor sampled.
    r.hasRoom = RunnerRoomName(y, r.room);
    if (!r.hasRoom || r.room != q.room) { Reject(r, "room", "Room changed since the value was read; refresh"); return; }
    // 2. Re-resolve the target every time. Instance IDs are validated through `id`, and the
    //    object must still match, so a destroyed or reused ID is refused.
    ScalarTarget target;
    if (q.target < 0) {
        if (!AurieSuccess(y->GetGlobalInstance(&target.instance)) || !target.instance) { Reject(r, "target", "Global namespace unavailable"); return; }
    } else {
        target.global = false; target.id = q.target;
        target.instance = ResolveRunnerInstance(y, q.target);
        std::string object;
        if (!target.instance) { Reject(r, "target", "Instance no longer exists; refresh"); return; }
        if (!RunnerObjectName(y, target.instance, object) || object != q.object) { Reject(r, "target", "Instance ID now belongs to another object; refresh"); return; }
    }
    // 3. Present value must match what the editor showed (type and display text).
    const char* error = nullptr;
    if (!backend->Read(y, target, q, r.before, error)) { Reject(r, "target", error); return; }
    r.hasBefore = true;
    if (r.before.type != q.type || r.before.value != q.expected) { Reject(r, "stale", "Value changed in the game since it was read; refresh"); return; }
    // 4. Writable metadata and strict parsing for the field's own type.
    if (const char* reason = ScalarReadOnlyReason(r.before)) { Reject(r, "readOnly", reason); return; }
    ScalarValue value;
    if (!ParseScalar(ScalarTypeFromName(q.type), q.value, value, error)) { Reject(r, "type", error); return; }
    // 5. Write through the backend; 6. read back on this same runner-thread turn.
    if (!backend->Write(y, target, q, value, error)) { Reject(r, "route", error); return; }
    r.outcome = MutateOutcome::Applied;
    if (!backend->Read(y, target, q, r.after, error)) { r.code = "readback"; r.error = error; return; }
    r.hasAfter = true;
    r.matches = r.after.type == q.type && r.after.value == DisplayScalar(value);
    if (!r.matches && q.builtin && value.type == ScalarType::Real) {
        // CInstance stores x/y/image_*/speed... as float32, so the runner's setter narrows the
        // double (live: image_alpha 0.9 -> 0.8999999761581421). That is the requested value, not
        // a clamp; `after` still shows exactly what the game holds.
        ScalarValue narrowed = value;
        narrowed.real = static_cast<double>(static_cast<float>(value.real));
        r.matches = r.after.type == q.type && r.after.value == DisplayScalar(narrowed);
    }
    if (!r.matches) r.code = "readback";
}
// SEH stays in a frame without C++ destructors, as in InspectorSampler.
bool ScalarWriter::Protected(ScalarWriter* self, YYTKInterface* y, ScalarBackend* backend, const MutateRequest* q, MutateResponse* r) {
    __try { self->Apply(y, backend, *q, *r); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
MutateResponse ScalarWriter::Handle(YYTKInterface* y, RunnerType runner, const MutateRequest& q) {
    MutateResponse r;
    r.op = q.op; r.pid = GetCurrentProcessId(); r.requestId = q.requestId; r.sampledAt = EpochMilliseconds();
    r.runnerType = runner == RunnerType::VM ? "vm" : runner == RunnerType::YYC ? "yyc" : "unknown";
    ScalarBackend* backend = overridden_ ? override_ : ScalarBackendFor(runner);
    try {
        if (q.op == MutateOp::Session) {
            // The nonce identifies this process's session; it is only useful with the relay
            // token or the user-only pipe ACL that delivered it.
            r.nonce = nonce_;
            r.writeScalars = r.writeBuiltins = backend && !fault_;
            if (!backend) r.error = "No scalar-write backend for this runner type";
            else if (fault_) r.error = "Writes disabled after an unsafe runner access";
            return r;
        }
        if (!SameNonce(q.nonce, nonce_)) { Reject(r, "session", "Session nonce does not match this process; reconnect"); return r; }
        if (q.op == MutateOp::Status) {
            if (const auto* known = Find(q.requestId)) { r = *known; r.op = MutateOp::Status; r.sampledAt = EpochMilliseconds(); }
            else { r.outcome = MutateOutcome::Unknown; r.code = "notFound"; r.error = "No record of this request: it never reached the game thread"; }
            return r;
        }
        if (const auto* known = Find(q.requestId)) { r = *known; r.duplicate = true; return r; }
        if (fault_) { Reject(r, "fault", "Writes disabled after an unsafe runner access"); return r; }
        if (!backend) { Reject(r, "runner", "No scalar-write backend for this runner type"); return r; }
        r.backend = backend->Name();
        if (!Protected(this, y, backend, &q, &r)) {
            fault_ = true;
            r.outcome = MutateOutcome::Unknown; r.code = "fault"; r.hasAfter = false;
            r.error = "Unsafe runner access during the write; outcome unknown. Writes are disabled; refresh to check the value";
        }
    } catch (...) {
        if (q.op != MutateOp::Write) { r.error = "Write service failure"; return r; }
        fault_ = true; r.outcome = MutateOutcome::Unknown; r.code = "fault"; r.error = "Write service failure; outcome unknown. Refresh to check the value";
    }
    Remember(r);
    return r;
}
}
