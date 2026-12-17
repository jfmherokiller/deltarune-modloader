// SYNTHETIC Tier B write tests (ROADMAP 13): grammar, strict value parsing, writability, and the
// writer's guard order against a minimal fake engine. Not live-engine proof: VM and YYC runners
// are verified separately against real games (LIVE_INSPECTOR_PLAN.md, "Verification").
#include <Windows.h>
#include <YYToolkit/YYTK_Shared.hpp>
#include "../source/ScalarWriter.hpp"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
using namespace RunnerEditor;
using namespace YYTK;
using namespace Aurie;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Fake : YYTKInterface {
    CInstance global{0}, live{100001};
    std::map<std::string, RValue> globals, members, builtins;
    std::string room = "SYNTHETIC_room", object = "obj_SYNTHETIC";
    bool dead = false, refuseSet = false, clamp = false, fault = false, float32Builtins = false;
    int writes = 0;
    std::map<std::string, RValue>& Table(CInstance* p) { return p == &global ? globals : members; }
    AurieStatus GetGlobalInstance(CInstance** p) override { *p = &global; return AURIE_SUCCESS; }
    AurieStatus GetInstanceObject(int32_t id, CInstance*& p) override {
        p = !dead && id == live.id ? &live : nullptr; return p ? AURIE_SUCCESS : AURIE_OBJECT_NOT_FOUND;
    }
    AurieStatus GetBuiltin(const char* name, CInstance* p, int, RValue& r) override {
        const std::string n(name);
        if (n == "id") { r = RValue(p->id); return AURIE_SUCCESS; }
        if (n == "room" || n == "object_index") { r = RValue(0); return AURIE_SUCCESS; }
        auto it = builtins.find(n); if (it == builtins.end()) return AURIE_OBJECT_NOT_FOUND;
        r = it->second; return AURIE_SUCCESS;
    }
    AurieStatus SetBuiltin(const char* name, CInstance* p, int, RValue& value) override {
        if (refuseSet || p != &live || !builtins.count(name)) return AURIE_ACCESS_DENIED;
        ++writes; builtins[name] = value;
        // CInstance keeps x/y/image_* as float32: the runner's setter narrows the double.
        if (float32Builtins && value.m_Kind == VALUE_REAL) builtins[name].m_Real = static_cast<float>(value.m_Real);
        return AURIE_SUCCESS;
    }
    AurieStatus GetInstanceMember(RValue instance, const char* name, RValue*& member) override {
        if (builtins.count(name)) return AURIE_ACCESS_DENIED;
        auto& table = Table(instance.m_Instance);
        auto it = table.find(name); if (it == table.end()) return AURIE_OBJECT_NOT_FOUND;
        member = &it->second; return AURIE_SUCCESS;
    }
    AurieStatus CallBuiltinEx(RValue& r, const char* name, CInstance*, CInstance*, const std::vector<RValue>& args) override {
        const std::string n(name);
        if (n == "room_get_name") { r = RValue(std::string_view(room)); return AURIE_SUCCESS; }
        if (n == "object_get_name") { r = RValue(std::string_view(object)); return AURIE_SUCCESS; }
        if (fault && n.starts_with("variable_")) RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
        if (n == "variable_global_set") {
            CHECK(args.size() == 2 && args[0].m_Kind == VALUE_STRING);
            ++writes; globals[args[0].ToCString()] = args[1]; return AURIE_SUCCESS;
        }
        if (n == "variable_instance_set") {
            CHECK(args.size() == 3 && args[0].m_Kind == VALUE_REAL && args[0].m_Real == live.id && args[1].m_Kind == VALUE_STRING);
            RValue value = args[2];
            if (clamp && value.m_Kind == VALUE_REAL && value.m_Real > 100) value.m_Real = 100; // a game-side clamp
            ++writes; members[args[1].ToCString()] = value; return AURIE_SUCCESS;
        }
        return AURIE_OBJECT_NOT_FOUND;
    }
    AurieStatus EnumInstanceMembers(RValue, std::function<bool(const char*, RValue*)>) override { return AURIE_SUCCESS; }   // empty enumeration (YYToolkit ROADMAP 22 contract)
};
static const std::string Nonce = "0123456789abcdef0123456789abcdef";
static MutateRequest Write(std::string id, int32_t target, std::string name, std::string type, std::string expected, std::string value, bool builtin = false) {
    MutateRequest q; q.op = MutateOp::Write; q.nonce = Nonce; q.requestId = std::move(id); q.room = "SYNTHETIC_room";
    q.target = target; q.object = target < 0 ? "" : "obj_SYNTHETIC"; q.name = std::move(name); q.type = std::move(type);
    q.expected = std::move(expected); q.value = std::move(value); q.builtin = builtin; return q;
}
static std::string Line(const MutateRequest& q) {
    return "write " + q.nonce + " " + q.requestId + " " + EncodeMutateField(q.room) + " " + (q.target < 0 ? std::string("global") : std::to_string(q.target)) +
        " " + EncodeMutateField(q.object) + " " + (q.builtin ? "builtin" : "dynamic") + " " + EncodeMutateField(q.name) + " " + q.type +
        " " + EncodeMutateField(q.expected) + " " + EncodeMutateField(q.value) + "\n";
}
static RValue Int64(int64_t n) { RValue r; r.m_i64 = n; r.m_Kind = VALUE_INT64; return r; }
static RValue Int32(int32_t n) { RValue r; r.m_i64 = static_cast<uint32_t>(n); r.m_Kind = VALUE_INT32; return r; }

int main() {
    // ---- grammar ----
    MutateRequest q;
    CHECK(ParseMutateRequest("session\n", q) && q.op == MutateOp::Session);
    CHECK(ParseMutateRequest("status " + Nonce + " abc-1\n", q) && q.op == MutateOp::Status && q.requestId == "abc-1");
    auto sample = Write("r1", 100001, "label with space", "string", "", "caf\xc3\xa9 \"quoted\"\n");
    CHECK(ParseMutateRequest(Line(sample), q));
    CHECK(q.name == "label with space" && q.expected.empty() && q.value == "caf\xc3\xa9 \"quoted\"\n" && q.target == 100001 && q.object == "obj_SYNTHETIC");
    for (const char* bad : {"", "session", "session \n", "eval\n", "status 0123 r\n", "status ABCDEF0123456789ABCDEF0123456789 r\n",
        "status 0123456789abcdef0123456789abcdef r_1\n", "write 0123456789abcdef0123456789abcdef r =room global = dynamic =n array =1 =2\n",
        "write 0123456789abcdef0123456789abcdef r =room global =obj dynamic =n real =1 =2\n",
        "write 0123456789abcdef0123456789abcdef r =room 007 =obj dynamic =n real =1 =2\n",
        "write 0123456789abcdef0123456789abcdef r =room global = builtin =x real =1 =2\n",
        "write 0123456789abcdef0123456789abcdef r =room global = dynamic = real =1 =2\n",
        "write 0123456789abcdef0123456789abcdef r =room global = dynamic =n real =1 =%00\n",
        "write 0123456789abcdef0123456789abcdef r =room global = dynamic =n real =1 =%G1\n",
        "write 0123456789abcdef0123456789abcdef r =room global = dynamic =n real =1 =%C3\n",
        "write 0123456789abcdef0123456789abcdef r =room global = dynamic =n real =1 2\n",
        "write 0123456789abcdef0123456789abcdef r =room global = dynamic =n real =1 =2 extra\n",
        "write 0123456789abcdef0123456789abcdef r =room global = dynamic =n real =1  =2\n"})
        CHECK(!ParseMutateRequest(bad, q));
    // ---- strict values ----
    ScalarValue v; const char* error = nullptr;
    CHECK(ParseScalar(ScalarType::Real, "-12.5e2", v, error) && DisplayScalar(v) == "-1250");
    CHECK(ParseScalar(ScalarType::Real, "0.1", v, error) && DisplayScalar(v) == "0.1");
    CHECK(ParseScalar(ScalarType::Real, "-0", v, error) && DisplayScalar(v) == "0");
    for (const char* bad : {"", "nan", "inf", "1e999", "0x10", "+1", "1 ", "1,5", "true"}) CHECK(!ParseScalar(ScalarType::Real, bad, v, error));
    CHECK(ParseScalar(ScalarType::Int64, "9223372036854775807", v, error) && DisplayScalar(v) == "9223372036854775807");
    CHECK(!ParseScalar(ScalarType::Int64, "9223372036854775808", v, error) && !ParseScalar(ScalarType::Int64, "1.0", v, error));
    CHECK(ParseScalar(ScalarType::Int32, "-2147483648", v, error) && !ParseScalar(ScalarType::Int32, "2147483648", v, error));
    CHECK(ParseScalar(ScalarType::Bool, "false", v, error) && !ParseScalar(ScalarType::Bool, "1", v, error) && !ParseScalar(ScalarType::Bool, "True", v, error));
    CHECK(ParseScalar(ScalarType::String, std::string(511, 'x'), v, error) && !ParseScalar(ScalarType::String, std::string(512, 'x'), v, error));
    CHECK(!ParseScalar(ScalarType::String, "\xff", v, error) && !ParseScalar(ScalarType::None, "1", v, error));
    // ---- writability ----
    InspectItem item; item.type = "real"; item.name = "x"; item.builtin = true;
    CHECK(!ScalarReadOnlyReason(item));
    item.name = "sprite_index"; CHECK(ScalarReadOnlyReason(item));
    item.builtin = false; item.type = "array"; CHECK(ScalarReadOnlyReason(item));
    item.type = "string"; item.value = std::string(512, 'x'); CHECK(ScalarReadOnlyReason(item));
    for (const char* t : {"undefined", "null", "pointer", "reference", "object", "unset", "unsupported"}) { item.type = t; CHECK(ScalarReadOnlyReason(item)); }

    // ---- writer ----
    Fake f;
    f.globals["gold"] = RValue(10.0); f.globals["flag"] = RValue(false); f.globals["big"] = Int64(9223372036854775807LL);
    f.globals["name"] = RValue(std::string_view("Kris")); f.globals["list"] = RValue(); f.globals["list"].m_Kind = VALUE_ARRAY;
    f.members["hp"] = Int32(20); f.members["speedcap"] = RValue(5.0);
    f.builtins["x"] = RValue(12.5); f.builtins["sprite_index"] = RValue(3.0);
    ScalarWriter writer(Nonce);
    auto r = writer.Handle(&f, RunnerType::Unknown, MutateRequest{});
    CHECK(r.op == MutateOp::Session && r.nonce == Nonce && !r.writeScalars);
    r = writer.Handle(&f, RunnerType::VM, MutateRequest{});
    CHECK(r.writeScalars && r.writeBuiltins && r.runnerType == "vm");
    CHECK(EncodeMutateResponse(r).find("\"op\":\"session\"") != std::string::npos);
    // unknown runner refuses
    r = writer.Handle(&f, RunnerType::Unknown, Write("u1", -1, "gold", "real", "10", "11"));
    CHECK(r.outcome == MutateOutcome::Rejected && r.code == "runner" && f.writes == 0);
    // wrong session
    auto wrong = Write("s1", -1, "gold", "real", "10", "11"); wrong.nonce = std::string(32, 'f');
    r = writer.Handle(&f, RunnerType::VM, wrong); CHECK(r.code == "session" && f.writes == 0);
    // applied global real, readback, backend name
    r = writer.Handle(&f, RunnerType::VM, Write("w1", -1, "gold", "real", "10", "99.5"));
    CHECK(r.outcome == MutateOutcome::Applied && r.matches && r.before.value == "10" && r.after.value == "99.5" && r.backend == "vm/gml-variable");
    CHECK(f.globals["gold"].m_Real == 99.5 && f.writes == 1);
    const auto encoded = EncodeMutateResponse(r);
    CHECK(encoded.find("\"outcome\":\"applied\"") != std::string::npos && encoded.find("\"after\":{\"type\":\"real\",\"value\":\"99.5\"}") != std::string::npos);
    // duplicate request ID replays the result without writing again
    r = writer.Handle(&f, RunnerType::VM, Write("w1", -1, "gold", "real", "10", "99.5"));
    CHECK(r.duplicate && r.outcome == MutateOutcome::Applied && f.writes == 1);
    // status reconciliation: known and never-seen requests
    MutateRequest status; status.op = MutateOp::Status; status.nonce = Nonce; status.requestId = "w1";
    r = writer.Handle(&f, RunnerType::VM, status); CHECK(r.op == MutateOp::Status && r.outcome == MutateOutcome::Applied);
    status.requestId = "never"; r = writer.Handle(&f, RunnerType::VM, status); CHECK(r.outcome == MutateOutcome::Unknown && r.code == "notFound");
    // stale expected value, type mismatch in request, invalid text, read-only type
    r = writer.Handle(&f, RunnerType::VM, Write("w2", -1, "gold", "real", "10", "1")); CHECK(r.code == "stale" && f.writes == 1);
    r = writer.Handle(&f, RunnerType::VM, Write("w3", -1, "gold", "int64", "99.5", "1")); CHECK(r.code == "stale");
    r = writer.Handle(&f, RunnerType::VM, Write("w4", -1, "gold", "real", "99.5", "lots")); CHECK(r.code == "type" && f.writes == 1);
    r = writer.Handle(&f, RunnerType::VM, Write("w5", -1, "list", "real", "[array]", "1")); CHECK(r.code == "stale");
    r = writer.Handle(&f, RunnerType::VM, Write("w6", -1, "missing", "real", "0", "1")); CHECK(r.code == "target");
    // bool, int64 exact, string on YYC backend
    r = writer.Handle(&f, RunnerType::YYC, Write("w7", -1, "flag", "bool", "false", "true"));
    CHECK(r.outcome == MutateOutcome::Applied && r.matches && f.globals["flag"].m_Kind == VALUE_BOOL && r.backend == "yyc/gml-variable");
    r = writer.Handle(&f, RunnerType::YYC, Write("w8", -1, "big", "int64", "9223372036854775807", "-9223372036854775808"));
    CHECK(r.matches && f.globals["big"].m_i64 == (-9223372036854775807LL - 1));
    r = writer.Handle(&f, RunnerType::YYC, Write("w9", -1, "name", "string", "Kris", "Susie"));
    CHECK(r.matches && std::string(f.globals["name"].ToCString()) == "Susie");
    // instance members: int32 keeps its type; destroyed / reused IDs and room changes refuse
    r = writer.Handle(&f, RunnerType::VM, Write("i1", 100001, "hp", "int32", "20", "-5"));
    CHECK(r.matches && f.members["hp"].m_Kind == VALUE_INT32 && static_cast<int32_t>(f.members["hp"].m_i64) == -5);
    f.object = "obj_other"; r = writer.Handle(&f, RunnerType::VM, Write("i2", 100001, "hp", "int32", "-5", "1")); CHECK(r.code == "target"); f.object = "obj_SYNTHETIC";
    f.dead = true; r = writer.Handle(&f, RunnerType::VM, Write("i3", 100001, "hp", "int32", "-5", "1")); CHECK(r.code == "target"); f.dead = false;
    f.room = "SYNTHETIC_other"; r = writer.Handle(&f, RunnerType::VM, Write("i4", 100001, "hp", "int32", "-5", "1")); CHECK(r.code == "room"); f.room = "SYNTHETIC_room";
    // readback reports what the game kept, not what was asked
    f.clamp = true; r = writer.Handle(&f, RunnerType::VM, Write("i5", 100001, "speedcap", "real", "5", "250"));
    CHECK(r.outcome == MutateOutcome::Applied && !r.matches && r.code == "readback" && r.after.value == "100"); f.clamp = false;
    // builtins: verified setter route only; structural builtins stay read-only
    r = writer.Handle(&f, RunnerType::VM, Write("b1", 100001, "x", "real", "12.5", "40", true));
    CHECK(r.matches && f.builtins["x"].m_Real == 40);
    // float32 builtin storage (live on YYC, Dwarf Eats Mountain: image_alpha 0.9 reads back
    // 0.8999999761581421) is the requested value, not a clamp; a real clamp still differs.
    f.float32Builtins = true;
    r = writer.Handle(&f, RunnerType::YYC, Write("b5", 100001, "x", "real", "40", "0.9", true));
    CHECK(r.outcome == MutateOutcome::Applied && r.matches && r.code.empty() && r.after.value == "0.8999999761581421");
    r = writer.Handle(&f, RunnerType::YYC, Write("b6", 100001, "x", "real", "0.8999999761581421", "40", true));
    CHECK(r.matches && f.builtins["x"].m_Real == 40);
    f.clamp = true; r = writer.Handle(&f, RunnerType::YYC, Write("i6", 100001, "speedcap", "real", "100", "0.9"));
    CHECK(r.matches && r.after.value == "0.9"); // dynamic reals stay double: no narrowing allowance
    f.clamp = false; f.float32Builtins = false;
    r = writer.Handle(&f, RunnerType::VM, Write("b2", 100001, "sprite_index", "real", "3", "4", true)); CHECK(r.code == "readOnly");
    f.refuseSet = true; r = writer.Handle(&f, RunnerType::VM, Write("b3", 100001, "x", "real", "40", "41", true)); CHECK(r.code == "route"); f.refuseSet = false;
    r = writer.Handle(&f, RunnerType::VM, Write("b4", 100001, "x", "real", "40", "41", false)); CHECK(r.code == "target"); // builtin is not a dynamic member
    // an SEH fault mid-write is an unknown outcome and disables writes
    f.fault = true; r = writer.Handle(&f, RunnerType::VM, Write("f1", -1, "gold", "real", "99.5", "1"));
    CHECK(r.outcome == MutateOutcome::Unknown && r.code == "fault"); f.fault = false;
    r = writer.Handle(&f, RunnerType::VM, Write("f2", -1, "gold", "real", "99.5", "1")); CHECK(r.code == "fault");
    r = writer.Handle(&f, RunnerType::VM, MutateRequest{}); CHECK(!r.writeScalars);
    puts("SYNTHETIC scalar write tests passed: grammar, strict parsing, writability, session, dedupe, status, stale, lifetime, room, readback, builtins, fault");
}
